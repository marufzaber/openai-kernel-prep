# Chapter 10: Rust in the kernel

Both postings list Rust as preferred, and the Linux Kernel role names kernel Rust code alongside C. You're unlikely to be asked to write kernel Rust on a whiteboard. You will be asked how ownership compares with C, and where Rust belongs in a kernel. Be exact about your own experience level.

## 10.1 Where things stand (November 2026)

- Rust support was merged in 6.1 as an experiment. At the December 2025 Maintainers Summit the kernel community declared it no longer experimental ([LWN](https://lwn.net/Articles/1049831/)).
- Android's Binder IPC driver, rewritten in Rust, was merged in 6.18. The original C driver was removed in 7.4, in October 2026 ([Phoronix](https://phoronix.com/news/Linux-7.4-Char-Misc)).
- Android 16 devices on the 6.12 kernel already ship a Rust kernel module (ashmem), so Rust kernel code runs on millions of devices ([LWN](https://lwn.net/Articles/1050174/)).
- The Nova driver for NVIDIA GPUs is being merged in pieces, and the graphics subsystem has said it expects to require Rust for new drivers.
- The toolchain policy is to build with the Rust version in Debian stable.
- Rust is used in drivers at the edge of the kernel. Core subsystems aren't expected to depend on it soon.

For a device team this means Rust is a realistic choice for new drivers and IPC code today, on arm64.

## 10.2 What Rust removes, in C terms

| Bug class in C | What Rust does about it |
| --- | --- |
| Use-after-free, double free | Every value has one owner and is freed when the owner goes out of scope. The compiler rejects a reference that could outlive its value. |
| Data race | Either many shared references or one mutable reference, never both. Data inside a lock is reachable only through the lock guard. |
| Missed unlock or free on an error path | Destructors (`Drop`) run on every exit path. The `?` operator returns the error and still runs them. |
| NULL dereference | No null. An absent value is an `Option<T>` that must be checked. |
| Ignored error code | A `Result<T>` must be handled or explicitly discarded. |
| Out-of-bounds access | Slices carry their length and are bounds-checked. |

What it doesn't remove: logic errors, deadlocks, memory leaks (leaking is safe), and anything inside an `unsafe` block. The first CVE assigned to kernel Rust code was in Rust Binder.

This user-space program shows the two ideas that matter most, in terms you can map to `kref` and `mutex`. It compiles and prints `events = 4000`.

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

In C, "this field is protected by that lock" is a comment. Here it's a type, and forgetting the lock is a compile error.

## 10.3 How kernel Rust is layered

```text
drivers (safe Rust)           must not call C bindings directly
        │
        ▼
abstractions: rust/kernel/    safe wrappers; this is where `unsafe` lives,
        │                     each block with a SAFETY comment
        ▼
bindings: rust/bindings/      generated from C headers by bindgen
        │
        ▼
C kernel
```

- There's no standard library. Kernel code uses `core` and the `kernel` crate ([docs](https://docs.kernel.org/rust/general-information.html)).
- Abstractions turn C conventions into Rust ones: acquire and release become constructor and destructor, and integer error codes become `Result`.
- If the abstractions are sound, a driver written in safe Rust can't cause undefined behaviour. Review effort concentrates on the `unsafe` blocks.
- Allocation is explicit and fallible: containers take GFP flags and return a `Result`.
- Many kernel objects can't be moved once initialized (they contain list links or locks), so kernel Rust leans on `Pin` and pinned-initialization macros.

## 10.4 A minimal module

This is the kernel's own `samples/rust/rust_minimal.rs` with its module parameters removed. I couldn't build kernel Rust in my environment, so treat it as reading material, not tested code.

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

How to read it:

- `module!` generates the init and exit glue that `module_init()` and `module_exit()` give you in C.
- `init()` returns `Result<Self>`. The module's state is the returned struct, not a set of globals.
- Each `push(..., GFP_KERNEL)?` can fail. The `?` returns the error from `init()`, and the partly built `KVec` is freed automatically.
- `Drop` is the exit function. The `KVec` frees its memory after `drop()` returns.

## 10.5 Talking points

- **Where Rust fits best:** new drivers, parsers of untrusted input, and IPC. These are where memory-safety bugs concentrate.
- **Where it's still hard:** hot core paths built on intrusive lists, RCU and hand-tuned lifetimes, where the safe abstractions are young.
- **The cost:** two languages to build, review and debug, plus a toolchain floor to track.
- **The boundary:** every C call is `unsafe`. Good kernel Rust keeps that boundary small and documented.
- **Your honest line:** say what you've read and written, and that you'd ramp on kernel Rust on the job. Overclaiming Rust invites ownership and lifetime questions.

## Self-test

1. **What does the borrow checker enforce?** Aliasing or mutation, never both at once, and no reference outliving the value it points to.
2. **Can safe Rust deadlock or leak?** Yes to both. It prevents memory unsafety and data races, not logic errors.
3. **Where does `unsafe` live in kernel Rust?** In the abstractions under `rust/kernel`. Drivers aren't supposed to call bindings directly.
4. **Why does `KVec::push` take GFP flags and return a `Result`?** Kernel allocation depends on context and can fail; both are made explicit.
5. **What replaces the `goto err_free` ladder?** Destructors plus the `?` operator.
6. **One-sentence status?** No longer experimental since December 2025, with Android's Binder driver now Rust-only in mainline.
