# Chapter 10: Rust in the kernel

> **Why it matters:** Both postings list Rust as preferred, and the Linux Kernel role names kernel Rust code alongside C. Nobody will ask you to write kernel Rust on a whiteboard. They will ask how ownership compares with C lifetimes, where Rust fits in a kernel, and where its guarantees stop. Be exact about your own experience.

## At a glance

**The concepts (any OS):**

- **Why a kernel wants a memory-safe language:** about 70% of the CVEs Microsoft assigns, and of Chrome's high-severity bugs, are memory-safety bugs (use-after-free, overflow, double free). In a kernel each one can mean full device compromise.
- **Ownership, in C terms:** every object has exactly one owner, the code responsible for freeing it. The compiler tracks who that is and frees the object when the owner goes out of scope. Use-after-free and double free become compile errors.
- **Borrowing, in C terms:** a reference is a pointer the compiler proves won't outlive the object. You get many read-only references *or* one mutable reference, never both, which rules out data races.
- **Locks own their data:** "protected by that lock" becomes a type, so you can't touch the data without the lock.
- **`unsafe` doesn't turn checks off.** It marks the few places where *you* promise the rules hold (calling C, raw pointers): a small, reviewed layer wrapped in safe types.
- **What Rust doesn't prevent:** deadlocks, leaks, logic bugs, and anything wrong inside `unsafe`.
- **A kernel changes the runtime assumptions:** no standard library, allocation that can fail and depends on context, and objects that must never move.

**In Linux:**

- Merged in 6.1 as an experiment; "no longer experimental" since December 2025. Binder is Rust-only from 7.4, and Android 16 phones on 6.12 already ship a Rust module.
- Layering: C kernel ← generated `bindings` ← safe abstractions in `rust/kernel/` (where the `unsafe` lives, each block with a `// SAFETY:` comment) ← drivers in safe Rust.
- The first kernel Rust CVE (CVE-2025-68260, Rust Binder) was a race inside `unsafe` code.
- **Your line:** "I know the model and the layering; I've read the abstractions; I'd ramp on kernel Rust on the job." Don't overclaim.

## 10.1 Why a memory-safe language in a kernel, and where Linux stands

### The concept

C gives a kernel direct control over memory layout, no runtime, and predictable code. The price is that every lifetime rule lives in comments and review, and a broken one is a use-after-free in the most privileged code on the device. Microsoft ([via CISA](https://www.cisa.gov/news-events/news/urgent-need-memory-safety-software-products)) and Chromium ([memory safety](https://www.chromium.org/Home/chromium-security/memory-safety/)) each report that about 70% of their serious security bugs are memory-safety bugs.

Rust keeps C's control (no garbage collector, no runtime, C-compatible layout) and adds compile-time checks of ownership and aliasing. The cost is a second language and toolchain, plus wrappers around the existing C APIs. So kernels adopt it at the edges first: new drivers and code that parses untrusted input. Windows did the same (a Rust graphics component, `win32kbase_rs.sys`, in Windows 11 24H2), as did Android's user-space platform (Rust since 2021).

### In Linux

- Rust support landed in 6.1 (late 2022) as an experiment. At the December 2025 Maintainers Summit, the consensus was that it's "no longer experimental" and "here to stay" ([LWN](https://lwn.net/Articles/1049831/)).
- **Binder**, Android's IPC driver, was rewritten in Rust and merged in 6.18. The C driver's removal (about 11,000 lines) was merged in October 2026 for 7.4; Greg Kroah-Hartman's pull request says the Rust version "will be used going forward in a few billion devices" ([Phoronix](https://www.phoronix.com/news/Linux-7.4-Char-Misc)). Enabling Binder now requires the Rust toolchain.
- **Android 16** devices on the 6.12 kernel already ship the Rust ashmem module ([LWN](https://lwn.net/Articles/1050174/)).
- **GPUs:** the Nova driver for NVIDIA GPUs is being merged in pieces, and in December 2025 the DRM maintainer said the subsystem was about a year away from requiring Rust for new drivers (same LWN article).
- **Toolchain:** the minimum Rust version follows Debian stable's (1.85 since 7.1; [policy](https://rust-for-linux.com/rust-version-policy)).
- **Scope:** drivers and other leaf code. Core subsystems (memory management, the scheduler) don't depend on it. On an arm64 device, Rust is a realistic choice today for new drivers and IPC.

## 10.2 Ownership and borrowing, in C terms

### The concept

Rust writes C's lifetime rules into types and checks them at compile time:

- **Ownership:** one owner per object; the object is freed (its destructor, `Drop`, runs) when the owner goes out of scope.
- **Move:** passing a value to a function or container transfers ownership; the old variable becomes unusable.
- **Borrow:** a reference carries a **lifetime**, and the compiler rejects any reference that could outlive its target.
- **Aliasing XOR mutation:** many shared (`&T`) references or one mutable (`&mut T`) reference at a time, so two threads can't both write the same data without a lock or atomic.

The use-after-free case, side by side:

```mermaid
flowchart LR
    subgraph CSIDE["C: compiles, crashes at runtime"]
        direction TB
        C1["p = kmalloc(...)"] --> C2["list_add(&p->node, &devs)<br/>list now also points at p"]
        C2 --> C3["error path: kfree(p)"]
        C3 --> C4["later: list walk touches p<br/>use-after-free"]
    end
    subgraph RSIDE["Rust: rejected at compile time"]
        direction TB
        R1["let p = KBox::new(dev, GFP_KERNEL)?"] --> R2["devs.push(p, GFP_KERNEL)?<br/>ownership MOVES into the list"]
        R2 --> R3["error path: drop(p)"]
        R3 --> R4["compile error:<br/>use of moved value p"]
    end
    CSIDE ~~~ RSIDE
    classDef bad fill:#fdecea,stroke:#c62828
    classDef good fill:#e8f5e9,stroke:#2e7d32
    class C4 bad
    class R4 good
```
**Figure 10.1: The same bug in both languages. In C, two places think they own `p`. In Rust, handing `p` to the list moves ownership, so the later free doesn't compile.**

**What Rust doesn't remove:** deadlocks (lock ordering is still your job), memory leaks (leaking is "safe"), logic errors, and anything inside an `unsafe` block.

### In Linux

Each kernel C convention has a Rust mechanism:

| Kernel C convention | Rust mechanism | Bug class removed |
| --- | --- | --- |
| "Whoever holds this pointer must `kfree()` it" | **Ownership** + `Drop` | Leak on error path, double free |
| "Don't use `p` after handing it to `list_add()`" | **Move** | Use-after-free |
| "This pointer is valid while the parent object is" | **Borrow with a lifetime** | Dangling pointer |
| "This field is protected by `foo->lock`" | `Mutex<T>` owns the data; the only path to it is the lock guard | Data race, forgotten lock |
| `kref_get()` / `kref_put()` (Chapter 2) | `Arc<T>`: atomically refcounted; dropping it is the put | Missed put |
| `goto err_free` ladder | `Drop` + the `?` operator | Missed cleanup |
| `NULL` means absent | `Option<T>`: must be checked before use | NULL dereference |

This user-space program shows the two mappings that matter most: `Arc` is `kref`, and `Mutex<T>` makes "protected by this lock" a type. It prints `events = 4000`.

File: [`code/rust/guard.rs`](../code/rust/guard.rs)

```rust
use std::sync::{Arc, Mutex};
use std::thread;

struct Stats {
    events: u64,
}

fn main() {
    // Arc is an atomically refcounted pointer (think kref).
    // Mutex<T> owns the data it protects: no lock, no access.
    let stats = Arc::new(Mutex::new(Stats { events: 0 }));
    let mut handles = Vec::new();

    for _ in 0..4 {
        let stats = Arc::clone(&stats); // refcount + 1
        handles.push(thread::spawn(move || {
            for _ in 0..1000 {
                let mut guard = stats.lock().unwrap(); // the only path to the data
                guard.events += 1;
            } // guard dropped here: unlocked on every exit path
        })); // the thread's Arc is dropped when it ends: refcount - 1
    }
    for h in handles {
        h.join().unwrap();
    }
    println!("events = {}", stats.lock().unwrap().events);
}
```

The guarantees stop at the `unsafe` boundary: Rust Binder's first CVE was a race that corrupted a linked list inside `unsafe` code ([CVE-2025-68260](https://lore.kernel.org/all/2025121614-CVE-2025-68260-558d@gregkh/)). It crashed the kernel; there was no sign it was exploitable.

## 10.3 How kernel Rust is layered

### The concept

Safe code is only as sound as the wrappers it calls, so a kernel adopting Rust builds three layers on its existing C:

1. **Bindings:** raw, machine-generated declarations of the C functions and structs. Calling them is `unsafe`.
2. **Abstractions:** hand-written safe types that wrap those calls and turn C conventions into types: acquire/release pairs become constructor/destructor, integer error codes become `Result`, "may be NULL" becomes `Option`. All the `unsafe` lives here.
3. **Drivers:** ordinary safe Rust that uses only the abstractions.

**Bridge from the VMM side:** rust-vmm (the crates under Firecracker and Cloud Hypervisor) has this shape: `kvm-bindings` is generated from the KVM UAPI headers, `kvm-ioctls` wraps the raw ioctls in safe types, and the VMM calls only the safe layer. Kernel Rust does the same against the kernel's internal C API.

```mermaid
flowchart TB
    D["Driver (safe Rust)<br/>e.g. Rust Binder, Nova"] -->|"uses only"| A["Abstractions: rust/kernel/<br/>safe wrappers; the unsafe blocks live here,<br/>each with a SAFETY comment"]
    A -->|"unsafe calls"| B["Bindings: generated by bindgen<br/>from the C headers"]
    B --> C["C kernel<br/>mm, locking, driver core, ..."]
    classDef safe fill:#e8f5e9,stroke:#2e7d32
    classDef unsafeC fill:#fff4d6,stroke:#b08900
    class D safe
    class A,B unsafeC
```
**Figure 10.2: The safety boundary is the abstraction layer. Review effort concentrates on the yellow layers.**

A kernel also can't use a language's normal runtime:

- **No standard library:** no `std`, no implicit heap, no threads or files as user space knows them.
- **Fallible, context-aware allocation:** allocation can fail, and whether it may sleep depends on the calling context (Chapter 2), so both must be explicit.
- **Objects that can't move:** locks, wait queues and list nodes are pointed at by other structures once initialized. Moving one would leave those pointers dangling.

### In Linux

From [general information](https://docs.kernel.org/rust/general-information.html):

- `bindings` are generated by `bindgen` from the C headers; the abstractions live under `rust/kernel/`. "Leaf" modules such as drivers aren't supposed to call the bindings directly.
- Kernel Rust links only `core` plus the `kernel` crate.
- `KBox` and `KVec` (kernel heap box and vector) take GFP flags (the kernel's allocation-context flags, such as `GFP_KERNEL` for "may sleep") and return a `Result`.
- `Pin` and pinned-initialization macros handle objects that must not move. (Nice to know: this is the part that looks least like user-space Rust.)

## 10.4 `unsafe`: what it means and where it's allowed

### The concept

An `unsafe` block allows a few things the compiler can't check, mainly calling C functions and dereferencing raw pointers. It doesn't disable the borrow checker; it says "I, the author, guarantee the rules hold here". An `unsafe fn` is one whose *caller* must guarantee something.

### In Linux

Every `unsafe` block carries a `// SAFETY:` comment saying why its preconditions hold, and every `unsafe fn` documents under `# Safety` what its caller must guarantee. An abstraction establishes those guarantees once (for example, "this pointer came from a successful allocation and is freed only in `drop`").

**How to talk about this as a VMM engineer:** "The value isn't that there's no unsafe code; it's that the unsafe code is small, named, and reviewed once. That's how `kvm-ioctls` wraps the KVM ABI, and it's the same bet the kernel is making."

## 10.5 A minimal module

### The concept

A loadable module needs an init entry point that builds its state (and can fail), an exit entry point that tears it down, and metadata (name, license). In Rust the state is a struct, init is its constructor and exit its destructor, so teardown can't be forgotten.

### In Linux

This is the kernel's own `samples/rust/rust_minimal.rs` with its module parameters removed. Read it as C: `module!` is `module_init()`/`module_exit()`, `init()` is the init function, `Drop` is the exit function.

File: [`code/rust/rust_minimal.rs`](../code/rust/rust_minimal.rs)

```rust
// SPDX-License-Identifier: GPL-2.0

//! Rust minimal sample.

use kernel::prelude::*;

module! {
    type: RustMinimal,
    name: "rust_minimal",
    authors: ["Rust for Linux Contributors"],
    description: "Rust minimal sample",
    license: "GPL",
}

struct RustMinimal {
    numbers: KVec<i32>,
}

impl kernel::Module for RustMinimal {
    fn init(_module: &'static ThisModule) -> Result<Self> {
        pr_info!("Rust minimal sample (init)\n");

        let mut numbers = KVec::new();
        numbers.push(72, GFP_KERNEL)?;
        numbers.push(108, GFP_KERNEL)?;
        numbers.push(200, GFP_KERNEL)?;

        Ok(RustMinimal { numbers })
    }
}

impl Drop for RustMinimal {
    fn drop(&mut self) {
        pr_info!("My numbers are {:?}\n", self.numbers);
        pr_info!("Rust minimal sample (exit)\n");
    }
}
```

What to notice:

- The module's state is the returned struct, not a set of globals.
- Each `push(..., GFP_KERNEL)?` can fail. The `?` returns the error from `init()`, and the partly built `KVec` is freed automatically: no `goto err` ladder.

## 10.6 Talking points

### The concept

- **Where Rust fits best:** new drivers, parsers of untrusted input, and IPC.
- **Where it's still hard:** core paths built on intrusive lists, deferred reclamation (RCU) and hand-tuned lifetimes, where the safe abstractions are young.
- **The cost:** two languages and toolchains to build, review and debug, and abstractions that must exist before a subsystem's first driver.

### In Linux

Binder went first because it's the IPC every Android app talks to. **Your honest line:** say what you've read and written, connect it to rust-vmm if you've used it, and say you'd ramp on kernel Rust on the job. Overclaiming invites hard lifetime questions.

## Self-test

1. Why would a kernel team accept a second language at all?
   <details><summary>Answer</summary>Most serious security bugs (about 70% at Microsoft and in Chrome) are memory-safety bugs, and in a kernel each one can compromise the device. Rust removes those classes in safe code without adding a runtime or garbage collector.</details>
2. What does the borrow checker enforce?
   <details><summary>Answer</summary>Aliasing or mutation, never both at once, and no reference outliving the value it points to.</details>
3. Map `kref_get()`/`kref_put()` and "field protected by a lock" to Rust.
   <details><summary>Answer</summary><code>Arc::clone()</code> / dropping the <code>Arc</code>; and <code>Mutex&lt;T&gt;</code>, where the data is only reachable through the lock guard.</details>
4. Can safe Rust deadlock or leak?
   <details><summary>Answer</summary>Yes to both. It prevents memory unsafety and data races, not logic errors.</details>
5. What are the three layers of kernel Rust, and which one holds the `unsafe` code?
   <details><summary>Answer</summary>Generated bindings, hand-written safe abstractions, and drivers. The abstractions (<code>rust/kernel/</code> in Linux) hold the <code>unsafe</code> blocks, each with a <code>// SAFETY:</code> comment; drivers shouldn't call bindings directly.</details>
6. Why does `KVec::push` take GFP flags and return a `Result`?
   <details><summary>Answer</summary>Kernel allocation depends on context (can it sleep?) and can fail; both are made explicit.</details>
7. What replaces the `goto err_free` ladder, and why does kernel Rust need pinning?
   <details><summary>Answer</summary>Destructors (<code>Drop</code>) plus the <code>?</code> operator. Pinning: locks, wait queues and list nodes must not move after initialization because other structures point at them.</details>
8. Rust Binder had a CVE. Doesn't that disprove the point?
   <details><summary>Answer</summary>No: it was a race inside an <code>unsafe</code> block, exactly where the guarantees are documented to stop. It shows why the unsafe layer must be small and reviewed, not that safe code failed.</details>
9. One-sentence status of Rust in Linux?
   <details><summary>Answer</summary>No longer experimental since December 2025; Binder is Rust-only in mainline from 7.4, and Rust kernel code already ships on Android 16 phones.</details>
