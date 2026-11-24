# Chapter 10: Rust in the kernel

> **Why it matters:** Both postings list Rust as preferred, and the Linux Kernel role names kernel Rust code alongside C. Nobody will ask you to write kernel Rust on a whiteboard. They will ask how ownership compares with C lifetimes, where Rust fits in a kernel, and where its guarantees stop. Be exact about your own experience.

## At a glance

**The concepts (any OS):**

- **Why a kernel wants a memory-safe language:** roughly 70% of serious security bugs at Microsoft and in Chrome are memory-safety bugs (use-after-free, overflow, double free). In a kernel each one can mean full device compromise.
- **Ownership, in C terms:** every object has exactly one owner, the code responsible for freeing it. The compiler tracks who that is and frees the object when the owner goes out of scope. Use-after-free and double free become compile errors.
- **Borrowing, in C terms:** a reference is a pointer the compiler proves won't outlive the object. You get many read-only references *or* one mutable reference, never both, which rules out data races.
- **Locks own their data:** "this field is protected by that lock" becomes a type, so you can't touch the data without the lock.
- **`unsafe` doesn't turn checks off.** It marks the few places where *you* promise the rules hold (calling C, raw pointers). The design goal is a small, reviewed unsafe layer wrapped in safe types, with ordinary code above it.
- **What Rust doesn't prevent:** deadlocks, leaks, logic bugs, and anything wrong inside `unsafe`.
- **A kernel changes the language's runtime assumptions:** no standard library, allocation that can fail and depends on context, and objects that must never move once other structures point at them.
- **Other OSes:** Windows ships a Rust kernel module (GDI regions in `win32kbase_rs.sys`), and Android's platform has used Rust in user space since 2021.

**In Linux:**

- Rust support was merged in 6.1 as an experiment and declared no longer experimental at the December 2025 Maintainers Summit. It's permanent.
- Android's Binder IPC driver was rewritten in Rust (merged in 6.18); the C version's removal was merged for 7.4 (October 2026). Android 16 devices on 6.12 already ship a Rust module (ashmem).
- Layering: C kernel ← generated `bindings` ← safe abstractions in `rust/kernel/` (where the `unsafe` lives, each block with a `// SAFETY:` comment) ← drivers in safe Rust.
- The first CVE in kernel Rust (CVE-2025-68260) was a race in Rust Binder.
- **Your line:** "I know the model and the layering; I've read the abstractions; I'd ramp on kernel Rust on the job." Don't overclaim.

## 10.1 Why a memory-safe language in a kernel, and where Linux stands

**The concept.** Kernels have been written in C because C gives direct control over memory layout, no runtime, and predictable code. The price is that every lifetime rule lives in comments and code review. When one is broken, the result is a use-after-free or overflow in the most privileged code on the device. Roughly 70% of the security bugs Microsoft assigns CVEs to, and of Chrome's high-severity bugs, are memory-safety bugs.

A language like Rust keeps C's control (no garbage collector, no runtime, C-compatible layout) and adds compile-time checks of ownership and aliasing. The trade is a second language and toolchain, and a layer of wrappers around the existing C APIs. For that reason, kernels adopt it at the edges first: new drivers and code that parses untrusted input, where bugs concentrate. Windows took the same route, shipping a Rust rewrite of one graphics component (`win32kbase_rs.sys`) in Windows 11 24H2.

**In Linux.**

- Rust support landed in 6.1 (late 2022) as an experiment. At the December 2025 Maintainers Summit, the consensus was that it's "no longer experimental" and "here to stay" ([LWN](https://lwn.net/Articles/1049831/)).
- **Binder**, Android's IPC driver, was rewritten in Rust and merged in 6.18. The C driver's removal (about 11,000 lines) was merged for 7.4 in October 2026; Greg Kroah-Hartman's pull request says the Rust version "will be used going forward in a few billion devices" ([Phoronix](https://www.phoronix.com/news/Linux-7.4-Char-Misc)). Enabling Binder now requires the Rust toolchain.
- **Android 16** devices on the 6.12 kernel already ship the Rust ashmem module ([LWN](https://lwn.net/Articles/1050174/)).
- **GPUs:** the Nova driver for NVIDIA GPUs is being merged in pieces, and the DRM maintainers have said they expect to require Rust for new drivers.
- **Toolchain:** the minimum Rust version tracks the one in Debian stable ([Rust version policy](https://rust-for-linux.com/rust-version-policy)).
- **Scope:** Rust is used for drivers and other leaf code. Core subsystems (memory management, the scheduler) don't depend on it.

For a consumer device on arm64, that means Rust is a realistic choice today for new drivers and IPC code.

## 10.2 Ownership and borrowing, in C terms

**The concept.** C has the same lifetime rules as Rust. They just live in comments and code review. Rust writes them into types and checks them at compile time:

- **Ownership:** one owner per object; the object is freed (its destructor, `Drop`, runs) when the owner goes out of scope.
- **Move:** passing a value to a function or container transfers ownership; the old variable becomes unusable.
- **Borrow:** a reference carries a **lifetime**, and the compiler rejects any reference that could outlive its target.
- **Aliasing XOR mutation:** many shared (`&T`) references or one mutable (`&mut T`) reference at a time. Two threads can't both write the same data unless a lock or atomic mediates.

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

**In Linux.** Each kernel C convention has a Rust mechanism:

| Kernel C convention | Rust mechanism | Bug class removed |
| --- | --- | --- |
| "Whoever holds this pointer must `kfree()` it" | **Ownership** + `Drop` | Leak on error path, double free |
| "Don't use `p` after handing it to `list_add()`" | **Move** | Use-after-free |
| "This pointer is valid while the parent object is" | **Borrow with a lifetime** | Dangling pointer |
| "This field is protected by `foo->lock`" | `Mutex<T>` owns the data; the only path to it is the lock guard | Data race, forgotten lock |
| `kref_get()` / `kref_put()` (Chapter 2) | `Arc<T>`: atomically refcounted; dropping it is the put | Missed put |
| `goto err_free` ladder | `Drop` + the `?` operator | Missed cleanup |
| `NULL` means absent | `Option<T>`: must be checked before use | NULL dereference |

This user-space program shows the two ideas that map most directly to kernel C: `Arc` is `kref`, and `Mutex<T>` makes "protected by this lock" a type. It compiles and prints `events = 4000`.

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

Rust Binder's first CVE was a race that corrupted a linked list inside `unsafe` code: the guarantees stop at the `unsafe` boundary.

## 10.3 How kernel Rust is layered

**The concept.** Safe code can only be as sound as the wrappers it calls. So a kernel adopting Rust builds three layers on top of its existing C:

1. **Bindings:** raw, machine-generated declarations of the C functions and structs. Calling them is `unsafe`.
2. **Abstractions:** hand-written safe types that wrap those calls and turn C conventions into types: acquire/release pairs become constructor/destructor, integer error codes become `Result`, "may be NULL" becomes `Option`. All the `unsafe` lives here.
3. **Drivers:** ordinary safe Rust that uses only the abstractions.

If the abstractions are sound, a driver in safe Rust can't cause undefined behaviour, so review effort concentrates on one layer.

**Bridge from the VMM side:** if you've looked at rust-vmm (the crates under Firecracker and Cloud Hypervisor), you've seen this shape. `kvm-bindings` is generated from the KVM UAPI headers; `kvm-ioctls` wraps those raw ioctls in safe types (a `VcpuFd` you can't use after close); the VMM calls only the safe layer. Kernel Rust does the same thing against the kernel's internal C API.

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

**Kernel constraints, in any OS.** A kernel can't use a language's normal runtime:

- **No standard library:** no `std`, no implicit heap, no threads or files as user space knows them.
- **Fallible, context-aware allocation:** allocation can fail, and whether it may sleep depends on the calling context (Chapter 2), so both must be explicit.
- **Objects that can't move:** locks, wait queues and list nodes are pointed at by other structures once initialized. Moving one would leave those pointers dangling.

**In Linux** ([general information](https://docs.kernel.org/rust/general-information.html)):

- `bindings` are generated by `bindgen` from the C headers; the abstractions live under `rust/kernel/`. "Leaf" modules such as drivers aren't supposed to call the bindings directly.
- Kernel Rust links only `core` plus the `kernel` crate.
- `KBox` and `KVec` (kernel heap box and vector) take GFP flags (the kernel's allocation-context flags, such as `GFP_KERNEL` for "may sleep") and return a `Result`.
- Pinning: kernel Rust uses `Pin` and pinned-initialization macros for objects that must not move. (Nice to know: this is the part of kernel Rust that looks least like user-space Rust.)

## 10.4 `unsafe`: what it means and where it's allowed

**The concept.** An `unsafe` block lets you do a handful of things the compiler can't check, most importantly calling foreign (C) functions and dereferencing raw pointers. It doesn't disable the borrow checker elsewhere. It says "I, the author, guarantee the rules hold here". An `unsafe fn` is one whose *caller* must guarantee something. The engineering goal is to keep unsafe code small, documented and reviewed once, so that everything built on it is safe without thinking about it.

**In Linux.** The kernel's conventions:

- Every `unsafe` block has a `// SAFETY:` comment explaining why its preconditions hold.
- Every `unsafe fn` documents, under `# Safety`, what its caller must guarantee.
- An abstraction establishes those guarantees once (for example, "this pointer came from a successful allocation and is freed only in `drop`").

**How to talk about this as a VMM engineer:** "The value isn't that there's no unsafe code; it's that the unsafe code is small, named, and reviewed once. That's how `kvm-ioctls` wraps the KVM ABI, and it's the same bet the kernel is making with its abstractions."

## 10.5 A minimal module

**The concept.** A loadable kernel module needs three things in any language: an init entry point that builds its state (and can fail), an exit entry point that tears it down, and metadata (name, license). In Rust the state is a struct, init is its constructor, and exit is its destructor, so teardown can't be forgotten.

**In Linux.** This is the kernel's own `samples/rust/rust_minimal.rs` with its module parameters removed. Read it as C: `module!` is `module_init()`/`module_exit()`, `init()` is the init function, `Drop` is the exit function.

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
- After `drop()` returns, the `KVec` frees its own memory.

## 10.6 Talking points

**The concept** (true for any kernel adopting Rust):

- **Where Rust fits best:** new drivers, parsers of untrusted input, and IPC. That's where memory-safety bugs concentrate.
- **Where it's still hard:** core paths built on intrusive lists, deferred reclamation (RCU) and hand-tuned lifetimes, where the safe abstractions are young.
- **The cost:** two languages to build, review and debug, a toolchain to track, and abstractions that must be written before the first driver in a subsystem.
- **The boundary:** every call into C is `unsafe`. Good kernel Rust keeps that boundary small and documented.

**In Linux:** Binder went first because it's IPC that every Android app talks to. **Your honest line:** say what you've read and written, connect it to rust-vmm if you've used it, and say you'd ramp on kernel Rust on the job. Overclaiming invites hard lifetime questions.

## Self-test

1. Why would a kernel team accept a second language at all?
   <details><summary>Answer</summary>Most serious security bugs (roughly 70% at Microsoft and in Chrome) are memory-safety bugs, and in a kernel each one can compromise the device. Rust removes those classes in safe code without adding a runtime or garbage collector.</details>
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
7. What replaces the `goto err_free` ladder?
   <details><summary>Answer</summary>Destructors (<code>Drop</code>) plus the <code>?</code> operator.</details>
8. Why does kernel Rust need pinning?
   <details><summary>Answer</summary>Locks, wait queues and list nodes must not move after initialization because other structures point at them.</details>
9. One-sentence status of Rust in Linux?
   <details><summary>Answer</summary>No longer experimental since December 2025; Android's Binder is Rust-only in mainline as of 7.4, and Rust kernel code already ships on Android 16 phones.</details>
