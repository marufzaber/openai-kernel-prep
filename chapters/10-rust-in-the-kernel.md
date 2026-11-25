# Chapter 10: Rust in the kernel

> **Why it matters:** Both postings list Rust as preferred, and the Linux Kernel role names kernel Rust code alongside C. Nobody will ask you to write kernel Rust on a whiteboard. They will ask how Rust's rules compare with the way C code manages object lifetimes, where Rust fits in a kernel, and where its guarantees stop. Be exact about your own experience.

## At a glance

**The problem.** Large C and C++ programs keep having the same kind of bug: code uses memory it no longer owns, or never owned. The classic example is freeing an object while another part of the program still holds a pointer to it, then using that pointer. Microsoft and Google's Chrome team each report that about 70% of their serious security bugs are of this kind, called **memory-safety bugs**. In a kernel, the most privileged program on the device, one such bug can give an attacker control of the whole device.

**What Rust changes.** Rust is a systems language like C: no garbage collector, no hidden runtime, and full control of memory layout. The difference is that its compiler tracks, for every object, which piece of code is responsible for freeing it (the object's **owner**) and which pointers to it exist. Code that could use an object after it's freed, free it twice, or let two threads write it at once is rejected at compile time.

**Three rules to remember.**

- **One owner.** Every object has exactly one owner. When the owner goes away, the object is freed automatically. Handing the object to someone else (a **move**) makes the old name unusable, so you can't free or use it by mistake.
- **Borrowing.** You can lend out temporary pointers, called **references**. The compiler proves no reference outlives the object, and allows either many read-only references or one writable reference at a time, never both. Two threads therefore can't race on the same data.
- **Locks own their data.** A lock is a container for the data it protects, so the only way to reach the data is to take the lock.

**The escape hatch.** Some code must do things the compiler can't check, such as calling a C function or following a raw C pointer. Rust allows that inside blocks marked **`unsafe`**, where the programmer, not the compiler, promises the rules hold. The design goal is a small, carefully reviewed layer of `unsafe` code wrapped in safe types.

**What Rust doesn't prevent:** deadlocks, memory leaks, logic bugs, and any mistake made inside `unsafe` code.

**Kernels are an unusual environment.** There is no standard library, allocating memory can fail and must say whether it may wait, and some objects must never move in memory once other structures point at them. Kernel Rust makes all three explicit.

**In Linux.** Rust has been accepted since kernel 6.1 (2022) and was declared "no longer experimental" in December 2025. Android's IPC driver, Binder (the mechanism every Android app uses to call system services), has been rewritten in Rust, and the C version was removed for kernel 7.4. Kernel Rust is built in three layers: machine-generated declarations of the C functions, hand-written safe wrappers that contain the `unsafe` code, and drivers written in safe Rust on top. **Your interview line:** "I know the model and the layering, I've read the wrappers, and I'd ramp on kernel Rust on the job." Don't overclaim.

### Key terms

- **Memory-safety bug** — code reading or writing memory it has no right to: after the object was freed, past the end of a buffer, or through a garbage pointer. In C the compiler doesn't stop these; they show up as crashes or security holes.
- **Use-after-free** — using a pointer to an object that has already been freed. The memory may now hold a different object, so reads return garbage and writes corrupt someone else's data.
- **Double free** — freeing the same object twice, which corrupts the allocator's bookkeeping.
- **Data race** — two threads touch the same memory at the same time, at least one writes, and nothing orders them. The result depends on timing.
- **CVE** — a public ID number assigned to a security vulnerability (for example CVE-2025-68260), so everyone can refer to the same bug.
- **Owner** — the one variable or structure responsible for freeing an object. When it goes out of scope, Rust runs the object's cleanup code automatically.
- **Move** — handing ownership to another variable, function or container. The old name can't be used afterwards.
- **Reference / borrow** — a pointer that doesn't own its target. Taking one is called borrowing.
- **Lifetime** — the stretch of code during which a reference is valid. The compiler checks that no reference is used beyond its target's lifetime.
- **Borrow checker** — the part of the Rust compiler that enforces the ownership and borrowing rules.
- **Destructor (`Drop`)** — cleanup code Rust runs when an object's owner goes away; Rust's equivalent of the "free" half of every acquire/free pair.
- **`unsafe`** — a marked block where the programmer may call C, follow raw pointers and do a few other unchecked things, and takes responsibility for correctness.
- **Bindings** — automatically generated Rust declarations of the kernel's C functions and structs. Calling them is `unsafe`.
- **Abstraction** — a hand-written safe Rust type that wraps bindings, so drivers never touch `unsafe` code themselves.
- **Standard library** — the language's built-in support for files, threads, heap allocation and so on, which assumes an OS underneath. A kernel *is* the OS, so it can't use it.
- **Allocation flags (GFP flags)** — the argument every kernel allocation takes saying whether the allocator may pause the caller to find memory.
- **Pinning** — a promise, checked by the compiler, that an object will never move to a different address.
- **Kernel module** — a piece of kernel code (often a driver) that can be loaded into and removed from a running kernel.
- **Reference count** — a counter of how many users an object has; the last user to drop its reference frees the object.

## 10.1 Why a memory-safe language in a kernel, and where Linux stands

### The concept

**What a memory-safety bug is.** It's a bug where code touches memory it has no right to touch. C allows it because a pointer is just an address: nothing records whether the object behind it is still alive or how big it is.

**How a use-after-free happens, step by step.** This is the bug class that matters most in kernels.

1. A driver allocates a device object and puts a pointer to it on a global list of devices.
2. An error path later frees the object but forgets to remove it from the list.
3. The allocator hands the same memory to an unrelated object, say a buffer an attacker can fill from user space.
4. Some other code walks the device list, finds the stale pointer, and calls a function pointer stored in "the device". It's really reading attacker-controlled bytes, so it jumps wherever the attacker chose, with kernel privileges.

**Why it keeps happening.** In C, "who frees this and when" lives in comments, naming conventions and code review. Every error path, every concurrent thread and every refactor is a new chance to break the rule. Microsoft ([via CISA](https://www.cisa.gov/news-events/news/urgent-need-memory-safety-software-products)) and Chromium ([memory safety](https://www.chromium.org/Home/chromium-security/memory-safety/)) each report that about 70% of their serious security bugs are memory-safety bugs.

**How you'd notice one.** Usually as a crash in unrelated code far from the real bug, or as memory corruption that only appears under load. Kernel debugging builds add checkers (Linux's is KASAN, the Kernel Address Sanitizer, which marks freed memory as poisoned and reports the first access to it).

**What Rust offers.** Rust keeps what C gives a kernel: no garbage collector, no runtime, predictable machine code and C-compatible struct layout. On top it adds compile-time checks of ownership and aliasing (section 10.2), so in code that doesn't use `unsafe`, the four steps above can't compile.

**What it costs.** A second language and toolchain to build, review and debug, plus safe wrappers around every C interface a driver needs. Rewriting working, heavily tested core code would spend that cost and risk new bugs for little gain, while new code and code that handles attacker-controlled input is where new memory bugs appear. That's why kernels adopt Rust at the edges first, in new drivers and in code that parses untrusted input, rather than rewriting the core. Windows did the same (a Rust graphics component, `win32kbase_rs.sys`, ships in Windows 11 24H2), as did Android's user-space platform (Rust since 2021).

### In Linux

- **Timeline.** Rust support landed in kernel 6.1 (late 2022) as an experiment. At the December 2025 Maintainers Summit, the annual meeting of senior kernel maintainers, the consensus was that Rust is "no longer experimental" and "here to stay" ([LWN](https://lwn.net/Articles/1049831/)).
- **Binder.** Binder is Android's inter-process communication driver: when an app asks a system service for the camera or a location fix, the request and reply travel through Binder. It was rewritten in Rust and merged in 6.18. The removal of the C driver (about 11,000 lines) was merged in October 2026 for 7.4. Greg Kroah-Hartman's pull request says the Rust version "will be used going forward in a few billion devices" ([Phoronix](https://www.phoronix.com/news/Linux-7.4-Char-Misc)). Because the C version is gone, a kernel built with Binder enabled now needs the Rust compiler.
- **Shipping today.** Android 16 devices on the 6.12 kernel already ship a Rust module for ashmem, Android's anonymous shared-memory driver that lets apps share buffers ([LWN](https://lwn.net/Articles/1050174/)).
- **GPUs.** Nova, a new driver for NVIDIA GPUs, is being merged in pieces. In December 2025 the maintainer of DRM (the kernel's graphics-driver subsystem) said the subsystem was about a year away from requiring Rust for new drivers (same LWN article).
- **Toolchain.** The minimum supported Rust compiler version follows the one shipped in Debian stable (1.85 since kernel 7.1; [policy](https://rust-for-linux.com/rust-version-policy)). Rust adds language features quickly, so a fixed, widely packaged minimum means developers and distributions can build the kernel with the compiler they already have.
- **Scope.** Rust is used in drivers and other "leaf" code that nothing else depends on. Core subsystems such as memory management and the scheduler don't depend on it, because every kernel build needs the core: making it depend on Rust would make the Rust compiler mandatory for every architecture and configuration, and Rust support doesn't yet cover all of them. A driver is optional, so only people who want it need the toolchain. On an arm64 device, Rust is a realistic choice today for new drivers and IPC.

## 10.2 Ownership and borrowing, in C terms

### The concept

Every C codebase already has lifetime rules; they're just unwritten. "Whoever allocated this frees it", "don't touch `p` after handing it to the list", "this pointer is only valid while the parent exists". Rust writes those rules into the types and checks them when compiling.

#### Ownership

**What it is.** Every object has exactly one **owner**: one variable, struct field or container responsible for it.

**Why it exists.** If exactly one place is responsible for freeing an object, it can't be freed twice (nobody else is allowed to free it), and it can't be forgotten on an early return (the compiler inserts the free wherever the owner goes out of scope, including every early return).

**When it acts.** When the owner goes out of scope (the function returns, the containing struct is freed, the variable is reassigned), Rust runs the object's destructor, called `Drop`, and frees the memory.

**How it works, following one example.**

1. `let p = KBox::new(dev, GFP_KERNEL)?;` allocates one device object on the kernel heap. `p` is its owner. (`KBox` is the kernel's owning pointer to one heap object, like `Box` in normal Rust.)
2. The function returns early on an error. `p` goes out of scope, so Rust frees the object. There's no `kfree()` to forget.
3. On the success path, the function instead hands `p` to someone else (a move, below), and they become responsible for it.

#### Move

**What it is.** Assigning an owned value to another variable, passing it to a function, or pushing it into a container transfers ownership. The old name becomes unusable.

**Why it exists.** It turns "don't use `p` after handing it over" from a convention into a compile error.

**How it works.** After `devs.push(p, GFP_KERNEL)?;` the vector `devs` owns the object. Any later use of `p`, including freeing it, fails with "use of moved value: `p`". The figure shows the same bug in both languages. In the C column, `kmalloc()` and `kfree()` are the kernel's `malloc()` and `free()`, and `list_add()` links an object into a linked list. In the Rust column, `GFP_KERNEL` is the allocation flag meaning "may wait for memory" (section 10.3).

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

#### Borrowing and lifetimes

**What it is.** A **reference** (`&T`) is a pointer that doesn't own its target. Making one is called **borrowing**. Each reference has a **lifetime**: the region of code where it's valid.

**Why it exists.** Most code just needs to look at an object for a while, not own it. In C, such pointers dangle as soon as the owner frees the object. Rust checks at compile time that no reference is used after its target is gone.

**How it works, following one example.** A function looks up a device in a table and returns `&Device`.

1. The compiler ties the returned reference's lifetime to the table's.
2. The caller keeps the reference, then tries to remove the device from the table while still holding it.
3. Removing needs to change the table, but the table is still borrowed. The compiler rejects the program instead of letting the reference dangle.

#### Aliasing XOR mutation

**What it is.** At any moment you may have **either** any number of shared, read-only references (`&T`) **or** exactly one exclusive, writable reference (`&mut T`) to an object. Never both.

**Why it exists.** A **data race** needs two accesses to the same memory at once, at least one of them a write. If a writable reference is always the only reference, nothing else can be reading or writing at the same time. Sharing mutable data across threads therefore forces you through a lock or an atomic type, which the compiler can see.

#### Locks own their data

**What it is.** In Rust, a lock is a container: `Mutex<Stats>` holds the `Stats`. Locking returns a **guard**, an object that gives access to the data and releases the lock when it goes out of scope.

**Why it exists.** In C, "field `count` is protected by `dev->lock`" is a comment. Nothing stops code from reading `count` without the lock. In Rust, without the guard there's no path to the data at all, and since the guard unlocks in its destructor, no exit path can forget to unlock.

#### What Rust doesn't remove

- **Deadlocks.** Two threads taking two locks in opposite orders still hang. The compiler checks that each access holds the right lock, but deadlock depends on the order in which threads take locks at run time, which it doesn't see. Lock ordering is still your job.
- **Leaks.** Keeping an object alive forever is "safe" in Rust's terms, because a leaked object is never touched after being freed; it only wastes memory. So two reference-counted objects pointing at each other keep each other's count above zero and leak, just as in C.
- **Logic bugs.** A wrong state machine compiles fine.
- **Anything inside `unsafe`** (section 10.4).

**What it costs.** Some designs that are natural in C fight the borrow checker, especially structures where many objects point at each other (doubly linked lists, graphs, parent and child pointing both ways). In a doubly linked list each node is pointed at by two neighbours, so there's no single owner, and inserting a node means changing both neighbours while they're referenced from elsewhere, which "one writer or many readers" forbids. Rust code handles these with reference counting, indices instead of pointers, or a small `unsafe` core.

### In Linux

Kernel C has its own conventions for lifetimes. Two need introducing before the table:

- **`kref`** is the kernel's embedded reference counter. `kref_get()` adds a user, and `kref_put()` drops one and calls a release function when the count reaches zero (Chapter 2).
- **The `goto err_free` ladder** is the C idiom for cleanup: a function that acquires several resources jumps, on failure, to a chain of labels at the bottom that release them in reverse order. Getting the order or the label wrong leaks or double-frees.

Each convention has a Rust mechanism:

| Kernel C convention | Rust mechanism | Bug class removed |
| --- | --- | --- |
| "Whoever holds this pointer must `kfree()` it" | **Ownership** + `Drop` | Leak on error path, double free |
| "Don't use `p` after handing it to `list_add()`" | **Move** | Use-after-free |
| "This pointer is valid while the parent object is" | **Borrow with a lifetime** | Dangling pointer |
| "This field is protected by `foo->lock`" | `Mutex<T>` owns the data; the only path to it is the lock guard | Data race, forgotten lock |
| `kref_get()` / `kref_put()` | `Arc<T>`: atomically reference-counted; dropping it is the put | Missed put |
| `goto err_free` ladder | `Drop` + the `?` operator (return the error, and let destructors clean up) | Missed cleanup |
| `NULL` means absent | `Option<T>`: must be checked before use | NULL dereference |

This user-space program shows the two mappings that matter most: `Arc` (atomically reference-counted pointer) plays the role of `kref`, and `Mutex<T>` makes "protected by this lock" part of the type. Four threads each add 1,000 to a shared counter. Notice that no line unlocks or frees anything explicitly. It prints `events = 4000`.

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

Try deleting `Arc::clone` and using `stats` directly in the thread: it won't compile, because each thread would need to own the same value. Try writing `stats.events += 1` without `lock()`: it won't compile either, because `Mutex` has no such field.

**Where the guarantees stop.** Rust Binder's first CVE was a race that corrupted a linked list inside `unsafe` code ([CVE-2025-68260](https://lore.kernel.org/all/2025121614-CVE-2025-68260-558d@gregkh/)). It crashed the kernel; there was no sign it was exploitable. It happened exactly where the compiler had been told "trust me".

## 10.3 How kernel Rust is layered

### The concept

**What it is.** A kernel adopting Rust wraps its existing C code in three layers:

1. **Bindings.** Raw, machine-generated Rust declarations of the C functions and structs, produced by a tool that reads the C headers (in Linux the tool is `bindgen`, and the abstractions live in the `rust/kernel/` directory). Calling them is `unsafe`, because the compiler knows nothing about the C side's rules.
2. **Abstractions.** Hand-written safe Rust types that wrap those calls and turn C conventions into types. An acquire/release pair becomes a constructor and a destructor. A negative error code becomes a `Result` (a value that is either a success value or an error, and must be checked). "May be NULL" becomes `Option`. All the `unsafe` code lives in this layer.
3. **Drivers.** Ordinary safe Rust that uses only the abstractions.

**Why it exists.** Safe code is only as sound as the wrappers it calls. Concentrating every `unsafe` call in one reviewed layer means one subsystem expert gets the hard part right once, and every driver author after that can't get it wrong.

**How it works, following one example.** A driver wants to take a kernel mutex.

1. The bindings declare the C functions `mutex_lock()` and `mutex_unlock()` as `unsafe` Rust functions.
2. The abstraction defines `Mutex<T>`. Its `lock()` method calls the C `mutex_lock()` inside an `unsafe` block and returns a guard. The guard's destructor calls `mutex_unlock()`.
3. The driver calls `lock()`, uses the data through the guard, and lets the guard go out of scope. It never writes `unsafe` and can't forget to unlock.

**Bridge from the VMM side.** rust-vmm (the crates under Firecracker and Cloud Hypervisor) has exactly this shape. `kvm-bindings` is generated from the KVM user-space API headers, `kvm-ioctls` wraps the raw ioctls in safe types such as `VcpuFd`, and the VMM calls only the safe layer. Kernel Rust does the same against the kernel's internal C API.

```mermaid
flowchart TB
    D["Driver (safe Rust)<br/>e.g. Rust Binder, Nova"] -->|"uses only"| A["Abstractions: rust/kernel/<br/>safe wrappers; the unsafe blocks live here,<br/>each with a SAFETY comment"]
    A -->|"unsafe calls"| B["Bindings: generated by bindgen<br/>from the C headers"]
    B --> C["C kernel<br/>memory management, locking, driver core, ..."]
    classDef safe fill:#e8f5e9,stroke:#2e7d32
    classDef unsafeC fill:#fff4d6,stroke:#b08900
    class D safe
    class A,B unsafeC
```
**Figure 10.2: The safety boundary is the abstraction layer. Review effort concentrates on the yellow layers.**

#### What a kernel can't take from normal Rust

Three things that user-space Rust takes for granted don't hold inside a kernel.

**1. No standard library.** Rust's standard library (`std`) provides files, threads, networking and a global heap, all built on system calls to an OS. Inside the kernel there's no OS underneath to call. Kernel Rust uses only `core`, the part of the language that needs nothing from an OS (integers, slices, `Option`, `Result`, traits), plus the kernel's own crate of abstractions.

**2. Allocation can fail, and must say whether it may wait.**

- *Can fail:* user-space Rust treats running out of memory as fatal and aborts. A kernel can't abort; it must return an error to whoever asked. So every kernel allocation returns a `Result`.
- *May it wait?* When memory is short, the allocator can free some by writing data out or reclaiming caches, which means pausing ("sleeping") the calling thread. That's fine in ordinary code. It's forbidden in **atomic context**: code running with a spinlock held or inside an interrupt handler, where the CPU can't switch to another thread (Chapter 2). Sleeping there would hang or deadlock the CPU. So each allocation states which situation it's in.

**3. Some objects must never move.** A lock with threads waiting on it, a wait queue, or a node in a linked list is pointed at by other structures once it's initialized. Normal Rust moves values freely (returning a struct from a function copies its bytes to a new address). Moving such an object would leave every pointer to it aiming at the old address:

```mermaid
flowchart LR
    subgraph BEFORE["Before: node lives at address 0x1000"]
        direction LR
        P1["prev node"] -->|"next = 0x1000"| N1["node @ 0x1000"]
        N1 -->|"next"| X1["next node"]
        X1 -->|"prev = 0x1000"| N1
    end
    subgraph AFTER["After a move to 0x2000"]
        direction LR
        P2["prev node"] -->|"next = 0x1000"| OLD["0x1000: stale bytes"]
        X2["next node"] -->|"prev = 0x1000"| OLD
        N2["node @ 0x2000<br/>nobody points here"]
    end
    BEFORE ~~~ AFTER
    classDef bad fill:#fdecea,stroke:#c62828
    class OLD bad
```
**Figure 10.3: Why pinning exists. The neighbours still point at the old address after a move. Pinning makes such a move a compile error.**

Rust's answer is **pinning**: wrapping a pointer in `Pin` promises that the object behind it will never move again, and the compiler refuses code that would move it.

### In Linux

From the kernel's [general information](https://docs.kernel.org/rust/general-information.html) page:

- **`bindgen`** is the tool that reads C headers and writes the Rust **bindings**. The **abstractions** live under **`rust/kernel/`** in the kernel tree, in the `kernel` crate. The kernel's rule is that "leaf" modules such as drivers must not call the bindings directly; if an abstraction is missing, the subsystem should add one.
- Kernel Rust can link only **`core`**, never `std`, plus the `kernel` crate.
- **`KBox<T>`** (owning pointer to one heap object) and **`KVec<T>`** (growable array) are the kernel's heap types. Their constructors and `push` take **GFP flags** and return a `Result`. GFP flags ("get free pages", the historical name) are the same flags C code passes to `kmalloc()`. The two to know: **`GFP_KERNEL`**, meaning "you may sleep while finding memory", used in ordinary code, and **`GFP_ATOMIC`**, meaning "never sleep; fail instead", used in atomic context.
- **`Pin`** and the kernel's pinned-initialization macros (such as `pin_init!`) build objects like mutexes and wait queues directly in their final location, so they never move. This is the part that looks least like user-space Rust; nice to know, not interview core.

## 10.4 `unsafe`: what it means and where it's allowed

### The concept

**What it is.** An `unsafe` block is a region of code where Rust allows a few operations the compiler can't check. The main ones: calling a function written in C, following a raw pointer, and accessing a mutable global.

**What it is not.** It does not turn off the borrow checker or any other check. Ownership and borrowing rules still apply to ordinary references inside the block. It only unlocks the extra operations.

**Why it exists.** Some things are correct for reasons the compiler can't see. "This C pointer is valid because the C function that returned it succeeded" is knowledge about C code. Without `unsafe`, Rust could never call the existing kernel.

**Two kinds.**

- An **`unsafe` block** says: "I, the author of this block, guarantee the rules hold here."
- An **`unsafe fn`** is a function with a precondition the compiler can't check, so its *caller* must guarantee it and must call it from an `unsafe` block.

**How it's written, one example.** A function that skips a bounds check is fast but correct only for a non-empty slice. Notice the two conventions: the `# Safety` section says what the caller must guarantee, and the `// SAFETY:` comment says why this block is correct.

```rust
/// Returns the first element without a bounds check.
///
/// # Safety
/// `v` must not be empty.
unsafe fn first_unchecked(v: &[u32]) -> u32 {
    // SAFETY: the caller guarantees `v` is non-empty, so index 0 is in bounds.
    unsafe { *v.get_unchecked(0) }
}

fn first(v: &[u32]) -> Option<u32> {
    if v.is_empty() {
        return None;
    }
    // SAFETY: we just checked that `v` is non-empty.
    Some(unsafe { first_unchecked(v) })
}
```

`first()` is a tiny abstraction: it does the check once, and every caller of `first()` stays in safe code.

**What it costs.** A mistake inside `unsafe` is exactly as dangerous as a C bug, and the compiler won't help. Rust Binder's first CVE (section 10.2) is the example. The benefit is that you know where to look: a reviewer can read every `unsafe` block in a driver in minutes.

### In Linux

Every `unsafe` block in the kernel carries a `// SAFETY:` comment saying why its preconditions hold, and every `unsafe fn` documents under `# Safety` what its caller must guarantee. An abstraction establishes those guarantees once, for example "this pointer came from a successful allocation and is freed only in `drop`", so that drivers built on it need no `unsafe` at all.

**How to talk about this as a VMM engineer:** "The value isn't that there's no unsafe code; it's that the unsafe code is small, named, and reviewed once. That's how `kvm-ioctls` wraps the KVM ABI, and it's the same bet the kernel is making."

## 10.5 A minimal module

### The concept

**What a module is.** A **loadable kernel module** is a piece of kernel code, typically a driver, compiled separately and inserted into a running kernel, and removable later. It's the kernel's version of a shared library loaded at run time.

**Why modules exist.** A distribution kernel can't build in a driver for every possible device. Modules let it load only the drivers the hardware needs, and let a developer test a driver without rebooting.

**When its code runs.** At load time, the kernel runs the module's **init** function, which sets up its state and registers it with the right subsystem; if init fails, loading fails. At unload time, the kernel runs its **exit** function, which must undo everything init did. Every module also declares **metadata**: its name and license, which the kernel checks at load time.

**The Rust twist.** In Rust, the module's state is one struct. Init is the function that builds that struct, and exit is the struct's destructor (`Drop`). Since Rust always runs destructors, teardown can't be forgotten, and partial setup is cleaned up automatically when init fails.

### In Linux

This is the kernel's own `samples/rust/rust_minimal.rs` with its module parameters removed. Read it as C: the `module!` macro does the job of C's `module_init()`/`module_exit()` registration plus the `MODULE_LICENSE()` style metadata, `init()` is the init function, and `Drop` is the exit function. `pr_info!` is the kernel's `printk` at "info" level: it writes a line to the kernel log, which you read with `dmesg`.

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

**What happens, following it through.**

1. You run `insmod rust_minimal.ko` (or `modprobe rust_minimal`). The kernel loads the code and calls `init()`.
2. `init()` logs a line, creates an empty `KVec`, and pushes three numbers. Each `push` may need to grow the vector's buffer, so each may allocate and therefore takes GFP flags and returns a `Result`. `GFP_KERNEL` is right here because module init runs in the `insmod` process's own system call, with no spinlock held and no interrupt being handled, so it's allowed to sleep.
3. All three succeed, so `init()` returns `Ok(RustMinimal { numbers })`. The kernel keeps that struct as the module's state. The module is now loaded (`lsmod` lists it).
4. You run `rmmod rust_minimal`. The kernel drops the struct, which runs `drop()`: it logs the numbers and the exit line. Then the `KVec` inside is dropped too, freeing its memory. Nobody wrote a free.

**The failure path.** Suppose the second `push` fails because memory is short. The `?` returns the error from `init()` at once. The local `numbers` goes out of scope, so its first allocation is freed. The kernel sees an error from init and refuses to load the module; `insmod` reports "Cannot allocate memory". No `goto err` ladder, and no leak.

**What to notice.** The module's state is the returned struct, not a set of global variables, and cleanup lives in exactly one place.

## 10.6 Talking points

### The concept

- **Where Rust fits best:** new drivers, code that parses untrusted input (file formats, network packets, messages from apps), and IPC. These have clear boundaries and a high cost of memory bugs.
- **Where it's still hard:** core kernel paths built on patterns the borrow checker can't follow. Two examples:
  - **Intrusive lists:** C kernel code embeds the list's link pointers inside each object, so one object can sit on several lists at once without extra allocations. Many objects pointing at each other is exactly what ownership struggles to describe.
  - **Deferred freeing:** some kernel data is read without locks, and freed only after every reader that might still see it has finished. Linux's mechanism for this is RCU (read-copy-update, Chapter 2). The "is anyone still reading?" rule is about time, not scopes, so expressing it in safe types is ongoing work.
- **The cost:** two languages and toolchains to build, review and debug, and safe abstractions that must exist before a subsystem's first Rust driver can be written.

### In Linux

Binder went first because it's the IPC every Android app talks to: a large, security-critical parser of untrusted messages with a history of memory-safety bugs in C. **Your honest line:** say what you've read and written, connect it to rust-vmm if you've used it, and say you'd ramp on kernel Rust on the job. Overclaiming invites hard lifetime questions.

## Self-test

1. What is a use-after-free, and why is it so dangerous in a kernel?
   <details><summary>Answer</summary>Using a pointer to an object after it's been freed. The memory may now hold another object, possibly one an attacker filled, so the kernel reads or writes attacker-controlled data with full privileges.</details>
2. Why would a kernel team accept a second language at all?
   <details><summary>Answer</summary>Most serious security bugs (about 70% at Microsoft and in Chrome) are memory-safety bugs, and in a kernel each one can compromise the device. Rust removes those classes in safe code without adding a runtime or garbage collector.</details>
3. What does the borrow checker enforce?
   <details><summary>Answer</summary>Each object has one owner; no reference outlives its target; and at any moment there are either many read-only references or one writable one, never both.</details>
4. How does "one writable reference or many readers" prevent data races?
   <details><summary>Answer</summary>A data race needs two simultaneous accesses with at least one write. If a writer always holds the only reference, nothing else can access the data at the same time; sharing mutable data between threads must go through a lock or atomic.</details>
5. Map `kref_get()`/`kref_put()` and "field protected by a lock" to Rust.
   <details><summary>Answer</summary><code>Arc::clone()</code> / dropping the <code>Arc</code>; and <code>Mutex&lt;T&gt;</code>, where the data is only reachable through the lock guard, which unlocks when dropped.</details>
6. Can safe Rust deadlock or leak?
   <details><summary>Answer</summary>Yes to both. It prevents memory unsafety and data races, not lock-ordering mistakes, leaks or logic errors.</details>
7. What does an `unsafe` block allow, and what doesn't it turn off?
   <details><summary>Answer</summary>It allows calling C, following raw pointers and a few other unchecked operations. It doesn't disable the borrow checker; it means the author, not the compiler, vouches for those operations.</details>
8. What are the three layers of kernel Rust, and which one holds the `unsafe` code?
   <details><summary>Answer</summary>Generated bindings, hand-written safe abstractions, and drivers. The abstractions (<code>rust/kernel/</code> in Linux) hold the <code>unsafe</code> blocks, each with a <code>// SAFETY:</code> comment; drivers shouldn't call bindings directly.</details>
9. Why does `KVec::push` take GFP flags and return a `Result`?
   <details><summary>Answer</summary>Kernel allocation can fail (the kernel can't abort), and whether it may sleep depends on context: <code>GFP_KERNEL</code> may sleep, <code>GFP_ATOMIC</code> never does and is used where sleeping is forbidden.</details>
10. Why does kernel Rust need pinning?
    <details><summary>Answer</summary>Locks, wait queues and list nodes are pointed at by other structures once initialized. Moving one would leave those pointers aimed at the old address; <code>Pin</code> makes such moves a compile error.</details>
11. What replaces the `goto err_free` ladder, and what happens when `rust_minimal`'s second `push` fails?
    <details><summary>Answer</summary>Destructors (<code>Drop</code>) plus the <code>?</code> operator. The error returns from <code>init()</code>, the partly filled <code>KVec</code> is freed automatically, and the module fails to load.</details>
12. Rust Binder had a CVE. Doesn't that disprove the point?
    <details><summary>Answer</summary>No: it was a race inside an <code>unsafe</code> block, exactly where the guarantees are documented to stop. It shows why the unsafe layer must be small and reviewed, not that safe code failed.</details>
13. One-sentence status of Rust in Linux?
    <details><summary>Answer</summary>No longer experimental since December 2025; Binder is Rust-only in mainline from 7.4, and Rust kernel code already ships on Android 16 phones.</details>
