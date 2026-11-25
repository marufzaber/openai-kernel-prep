# Chapter 20: Kernel development workflow: from a bug to a merged upstream patch

> **Why it matters:** The Linux Kernel posting prefers candidates who have had patches accepted into the official kernel, and that is your biggest gap on paper. Expect "walk me through how you'd get this fix into the kernel", "how do you find which commit broke this?" and "how do you test a kernel change?" in the kernel and behavioural rounds. This chapter teaches the workflow end to end, so you can answer fluently even before your first patch lands.

## At a glance

**How Linux is made.** Linux has no single team and no central code-review website. Thousands of developers coordinate by email. The code is split into areas called *subsystems* (KVM, networking, one driver family), and each has named *maintainers*: the people who review changes to that area and decide which to accept. You propose a change by emailing a *patch* (your diff plus a message explaining why) to that subsystem's maintainers and its public *mailing list*. Reviewers reply inline; you send revised versions until a maintainer applies it to their own git repository.

**How it gets released.** Linus Torvalds keeps the official repository, called *mainline*, and releases a new version every 9–10 weeks. New features may enter only during the first two weeks of each cycle, the *merge window*. After that, weekly *release candidates* (`-rc1`, `-rc2` …) take fixes only. The clock is fixed, so a feature that is ready a week after the window closes waits for the next cycle.

**How it reaches a device.** Products don't follow mainline's 10-week rhythm. They ship one *long-term support* (LTS) kernel for years and add only *backports*: copies of fixes that were first accepted into mainline. Android builds its kernels on top of LTS releases. So the only clean path for a fix to reach a phone or a headset is: into mainline first ("upstream first"), then backported down.

**How you work day to day.** You configure and build a kernel, then boot it in a virtual machine in seconds, which is a world you already know from the VMM side. You test in layers, from cheap static checks to fuzzers that run for days. When something worked in one version and broke in the next, you binary-search the history with `git bisect` to find the one commit that broke it.

### Key terms

- **Upstream / downstream** — upstream is the original project (here, mainline Linux). Downstream is anything built from it (an LTS branch, Android's kernel, a device kernel). Changes ideally flow from upstream down.
- **Mainline** — Linus Torvalds's git repository: the official Linux kernel that every release comes from.
- **Subsystem** — one area of the kernel with its own maintainers, mailing list and git repository, such as KVM for arm64 or the networking stack.
- **Maintainer** — a person responsible for a subsystem, who reviews patches for it and decides which to accept.
- **Mailing list** — a public email list where a subsystem's patches are posted and reviewed. Every message is archived forever at lore.kernel.org.
- **Patch / series** — a patch is one change sent as an email: a message explaining it, followed by the diff. A series is several related patches sent together, numbered 1/N, 2/N …
- **Tree** — kernel slang for a maintainer's git repository, where they collect the patches they have accepted.
- **Pull request** — in the kernel, an *email* from a maintainer to the next maintainer up (ultimately Linus) asking them to `git pull` a branch from the maintainer's tree. Not a GitHub pull request.
- **linux-next** — a tree rebuilt every day by merging every subsystem's queued work, so conflicts and breakage between subsystems show up before the merge window.
- **Merge window** — the roughly two weeks at the start of each cycle when Linus pulls new features into mainline.
- **Release candidate (`-rc`)** — a weekly test snapshot of mainline after the merge window. Only fixes go in between release candidates.
- **Regression** — something that used to work and stopped working after an update. Linux treats regressions as its highest-priority bugs.
- **Stable / LTS kernel** — stable releases (`6.12.1`, `6.12.2` …) add fixes to an already-released version. LTS (long-term support) versions get those fixes for years.
- **Backport** — copying a fix from a newer version (mainline) into an older branch (an LTS kernel).
- **Upstream first** — the rule "get the fix into mainline, then backport it", so that no product depends on code that exists only in its own copy.
- **ACK, GKI and KMI** — the Android Common Kernel (Google's downstream branches of LTS kernels), the Generic Kernel Image (one shared Android kernel binary), and the Kernel Module Interface (the frozen set of functions that phone makers' drivers may use). Section 20.3 explains all three.
- **Trailer** — a `Key: value` line at the end of a commit message, such as `Signed-off-by:` or `Fixes:`.
- **Signed-off-by / DCO** — your signature on a patch, certifying the Developer's Certificate of Origin: that you have the legal right to contribute the code under the kernel's license.
- **Kconfig / `.config`** — Kconfig is the system that declares every kernel build option. `.config` is the file that records which options you chose.
- **virtme-ng (`vng`)** — a tool that boots the kernel you just built inside QEMU/KVM in a few seconds, using your own machine's files as the guest's filesystem.
- **Test bots (0-day, syzbot, KernelCI)** — automated systems that build, boot and fuzz posted patches and trees, and email the developers about failures.
- **Fuzzing** — testing by feeding a program huge numbers of generated, semi-random inputs to find the ones that crash it.
- **Bisection** — binary search over commit history to find the first commit where a test starts failing.

```mermaid
flowchart LR
    P["Your patch<br/>(email)"] --> L["Subsystem list<br/>+ maintainer review"]
    L -->|"applied"| S["Subsystem tree<br/>(e.g. the KVM/arm64 tree)"]
    S --> N["linux-next<br/>(daily merge of all trees)"]
    S -->|"pull request in<br/>the merge window"| M["Mainline<br/>(Linus)"]
    M --> ST["Stable / LTS<br/>(backports)"]
    ST --> A["Android Common Kernel<br/>→ GKI"]
    ST --> D["Distro and<br/>device kernels"]
    N -.->|"test bots build, boot,<br/>fuzz and report back"| L
```

*Figure 20.1: the path of a patch. You only touch the first box; everything after "applied" runs on other people's trust in your maintainer.*

## 20.1 Who decides: maintainers, lists and trees

### The concept

**What it is.** In a large OS project, every area of the code has named owners who review changes to it and decide whether to accept them. Owners collect the changes they accepted and pass the batch to the owner above them, who accepts the *batch* without re-reviewing every change.

**Why it exists.** Volume. A Linux release has roughly 12,000–15,000 commits in a 9–10 week cycle. 13,000 commits over about 65 days is about 200 changes a day, every day. No single person can review 200 changes a day, and no single person understands all of them. Splitting review by area puts each change in front of someone who knows that code, and each person reviews a manageable slice.

Other projects solve the same problem with tools: Chromium and Android use OWNERS files and a code-review server, FreeBSD uses committers with area responsibilities, and companies use component teams. Linux does it with a plain-text file and email.

**What it means for you.** A contributor has two jobs: find the right owner, and make the change cheap for that owner to review.

### In Linux

**Finding the owner.**

- **The `MAINTAINERS` file** is a plain-text file at the top of the kernel source tree that maps file paths to the people and lists responsible for them. It's the routing table for every patch. Each entry has a title and lines with one-letter keys: `M:` maintainers, `R:` designated reviewers, `L:` the mailing list, `S:` status (for example "Maintained" or "Orphan"), `T:` the git tree, `F:` the file patterns the entry covers, and sometimes `P:` a link to that subsystem's own rules (KVM for arm64 has one).
- **`scripts/get_maintainer.pl`** is a script in the kernel tree that reads `MAINTAINERS` (and, optionally, git history) and prints who should receive a patch. You run it on the patch file itself, not on a guess, because a patch that touches two areas needs both sets of people. Its output is one line per person or list, tagged with their role, roughly like this:

```text
$ ./scripts/get_maintainer.pl out/0001-misc-foo-fix-stack-over-read.patch
Jane Maintainer <jane@example.org> (maintainer:FOO MISC DRIVER)
Some Reviewer <rev@example.org> (reviewer:FOO MISC DRIVER)
linux-kernel@vger.kernel.org (open list)
```

(The names are made up; the format is what you'll see.)

**Where review happens.**

- **On the subsystem's mailing list, in public, by email.** The patch arrives as plain text in the body of the email, not as an attachment, so reviewers can reply and quote any line they want to comment on ([submitting-patches](https://docs.kernel.org/process/submitting-patches.html)).
- **lore.kernel.org** is the public archive of every kernel mailing list, searchable and linkable. Every patch and every review comment ever sent is there, which is why commit messages link to it.
- **Patchwork** is a web tracker some subsystems use to see which posted patches are still waiting, accepted or rejected. You don't need to use it; maintainers do.

**How accepted patches travel.**

1. The maintainer applies your patch to their **tree**, usually to a branch named for the next release.
2. That tree is merged into **linux-next** every day, together with every other subsystem's tree, so a change that breaks some other subsystem shows up there, weeks before it could hit mainline.
3. In the next merge window, the top-level maintainer sends Linus a **pull request**: an email asking him to pull their branch. Linus pulls it without re-reviewing each patch, because he trusts the maintainer who already did. The kernel's docs call this the "chain of trust", and it's usually two or three links deep ([development process](https://docs.kernel.org/process/2.Process.html)).

That's also why sending a patch straight to Linus is almost never right: he relies on the subsystem maintainer having reviewed it, so a patch that skipped them has no reviewer.

**Interview angle.** "How would you get a fix into the kernel?" Start with "find the owner": `get_maintainer.pl` on the patch, the subsystem's mailing list, and the subsystem's own rules (its `P:` entry). That shows you know Linux is many small projects with one shared release.

## 20.2 The release cycle

### The concept

**What it is.** A **time-based release** schedule: the project ships on a fixed clock, not when a feature list is finished. Each cycle opens with a short window for new features, then a **feature freeze** during which only fixes are accepted while testers try release candidates, then the release.

**Why it exists.** Two reasons. A fixed clock makes releases predictable, so downstream users can plan and contributors know that missing one release costs a bounded wait, not an unknown one. And the freeze protects stability: the riskiest changes (new features) all land at the start, so the remaining weeks are spent finding and fixing what they broke, instead of breaking new things right up to the release.

### In Linux

![Figure 20.2: one development cycle](../figures/fig-20-2-release-cycle.svg)

*Figure 20.2: features only enter mainline in the two-week merge window. While mainline stabilises, linux-next is already collecting and testing features for the next cycle. Stable fix releases for X.Y begin once X.Y is out.*

Follow one cycle, say from version 7.3 to 7.4:

1. **Week 0: 7.3 is released, and the 7.4 merge window opens at once.** Over about two weeks, Linus pulls the subsystem trees. Their contents were reviewed and sat in linux-next during the previous cycle, so they've already had weeks of testing. The window closes with **`7.4-rc1`**.
2. **Weeks 2 to about 9: one release candidate a week.** Only fixes are accepted, and regressions get top priority. A normal cycle reaches somewhere between **`-rc6` and `-rc9`** before Linus judges it ready ([2.Process](https://docs.kernel.org/process/2.Process.html)).
3. **Week 9–10: 7.4 is released**, and the 7.5 merge window opens the same day. Mainline releases come every 9–10 weeks ([kernel.org releases](https://www.kernel.org/category/releases.html)), because two merge-window weeks plus seven or so weekly release candidates add up to that.
4. A new major number means nothing special: 5.0 simply followed 4.20 because the minor number had grown large.

**What this means for you as a contributor.**

- **A feature posted in week 5 of the 7.4 cycle can't be in 7.4.** The 7.4 merge window closed in week 2. If it's reviewed and applied, the maintainer queues it for the 7.5 merge window (around week 10–12), and 7.5 is released about one cycle later, around week 19–20. So plan on roughly two cycles, 4–5 months, from posting to a mainline release.
- **Fixes can go in at any time**, because fixing what's broken is exactly what the `-rc` weeks are for. Subsystems keep a separate "fixes" branch for them.
- **Avoid posting big series during the merge window.** Many maintainers stop applying new work while their trees are being pulled (the networking tree `net-next` closes entirely), and review slows because everyone is busy integrating.
- **"We don't cause regressions"** is the kernel's first rule: a change that breaks a user-space program that used to work is reverted, even if the program relied on odd behaviour ([handling regressions](https://docs.kernel.org/process/handling-regressions.html)). The reason is trust: if upgrading the kernel might break programs, users stop upgrading and stay on old kernels with old security bugs. Reported regressions are tracked by **regzbot**, a bot that follows each regression report on the mailing lists until a fix lands.

## 20.3 Stable, LTS and the Android kernel

### The concept

**What it is.** A **long-lived branch** is an old release that a product ships for years, which only takes **backports**: fixes copied from the main line after they were accepted there.

**Why it exists.** A product can't move to a new kernel every 10 weeks. Each mainline release brings over ten thousand changes, and a device needs weeks or months of validation (battery life, cameras, radios, certification) before a kernel ships. So products pick one release, stay on it, and take only the small set of fixes they need.

**Upstream first** is the rule that makes this safe: fix the bug in the main line first, then backport. If you fix it only in your branch, the fix is lost the day you move to a newer base, and you'll ship the same bug again.

Every private change a product carries is **fork debt**. It has to be re-applied (rebased) onto each new base, conflicts resolved and the result re-tested, again at every move, forever. The more private patches, the more each upgrade costs, which is why products end up stuck on old kernels.

Other OSes avoid much of this by owning the driver interface: Windows and macOS define a stable interface that drivers are written against. Android's answer, below, is to create such a stable interface for vendor drivers on top of Linux.

### In Linux

**Stable and LTS releases.**

- **Stable releases** (`X.Y.z`, for example 6.12.3) add fixes to a released version. For most versions they continue for only a little more than one cycle, until the next release is out.
- **Longterm (LTS) releases** get stable fixes for years. Each new LTS starts with a **2-year projected end of life**, extended when there's enough industry interest. In practice one LTS is chosen per year. Current ones include 6.18 and 6.12 (both projected to December 2028) and 6.6 and 6.1 (December 2027) ([kernel.org releases](https://www.kernel.org/category/releases.html)).
- **The stable rules** ([stable-kernel-rules](https://docs.kernel.org/process/stable-kernel-rules.html)), and the reason behind each:
  - *The fix must already be in mainline*, so the stable branch never contains a fix that the next version lacks (upstream first, enforced).
  - *It must be obviously correct and tested*, because stable users chose stability; a backport that introduces a new bug defeats the point.
  - *At most 100 lines, including context*, because small changes are easy to review and unlikely to break anything else.
  - *It must fix a real bug that bothers people*: a crash, a hang, data corruption, a real security issue, or a new device ID for an existing driver. No "theoretical race" fixes and no spelling fixes, because every change carries some risk, and only real harm justifies it.
- **How to request a backport:** add the line **`Cc: stable@vger.kernel.org`** to the patch you send for mainline. Once it lands in mainline, the stable maintainers pick it up automatically.

**Android Common Kernels (ACK).**

- The **Android Common Kernels** are Google's downstream branches of the kernel. `android-mainline` follows Linus's tree. Product branches are named `android<Android release>-<kernel version>`, for example `android14-6.1`, and each merges every new LTS release of its kernel version soon after it's published ([ACK](https://source.android.com/docs/core/architecture/kernel/android-common)).
- **GKI (Generic Kernel Image)** is one signed core kernel binary per architecture per LTS branch, built from ACK and shared by every device. The code specific to a chip or a board doesn't go into it; it's built as **vendor modules**, separately loadable driver files supplied by the chip or device maker ([GKI](https://source.android.com/docs/core/architecture/kernel/generic-kernel-image)).
- **KMI (Kernel Module Interface)** is the set of kernel functions and data types that vendor modules are allowed to use. It is kept stable for the life of that GKI branch. Because the interface doesn't change, Google can ship an updated core kernel without the vendor rebuilding its modules, which is the point of the whole design.
- ACK's own rules say "make all of your changes to upstream Linux" first. Patches in ACK carry a subject prefix that records where they came from ([ACK README](https://android.googlesource.com/kernel/common/+/refs/heads/android-mainline/README.md)):
  - **`UPSTREAM:`** cherry-picked unchanged from mainline.
  - **`BACKPORT:`** from mainline, but changed so it applies to the older code.
  - **`FROMGIT:`** taken from a maintainer's tree before it reached mainline.
  - **`FROMLIST:`** posted to a mailing list but not accepted yet.
  - **`ANDROID:`** Android-only; it will never be upstream.

```mermaid
flowchart TD
    M["Mainline (Linus)"] -->|"fix lands first"| LTS["LTS 6.12.y<br/>(backports only)"]
    M -->|"merged at every -rc"| AM["android-mainline"]
    LTS -->|"merged after each LTS release"| ACK["ACK branch<br/>android16-6.12"]
    AM -.->|"branched at LTS time"| ACK
    ACK --> GKI["GKI: one signed core kernel"]
    V["Vendor modules<br/>(chip and board drivers)"] -->|"use only the stable KMI"| GKI
    GKI --> DEV["Device"]
    V --> DEV
```

*Figure 20.3: every downstream kernel is a consumer of backports. A fix that isn't in mainline has no path to the device except a private patch.*

**Follow one fix down the chain.** You find a use-after-free in a driver that a headset ships with, on a 6.12-based kernel.

1. You reproduce it on current mainline, fix it there, and send the patch with `Fixes:` (naming the commit that introduced the bug) and `Cc: stable@vger.kernel.org`.
2. The maintainer applies it, and it reaches mainline in the next `-rc` (it's a fix, so it doesn't wait for a merge window).
3. The stable team sees the `Cc: stable` line. The `Fixes:` line tells them which releases contain the bug, so they apply the fix to every LTS that has it, including 6.12.y.
4. ACK's 6.12 branch merges that LTS release, a new GKI is built from it, and the device picks up the fix in its next update, without a single private patch.

**Interview angle.** "Why upstream rather than carry the patch?" Upstream code is reviewed by the people who know the subsystem best, tested by everyone's automated testing, and carried forward to every future version for free. A carried patch costs a rebase and a re-test at every kernel move. For a consumer device that ships on one LTS for years, upstreaming early is what makes moving to the next LTS cheap.

## 20.4 Building and booting a kernel fast

### The concept

**What it is.** The **inner loop** is the cycle you repeat dozens of times a day: edit, rebuild, boot, test.

**Why it matters.** Its speed decides your productivity. Flashing a kernel to a device and rebooting it takes minutes; booting the kernel you just built inside a virtual machine takes seconds. At 50 iterations a day, 3 minutes versus 10 seconds is the difference between 2.5 hours of waiting and 8 minutes.

**What makes it fast.**

1. **A small configuration**, so the build compiles only what the test needs.
2. **Incremental builds**: `make` recompiles only files whose sources (or included headers) changed, then relinks. After a one-file change that's seconds, not the minutes a full build takes.
3. **A VM that shares the host's filesystem**, so there is no disk image to build or copy, and your tests and tools are already there.

You know this world from the VMM side. Here you're the author of the guest kernel, and QEMU/KVM is just your test bench.

```mermaid
flowchart LR
    E["Edit a .c file"] --> B["vng -b<br/>(incremental build:<br/>seconds)"]
    B --> T["vng -- ./test.sh<br/>(boot in a VM, run test:<br/>seconds)"]
    T -->|"fails: read the log"| E
    T -->|"passes"| P["Run the wider tests<br/>(section 20.7)"]
```

*Figure 20.4: the inner loop. Every step runs on your workstation, so one iteration costs seconds, not the minutes a device flash would.*

### In Linux

**Configuration.**

- **Kconfig** is the configuration language of the `Kconfig` files spread through the source tree. Each file declares build options, such as "build the KVM module" or "enable the memory-error detector", along with their dependencies: `depends on X` means the option can only be enabled when X is, and `select Y` forces Y on when this option is enabled. It exists because Linux supports tens of thousands of options and drivers, and any one machine needs only a fraction of them.
- **`.config`** is the file at the top of the build tree that records your choices, one `CONFIG_<NAME>=` line each. `=y` builds the feature into the kernel image, `=m` builds it as a **module** (a separate file the kernel can load at run time), and a commented-out "is not set" line leaves it out.

The commands you'll use:

- `make defconfig` writes the architecture's default `.config`: a sane starting point.
- `make olddefconfig` keeps your `.config` and answers any options that are new in this source tree with their defaults. Run it after switching branches, because a newer tree may have options your file has never seen.
- `make localmodconfig` takes your current `.config` and disables every module that isn't loaded on this machine right now: a much faster build for testing on this machine.
- `make menuconfig` opens an interactive editor. Typing `/` searches for an option and shows what it depends on, which answers "why can't I enable this?".
- `scripts/config -e KASAN -d DEBUG_INFO_NONE` enables (`-e`) or disables (`-d`) options from a script. Follow it with `make olddefconfig` so dependencies are resolved.

**Building.** `make -j$(nproc)` builds with one job per CPU. Add `LLVM=1` to build with Clang instead of GCC. Cross-compiling (building on an x86 machine for arm64) is just `make ARCH=arm64 LLVM=1`, because Clang can generate code for every architecture from one binary, so you don't need a separate cross-compiler ([LLVM build docs](https://docs.kernel.org/kbuild/llvm.html)). A full default build takes minutes on a many-core machine; a rebuild after a one-file change takes seconds.

**Booting with virtme-ng.** **virtme-ng** (command `vng`) is a wrapper around QEMU/KVM that boots a kernel you just built with your host's root filesystem shared into the guest as a copy-on-write snapshot ([virtme-ng](https://github.com/arighi/virtme-ng)). It exists because booting a kernel normally needs a disk image with a whole operating system on it, and building and updating that image is slow. With `vng`, the guest sees your own files, including your tests and tools, and anything the guest writes goes into a throw-away layer, so the host's files are never changed.

What `vng -- ./my_test.sh` does, step by step:

1. It starts QEMU with KVM and hands it the kernel image you just built directly, so there is no bootloader and no disk.
2. The guest kernel boots and mounts your host's filesystem as its own root, with writes going to the throw-away layer.
3. It runs `./my_test.sh` inside the guest.
4. It shuts the guest down and exits with the script's exit status, so `vng` can be used in scripts, including `git bisect run` (section 20.8).

```sh
vng --kconfig                 # write a minimal .config that boots under QEMU
vng -b                        # build the kernel in the current tree
vng                           # boot it; you get a shell on your own filesystem
vng -- ./my_test.sh           # boot, run one command, exit with its status
vng -r                        # boot the host's installed kernel instead
vng -b --arch arm64 --root /opt/chroot/arm64   # cross-build and boot arm64
vng --debug   # then, in another terminal: vng --gdb   (attach gdb)
```

**Plain QEMU** is for when you need full control over the virtual machine, such as an arm64 `virt` board or your own minimal userspace:

```sh
qemu-system-aarch64 -M virt -cpu max -smp 4 -m 2G -nographic \
    -kernel arch/arm64/boot/Image -initrd initramfs.cpio.gz \
    -append "console=ttyAMA0 nokaslr" -s
```

- `-kernel` boots the kernel image directly, with no bootloader.
- `-initrd` passes an **initramfs**: a small archive of files that the kernel unpacks into memory and uses as its first root filesystem. A tiny one containing your test program is enough to boot.
- `-s` opens a gdb stub on TCP port 1234, so you can attach gdb and debug the guest kernel like a normal program. With `CONFIG_GDB_SCRIPTS`, gdb's `lx-symbols` command also loads symbols for modules.
- `nokaslr` turns off **KASLR** (kernel address space layout randomization), which loads the kernel at a random address on every boot to make exploits harder. Debugging needs it off because gdb's symbol addresses come from the built file, so they'd be wrong if the kernel moved ([gdb kernel debugging](https://docs.kernel.org/process/debugging/gdb-kernel-debugging.html)).

**How to say it as a VMM engineer:** "My inner loop is `vng -b`, then `vng -- test`. I can boot a fresh kernel in seconds because I've spent years on the other side of `KVM_RUN`. For arm64 I boot QEMU's `virt` machine, and I go to real hardware only for drivers and power management."

## 20.5 Writing a patch

### The concept

**What it is.** A **patch** is one change in a form a stranger can review: a message explaining it, followed by the diff.

**Why it has to be small and self-contained.** A good patch is **one logical change** that **builds and works on its own**. Three things depend on that:

- **Review.** A reviewer has minutes, not hours. One idea per patch can be checked in one sitting; five mixed ideas can't.
- **Bisection** (section 20.8) tests individual commits. If a commit in the middle of your series doesn't build, anyone bisecting through it hits a dead end.
- **Backporting.** The stable team wants to take *just* the fix. If your fix is mixed with a refactoring, they must take both or untangle them.

So refactoring goes in a separate patch from behaviour changes, and a series is ordered so every prefix of it builds.

**Why the message matters as much as the code.** Years later, someone running `git blame` on a strange line finds your commit and needs to know *why* it is that way. The diff shows what changed; only the message can say what problem it solved, why it mattered, and why this fix was chosen.

**The sign-off.** Each change carries a **sign-off**: a statement that you have the legal right to contribute it under the project's license. The project needs it because it redistributes the code; if code was copied from somewhere it shouldn't have been, the sign-off records who certified it.

### In Linux

The rules come from [submitting-patches](https://docs.kernel.org/process/submitting-patches.html).

**The subject line.** `subsystem: summary`, no more than 70–75 characters, saying what *and* why. The prefix tells maintainers and readers of `git log --oneline` at once whose area it is. Copy the prefix that area already uses: `git log --oneline <file>` shows it.

**The body.**

- **The problem first:** the symptom, and the exact crash message or log line, because that is what someone will paste into a search engine.
- **Then the fix**, in plain English.
- **Imperative mood:** "Use scnprintf()", not "This patch uses". The kernel's rule is to write as if you are giving the codebase an order to change its behaviour.
- **Quantify any performance claim**, because "faster" can't be reviewed but "cuts p99 latency from 4 ms to 1 ms on X" can.
- **Refer to other commits as** `<12+ hex characters> ("subject")`. The 12 characters stay unique even in a repository with millions of commits, where a 7-character short hash can match several, and the subject lets humans recognize it.

**Trailers**, the `Key: value` lines at the end, each read by people *and* by tools:

- **`Fixes: <sha> ("subject")`** names the commit that introduced the bug, on one line that is never wrapped. The stable team and their tools use it to decide which releases need your fix: every release that contains that commit.
- **`Reported-by:`** credits whoever reported the bug (a person or a bot), and **`Closes: <URL>`** links to the report. **`Link:`** points to background discussion, preferably on lore.kernel.org.
- **`Cc: stable@vger.kernel.org`** requests the backport (section 20.3).
- **`Signed-off-by: Real Name <email>`** is your certification of the **Developer's Certificate of Origin** (DCO): you wrote the code, or you have the right to pass it on under the kernel's license. Every person who handles the patch on its way to mainline adds their own, so the chain records who passed it along.
- **`Reviewed-by:`, `Tested-by:` and `Acked-by:`** are tags that other people give you on the list. `Reviewed-by` means they did a real technical review, `Tested-by` that they ran it, and `Acked-by` that a maintainer of affected code agrees with it. You copy them into the next version of the patch; if that version changed substantially, drop them and say so, because the reviewer approved something different.

**Below the `---` line** goes anything that shouldn't enter the permanent history, such as the "changes since v1" list. When a maintainer applies your email with `git am` (git's "apply mailbox" command, which turns a patch email back into a commit), everything between `---` and the diff is discarded.

![Figure 20.5: anatomy of a patch email](../figures/fig-20-6-patch-anatomy.svg)

*Figure 20.5: the parts of a patch email. The subject, body, trailers and diff become the commit; the notes below `---` stay only in the email archive.*

**Tools and AI.** The kernel's rules say AI agents must not add `Signed-off-by:`, because only a human can legally certify the DCO, and that human must understand and be able to defend every line ([coding assistants](https://docs.kernel.org/process/coding-assistants.html)). Say in the message which tools helped, including the tool that found the bug ([tool-generated content](https://docs.kernel.org/process/generated-content.html)).

**Not welcome:** drive-by style clean-ups of code you aren't otherwise changing, such as fixing everything `checkpatch.pl` complains about in a file. They cost reviewer time, they make `git blame` point at the clean-up instead of the real history, they cause conflicts when other fixes are backported, and they fix nothing for users. The networking subsystem says so explicitly, and most others agree. `drivers/staging/`, where immature drivers are cleaned up before graduating, is the exception.

### Worked example

Chapter 14, D8 has a `read()` handler that ignores the caller's length and offset and trusts `snprintf()`'s return value (the fixed version is in `code/kernel/review_fixes.c`). Here it is as an upstream patch against a made-up driver, `drivers/misc/foo.c`. The `Fixes:` hash is a placeholder.

First, the names in the code:

- **`copy_to_user(to, from, n)`** copies `n` bytes from kernel memory into a user program's memory. It is the only safe way to write to a user pointer, because the user's page may not be mapped and the address must be checked. It returns the number of bytes it could *not* copy, so non-zero means failure.
- **`__user`** marks a pointer as pointing into user memory, so the static checker sparse (section 20.7) can flag code that dereferences it directly.
- **`snprintf()`** returns the length the output *would* have had, which may be more than the buffer holds. **`scnprintf()`** returns the number of characters *actually stored*.
- **`simple_read_from_buffer(ubuf, len, off, kbuf, n)`** implements the usual `read()` rules for data in a kernel buffer: it copies at most `len` bytes starting at file offset `*off`, advances `*off`, and returns 0 when the reader has reached the end.

Why the original is a bug, with numbers: the device name is 200 characters. `snprintf()` writes 63 of them plus the terminating NUL into the 64-byte `kbuf`, but returns 201 (200 characters plus the newline). `copy_to_user()` then copies 201 bytes from a 64-byte buffer, so 137 bytes of whatever sits next to `kbuf` on the kernel stack are leaked to user space. It also ignores `len`: a reader asking for 16 bytes gets 201 written into its 16-byte buffer. And because it ignores `*off`, every `read()` returns the data again, so `cat`, which reads until it gets 0, never stops.

```text
From: Your Name <you@example.com>
Subject: [PATCH] misc: foo: fix stack over-read in foo_read()

foo_read() formats the device name into a 64-byte stack buffer with
snprintf() and copies the returned length to user space. snprintf()
returns the length the output would have had, not what was stored, so
a name of 64 characters or more makes copy_to_user() read past kbuf
and leak kernel stack contents to user space.

It also ignores len and *off: a short user buffer is overrun, and a
reader that loops until EOF (cat) never sees EOF.

Use scnprintf(), which returns the number of bytes actually stored,
and simple_read_from_buffer(), which bounds the copy by len, advances
*off and returns 0 at EOF.

Fixes: 0123456789ab ("misc: foo: add character device interface")
Cc: stable@vger.kernel.org
Signed-off-by: Your Name <you@example.com>
---
 drivers/misc/foo.c | 4 ++--
 1 file changed, 2 insertions(+), 2 deletions(-)

diff --git a/drivers/misc/foo.c b/drivers/misc/foo.c
index 1a2b3c4d5e6f..6f5e4d3c2b1a 100644
--- a/drivers/misc/foo.c
+++ b/drivers/misc/foo.c
@@ -118,7 +118,7 @@ static ssize_t foo_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
 {
 	struct foo *dev = f->private_data;
 	char kbuf[64];
-	int n = snprintf(kbuf, sizeof(kbuf), "%s\n", dev->name);
+	int n = scnprintf(kbuf, sizeof(kbuf), "%s\n", dev->name);
 
-	return copy_to_user(ubuf, kbuf, n) ? -EFAULT : n;
+	return simple_read_from_buffer(ubuf, len, off, kbuf, n);
 }
```

What to notice:

- The subject names the subsystem (`misc: foo:`) and the bug class (stack over-read).
- The body leads with the harm a user would care about (an information leak), and every claim about an API can be checked against its documentation.
- `Fixes:` plus `Cc: stable` send it to every LTS that has the bug, with no further work from you.

**The commands, in order, and why each one:**

```sh
git commit -s                                  # -s adds your Signed-off-by line
./scripts/checkpatch.pl --strict -g HEAD       # style and common-mistake checks
git format-patch -1 --base=auto -o out/        # turn the commit into an email file
./scripts/get_maintainer.pl out/0001-*.patch   # who gets it
git send-email --to=<maintainers> --cc=<lists> out/0001-*.patch
```

- **`checkpatch.pl`** is the kernel's script that checks a patch for style problems and common mistakes. Reviewers expect it to be clean (or the remaining warnings justified), so run it before they do.
- **`git format-patch`** writes each commit as a ready-to-send email file. `--base=auto` adds a `base-commit:` line saying which commit the patch applies on top of, so the test bots apply it to the right tree.
- **`git send-email`** sends those files as plain-text emails without letting an email client reformat them. Mail clients that wrap long lines or turn tabs into spaces corrupt the diff so it no longer applies.
- For a **series**, add `--cover-letter`: it creates patch `0/N`, an introduction that explains what the whole series does and why, and that reviewers reply to about the series as a whole.

**b4** is the kernel community's own patch tool, and it wraps all of the above ([docs](https://b4.docs.kernel.org/)). It's the easier path for a first-timer:

- `b4 prep -n foo-read-fix` starts a branch for a new series.
- `b4 prep --edit-cover` writes the cover letter.
- `b4 prep --auto-to-cc` fills in recipients using `get_maintainer.pl`.
- `b4 prep --check` runs `checkpatch.pl`.
- `b4 send --reflect` sends a copy only to you, so you can check what it will look like.
- `b4 send` sends it. kernel.org offers a web endpoint, so this works even if your mail provider gives you no way to send raw email (SMTP).
- `b4 trailers -u` collects `Reviewed-by:` and similar tags from replies on the list and adds them to your commits.
- Maintainers use `b4 am` or `b4 shazam` to fetch a series from lore and apply it.

## 20.6 Review, revisions and patience

### The concept

**What it is.** Review is a conversation about your change, and the author owns it: you drive it to a conclusion.

**How it works.** Every comment gets a reply, either a change in the next version or a reason why not. Each new version is complete on its own (reviewers shouldn't have to piece v1 and v2 together) and says what changed since the last. Reviewers are volunteers or are paid to do something else, so silence usually means "busy", not "no".

### In Linux

```mermaid
sequenceDiagram
    participant Y as You
    participant L as List + maintainer
    participant B as Test bots
    Y->>L: [PATCH 0/3] v1 + cover letter
    B-->>Y: build warning on arm64 (fix it in v2)
    L->>Y: inline review comments
    Y->>L: reply to every comment (inline, no top-posting)
    Y->>L: [PATCH v2 0/3], changelog below ---, link to v1
    L->>Y: Reviewed-by: ...
    Y->>L: v3 only if needed (b4 trailers -u keeps the tags)
    L->>Y: "Applied to <tree>/next, thanks"
    Note over L: next merge window → mainline -rc1
```

*Figure 20.6: the normal life of a patch. Two or three versions are normal, and a week of silence is normal too.*

- **Expect comments within 2–3 weeks, and wait at least one week before pinging or resending**, longer during a merge window ([submitting-patches](https://docs.kernel.org/process/submitting-patches.html)). Busy lists receive hundreds of patches a week, and reviewers work through them in batches. A resend with no changes is marked `[PATCH v2 RESEND]`; a changed patch gets a new version number.
- **Put the version changelog below the `---`**, newest first, crediting the reviewer who asked for each change, and link to the previous version on lore so reviewers can see the old discussion:

```text
---
v2:
 - Use simple_read_from_buffer() instead of open-coding the *off checks (Jane)
 - Add Cc: stable
v1: https://lore.kernel.org/r/<message-id>
```

- **Reply inline, in plain text, without top-posting.** Top-posting means writing your reply above the quoted message; on kernel lists you quote the line you're answering and write directly below it, so each answer sits next to its question in the archive. Answer every point. If you disagree, explain why with evidence, and accept the maintainer's decision.
- **Bot reports.** The Intel **0-day bot** (it signs as "kernel test robot") builds posted patches on many architectures and configurations and emails any new warning or failure. If it reports a problem in your posted patch, fix it in the next version of *that* patch. Its suggested `Reported-by`/`Closes` tags are only for separate fix patches, because your patch never landed broken, so there's nothing to credit.
- **Review other people's patches.** It's the fastest way to learn a subsystem, and maintainers notice who helps. A `Reviewed-by:` from you must mean you did a real technical review; a `Tested-by:` means you ran it.

**Interview angle.** "Tell me about a hard code review." Use the same shape: what the reviewer objected to, what evidence you brought, what changed in v2, and what you'd do differently next time.

## 20.7 Testing a kernel change

### The concept

**Why kernel testing is layered.** Kernel bugs are expensive, because a crash takes down the whole machine rather than one program. They are also hard to reproduce, because many depend on timing between CPUs or rare hardware states. No single kind of test catches everything, and the thorough ones are slow. So you test in layers, cheapest first, and each layer catches a different kind of bug:

1. **Static analysis** reads the code without running it and flags suspicious patterns. It costs seconds, so it runs on every build.
2. **Unit tests** call one function with chosen inputs and check the outputs. They take seconds and catch logic errors in edge cases.
3. **Integration tests** exercise the real interface from a user program (system calls, ioctls, files in `/sys`). They catch bugs between components.
4. **Sanitizers** are compile-time options that add checks to every memory access or lock operation, turning silent corruption into a loud report at the moment it happens (Chapter 5). They slow the kernel down, so they run in testing, not in products.
5. **Fuzzing** generates huge numbers of semi-random inputs, keeping the ones that reach new code. It finds the inputs nobody thought of, but needs hours to days.
6. **Testing on real hardware**, because emulators don't have your chip's bugs, timings or power states.

### In Linux

- **KUnit** is the kernel's unit-test framework: tests are kernel code that calls a function inside the kernel and checks its results. `./tools/testing/kunit/kunit.py run` builds and runs them in **User-Mode Linux** (a build of the kernel that runs as an ordinary process on your host, so no VM is needed) by default, or under QEMU with `--arch`. Use it for one function's edge cases.
- **kselftest** is a collection of user-space programs under `tools/testing/selftests/` that test kernel interfaces from the outside, the way real programs use them. KVM has a large suite: small programs that create VMs through the same ioctls your VMM uses. Run them inside `vng` with `make -C tools/testing/selftests TARGETS=kvm run_tests`.
- **sparse** is a static checker that understands kernel-specific annotations. It catches a `__user` pointer dereferenced directly, values mixed up between little- and big-endian types, and locks taken without the matching release. Run it as part of the build with `make C=1` (files being recompiled) or `make C=2` (all files).
- **smatch** is a static checker for logic bugs: unchecked error returns, off-by-one errors, array indexes that a user can control. Run it with `smatch_scripts/kchecker drivers/foo/`.
- **Coccinelle** applies *semantic patches*: descriptions of a code pattern, such as "a call to X whose result is never checked", that it finds or rewrites across the whole tree, however the code is formatted. `make coccicheck MODE=report` runs the kernel's collection of these checks.
- **syzkaller** is a fuzzer for the kernel's system-call interface. It generates programs made of random system calls and keeps the ones that reach new kernel code (it's *coverage-guided*). **syzbot** runs syzkaller continuously on upstream kernels and emails each crash with a reproducer program. To have syzbot test your fix, reply to its report with `#syz test: <git tree> <branch>`.
- **The 0-day bot and KernelCI** build and boot-test posted patches and trees automatically. KernelCI runs on a lab of real boards, which catches hardware-specific failures. You don't run them; you read and act on their reports.

Before posting, also build with `W=1` (extra compiler warnings that are off by default because older code would trigger them) and with the debug options from Chapter 5:

- **KASAN** (Kernel Address Sanitizer) detects use-after-free and out-of-bounds memory accesses as they happen.
- **lockdep** records the order in which locks are taken and warns the first time two locks are ever taken in opposite orders, which could deadlock, even if no deadlock actually happened in this run.
- **KCSAN** (Kernel Concurrency Sanitizer) detects data races: two CPUs accessing the same memory at the same time, at least one of them writing, without synchronization.

For a new interface, ship a selftest and a syzkaller description of the interface with it, so the bots can test it forever after.

**Interview angle.** "How do you validate a kernel change?" Static checks and `W=1` clean; a KUnit test or selftest that fails before the change and passes after; a run under KASAN and lockdep; fuzzing for any new interface; a before/after benchmark if it touches a hot path; then real hardware. Name what each layer catches.

## 20.8 Finding a regression with bisection

### The concept

**What it is.** Bisection is binary search over a project's history to find the first commit at which a test starts to fail.

**Why it works.** Something worked in release A and fails in release B, with thousands of commits in between. Suppose that once the bug was introduced, every later commit has it too. Then the commits, in order, look like "good, good, …, good, bad, bad, …, bad", with exactly one flip. Test the middle commit: if it's bad, the flip is at or before it; if it's good, after it. Either way you discard half the suspects. N suspects need about log₂(N) tests, because each test halves N until one is left.

- 16 suspects: log₂ 16 = 4 tests.
- A whole release, roughly 12,000–15,000 commits: log₂ 13,000 ≈ 13.7, so about 14 tests. Each test is a build plus a boot, a few minutes, so the whole search fits in an afternoon, and it can run unattended.

**What it needs.**

- **An automated, reliable test.** A *flaky* test, one that sometimes fails on good code, gives one wrong answer, the search keeps the wrong half, and every later step is wasted. If the bug is intermittent, make the script repeat the test several times and call the commit good only if all runs pass.
- **Commits that build.** If a midpoint doesn't build, it can't be tested, which is why section 20.5 insists that every commit builds on its own.

### In Linux

![Figure 20.7: bisecting 16 suspects](../figures/fig-20-5-bisect.svg)

*Figure 20.7: each answer throws away half the range: 4 tests for 16 commits, and about 14 for a whole release.*

**Follow one example.** A guest stopped booting after you upgraded the host kernel from 7.3 to 7.4-rc1.

```sh
git bisect start
git bisect bad  v7.4-rc1         # first version known to be broken
git bisect good v7.3             # last version known to work
git bisect run ./bisect-test.sh  # git checks out each midpoint and runs the script
git bisect log > bisect.log      # keep it; attach it to the report
git bisect reset                 # go back to where you started
```

```sh
#!/bin/sh
# bisect-test.sh: exit 0 = good, 1 = bad, 125 = skip (this commit can't be tested)
make olddefconfig >/dev/null && make -j"$(nproc)" >/dev/null || exit 125
vng -- ./repro.sh                 # boot this kernel, run the reproducer, return its status
```

What happens in each round:

```mermaid
flowchart TD
    A["git checks out the commit<br/>halfway between good and bad"] --> B["script: make olddefconfig + build"]
    B -->|"build fails"| S["exit 125: skip,<br/>git tries a nearby commit"]
    B -->|"build ok"| C["vng boots it and runs repro.sh"]
    C -->|"exit 0"| G["mark GOOD:<br/>the bug is in the later half"]
    C -->|"exit 1 to 127, not 125"| D["mark BAD:<br/>the bug is in the earlier half"]
    G --> E{"one suspect left?"}
    D --> E
    S --> A
    E -->|"no"| A
    E -->|"yes"| F["print the first bad commit"]
```

*Figure 20.8: one round of `git bisect run`. The script's exit code is the whole interface between git and your test.*

- **The exit codes.** 0 means good. Any code from 1 to 127 except 125 means bad. **125 means "skip"**: this commit can't be tested for an unrelated reason (it doesn't build or doesn't boot), so git picks a nearby commit instead. 125 was chosen because 126 and 127 already mean "command not executable" and "command not found" in POSIX shells. A code above 127 aborts the bisection ([git-bisect](https://git-scm.com/docs/git-bisect)).
- **Why `make olddefconfig` in the script:** each midpoint may have Kconfig options your `.config` has never seen, and without defaults the build would stop and ask questions.
- **Check the result.** Revert the culprit on top of the bad kernel and confirm the bug goes away. That proves the culprit, and it's also your `Fixes:` tag.
- **Report it** to the culprit's author and mailing list, ideally as a reply to the original patch on lore, with the bisect log attached. Regressions get priority because of the no-regressions rule ([bug-bisect](https://docs.kernel.org/admin-guide/bug-bisect.html)).
- **Narrow the range first.** Test released versions before bisecting individual commits. If you're confident the bug is in one area, `git bisect start -- mm/ fs/` only considers commits that touch those paths, which cuts the number of rounds.

**How to say it as a VMM engineer:** "A host kernel upgrade broke a guest. I bisected with `vng` booting each candidate kernel and running the guest boot as the test: about 14 rounds for a release, all automated."

## 20.9 Reading kernel code fast

### The concept

No one reads a tree of tens of millions of lines from top to bottom. You navigate: jump to definitions and callers, read the history of the lines you care about, and read the design discussion behind them. Documentation tells you the intent; history tells you why the code is the way it is.

### In Linux

- **elixir.bootlin.com** is a website with a cross-referenced copy of the kernel source for every version. Click any identifier to see where it is defined and every place it is used. It's the fastest way to answer "who calls this?".
- **Locally:** `make cscope` or `make gtags` build an index for editors that support those tools. `make compile_commands.json` writes the exact compiler command for each file, which lets clangd (the C language server behind most editors' "go to definition") understand the code the way the compiler does. `git grep` is fast enough for most plain-text searches.
- **History:** `git log -p --follow <file>` shows every change to a file, even across renames. `git blame -w <file>` shows the commit that last changed each line, ignoring whitespace-only changes; read that commit's message to learn why. `git log -S'symbol'` finds the commits where a given string appeared or disappeared.
- **Discussion:** search lore.kernel.org for the patch's subject to read its review thread, often the best explanation anywhere. `b4 mbox <message-id>` downloads the whole thread.
- **Design:** `Documentation/` in the tree (rendered at docs.kernel.org), and **LWN.net**, a news site whose kernel articles explain new subsystems better than anything else. Search LWN for any feature name before an interview.
- **A reading order for a new subsystem:** its `Documentation/` page; its `MAINTAINERS` entry; the header that defines its main structs; its entry points (the `file_operations` table of functions a driver provides for `open`/`read`/`ioctl`, a driver's `probe()` function that runs when matching hardware is found, or the ioctl handler); then recent `git log` to see what's actively changing.

## 20.10 Your first three patches

Pick work in an area you already know, where the maintainer will see that you understand the domain. For you, that's KVM and virtio. All three below are small, reviewable, and wanted.

1. **Review and test someone else's KVM series.** Apply it with `b4 shazam`, run the KVM selftests in `vng`, and reply with what you tested and a `Tested-by:` (or with the bug you found). It costs the maintainer nothing, it's useful to them, and it teaches you the list's norms before you post anything yourself.
2. **Fix the documentation for an ioctl you've used.** `Documentation/virt/kvm/api.rst` is the written contract between KVM and VMMs like yours. If something you hit as a VMM author is missing or wrong there, a documentation patch is small, easy to review, and valued. Check the current text and its git history first, so you're sure it's actually wrong.
3. **Add a KVM selftest for a behaviour your VMM depends on**, such as an ioctl's error case, an exit reason or a capability check, under `tools/testing/selftests/kvm/`. It's real code, it runs in `vng`, it protects your own VMM from future regressions, and you can explain it in an interview from both sides of the ioctl.

After that, fix a bug that one of the tools reports (smatch, sparse, `W=1`, syzbot) in code you understand, with a `Fixes:` tag. Avoid pure style clean-ups (section 20.5).

**Interview angle, with no upstream history yet:** say what you'd do in your first month: subscribe to the subsystem's list, review patches, send a selftest. Then show the workflow fluently, as in this chapter. Being honest that you haven't upstreamed yet, while clearly knowing how it works, lands better than overstating.

## Self-test

1. Why does a large OS project route changes through a hierarchy of owners instead of one central reviewer?
   <details><summary>Answer</summary>Volume and expertise: Linux merges roughly 200 changes a day, which no one person can review or understand. Area owners review their own code; owners higher up trust their batches (Linux calls it the chain of trust), so each person reviews a manageable slice.</details>
2. What is a "pull request" in kernel development, and how does it differ from a GitHub one?
   <details><summary>Answer</summary>An email from a maintainer to the next maintainer up (ultimately Linus) asking them to <code>git pull</code> a branch from the maintainer's tree. Individual contributors don't send them; they email patches, which a maintainer applies.</details>
3. What is the merge window, and what happens after it closes?
   <details><summary>Answer</summary>About two weeks at the start of each cycle when new features are pulled into mainline. It closes with <code>-rc1</code>; after that only fixes go in, with one <code>-rc</code> a week until roughly <code>-rc6</code> to <code>-rc9</code> and the release, 9–10 weeks per cycle.</details>
4. You post a new feature in week 5 of a cycle and it gets reviewed and applied. When is it in a mainline release, and why?
   <details><summary>Answer</summary>The current merge window has already closed, so the maintainer queues it for the <i>next</i> one, and it ships in the release after that: roughly two cycles, 4–5 months.</details>
5. Why does Linux treat regressions as its top-priority bugs?
   <details><summary>Answer</summary>If upgrading the kernel might break working programs, users stop upgrading and stay on old kernels with old security bugs. "No regressions" keeps upgrades safe, so a change that breaks working user space is reverted.</details>
6. What does "upstream first" mean, and why does a device team care?
   <details><summary>Answer</summary>Land the change in mainline, then backport it to the product branch. Carried private patches must be rebased and re-tested at every kernel move (fork debt); upstream code is reviewed by experts, tested by everyone's CI and carried forward for free.</details>
7. What are GKI and the KMI, and what problem does the pair solve?
   <details><summary>Answer</summary>GKI is one signed core Android kernel per architecture per LTS, built from the Android Common Kernel. Chip and board code are vendor modules, which may only use the KMI: the kernel functions and types frozen for that GKI branch's life. Because the interface is frozen, the core kernel can be updated without the vendor rebuilding its modules.</details>
8. Name three requirements for a stable backport, the reason for each, and how you request one.
   <details><summary>Answer</summary>Already in mainline (so the next version doesn't lose the fix); obviously correct and tested (stable users chose stability); at most 100 lines with context (easy to review, low risk); fixes a real bug (every change carries risk). Add <code>Cc: stable@vger.kernel.org</code> to the patch you send for mainline.</details>
9. What does <code>Fixes:</code> contain, and who uses it?
   <details><summary>Answer</summary>The first 12+ hex characters of the commit that introduced the bug plus its subject in quotes, on one line. Reviewers use it to understand the bug; stable maintainers and tools use it to know which releases need the fix: every one that contains that commit.</details>
10. What does <code>Signed-off-by</code> certify, and can an AI assistant add it?
    <details><summary>Answer</summary>The Developer's Certificate of Origin: you wrote the code or have the right to submit it under the kernel's license. No: kernel rules say only a human can certify it, and that person must understand and defend the whole patch.</details>
11. Where do the v1→v2 changes go, and why there?
    <details><summary>Answer</summary>Below the <code>---</code> line. They help reviewers now but aren't permanent history, and <code>git am</code> drops everything between <code>---</code> and the diff.</details>
12. In the worked example, the device name is 200 characters. How many bytes does the buggy <code>foo_read()</code> copy, and how many of them leak?
    <details><summary>Answer</summary><code>snprintf()</code> returns 201 (200 characters plus the newline) although only 64 bytes fit in <code>kbuf</code>, so <code>copy_to_user()</code> copies 201 bytes and 137 of them are kernel stack beyond the buffer.</details>
13. Nobody has replied to your patch after four days. What do you do?
    <details><summary>Answer</summary>Wait: give it at least a week (longer in a merge window) before a polite ping or a <code>RESEND</code>. Meanwhile check you sent it to the people and lists <code>get_maintainer.pl</code> names.</details>
14. A guest stopped booting after a host kernel upgrade from 7.3 to 7.4-rc1. How do you find the cause, and about how many builds will it take?
    <details><summary>Answer</summary><code>git bisect start; bad v7.4-rc1; good v7.3; git bisect run</code> a script that builds, boots with <code>vng</code> and runs the guest boot, exiting 125 for untestable commits. A release is roughly 13,000 commits and log₂ 13,000 ≈ 14, so about 14 rounds. Confirm by reverting the culprit, then report to its author with the bisect log.</details>
15. Why must every commit in a series build and work on its own?
    <details><summary>Answer</summary>So bisection can test any commit (a broken midpoint wastes or misleads the search), so review can take one idea at a time, and so stable can backport just the fix.</details>
16. Why does a flaky test ruin a bisection?
    <details><summary>Answer</summary>One wrong good/bad answer makes git keep the half that doesn't contain the culprit, and every later step searches the wrong range. Repeat the test several times per commit, or fix the test first.</details>
17. Match the tool to the bug: an unchecked <code>__user</code> pointer dereference; a crash found only under random syscall sequences; one function's edge cases; two locks taken in opposite orders.
    <details><summary>Answer</summary>sparse (address-space annotations); syzkaller/syzbot (fuzzing with sanitizers); KUnit (in-kernel unit test); lockdep.</details>
18. How do you boot a kernel you just built, in seconds, without making a disk image?
    <details><summary>Answer</summary><code>vng -b</code> then <code>vng</code> (or <code>vng -- cmd</code>): virtme-ng boots it under QEMU/KVM with the host filesystem shared copy-on-write, so there's no image to build.</details>
19. Why are checkpatch-only clean-up patches often unwelcome?
    <details><summary>Answer</summary>They cost reviewer time, churn history (making <code>git blame</code> and backports harder) and fix nothing for users. Clean up code you're changing anyway, or in <code>drivers/staging/</code>.</details>
