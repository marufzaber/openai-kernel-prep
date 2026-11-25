# Chapter 20: Kernel development workflow: from a bug to a merged upstream patch

> **Why it matters:** The Kernel posting prefers upstream work, and upstream patches are your biggest gap on paper. Expect "walk me through how you'd get this fix upstream", "how do you find which commit broke this?" and "how do you test a kernel change?" in the kernel and behavioural rounds. This chapter is the workflow: how Linux is run, how to build and boot it in seconds, how to write, send and revise a patch, and how to test and bisect.

## At a glance

**The concepts (any large OS project)**

- **Ownership is a hierarchy of trust.** Each area has named owners who review and accept changes; owners above them accept the owners' batches, not individual changes. Your job is to find the right owner and make review cheap.
- **Time-based releases:** a short window for new features, then weeks of fixes only, then a release. Missing the window means waiting for the next cycle, not a late merge.
- **Long-lived branches take only backports** of fixes that already landed in the main line. "Upstream first" keeps a product from carrying an ever-growing private fork.
- **A reviewable change is one logical change** that builds and works on its own, with a message that says *why*. Atomic changes are what make bisection and backporting possible.
- **Sign-off is provenance:** a signature that you have the right to submit the code. It is a legal statement, so only a human can make it.
- **Testing is layered:** static analysis on every build, unit tests in seconds, integration tests against the real interface, fuzzing for the inputs nobody imagined, and CI on real hardware.
- **Regression hunting is binary search over history:** about log₂(N) build-and-test steps to find the one change that broke things among N.
- **Inner-loop speed decides productivity:** an incremental build plus a VM boot in seconds beats flashing a device every time.

**In Linux**

- Patches go by **email** to the maintainers and lists that `scripts/get_maintainer.pl` names; they flow subsystem tree → linux-next → Linus's mainline → stable/LTS → Android Common Kernel → device.
- Cycle: **~2-week merge window**, then `-rc1` … usually `-rc6` to `-rc9`, one per week; a release every **9–10 weeks**. LTS kernels start with a **2-year** projected end of life.
- Commit message: `subsystem: imperative summary`, a body that explains why, then `Fixes: <12-char sha> ("subject")`, `Cc: stable@vger.kernel.org` if it should be backported, and your `Signed-off-by:`. Run `checkpatch.pl` first.
- Send with `git format-patch` + `git send-email`, or with **b4**. Revisions are `[PATCH v2]`, with a changelog below the `---` line. Wait at least a week before pinging.
- Build and boot in seconds with **virtme-ng** (`vng -b`, then `vng`). Test with KUnit, kselftest, sparse/smatch/coccinelle; syzbot, the 0-day bot and KernelCI test upstream for you. Bisect with `git bisect run`.

```mermaid
flowchart LR
    P["Your patch<br/>(email)"] --> L["Subsystem list<br/>+ maintainer review"]
    L -->|"applied"| S["Subsystem tree<br/>(e.g. kvmarm)"]
    S --> N["linux-next<br/>(daily merge of all trees)"]
    S -->|"pull request in<br/>the merge window"| M["Mainline<br/>(Linus)"]
    M --> ST["Stable / LTS<br/>(backports)"]
    ST --> A["Android Common Kernel<br/>→ GKI"]
    ST --> D["Distro and<br/>device kernels"]
    N -.->|"0-day, syzbot, KernelCI<br/>test and report back"| L
```

*Figure 20.1: the path of a patch. You only touch the first box; everything after "applied" is other people's trust in your maintainer.*

## 20.1 Who decides: maintainers, lists and trees

### The concept

A project with thousands of contributors can't have one person read every change. It splits the code into areas, each with **owners** who review and accept changes for it. Owners collect accepted changes in their own branch and send the batch to the next owner up. Chromium and Android do this with OWNERS files and a code-review server; FreeBSD with committers; Windows internally with component teams. The contributor's two jobs: find the right owner, and make the change cheap to review.

### In Linux

- **The `MAINTAINERS` file** (a top-level text file mapping file paths to people and lists) is the routing table. Each entry has `M:` maintainers, `R:` reviewers, `L:` mailing lists, `S:` status, `T:` the git tree, `F:` file patterns, and sometimes `P:` a subsystem-specific rules document (KVM/arm64 has one).
- **`scripts/get_maintainer.pl`** (reads `MAINTAINERS` and git history to print who should get your patch) is how you address it. Run it on the patch file, not on your guess.
- **Review happens in public, by email**, on the subsystem list. Every message is archived on **lore.kernel.org** (the searchable archive of all kernel lists); some subsystems also track patches in Patchwork.
- **Trees:** each maintainer keeps a git tree. In the merge window, top-level maintainers send Linus pull requests, and he trusts them rather than re-reviewing each patch (the docs call this the "chain of trust", usually two or three links deep). **linux-next** (a daily merge of every subsystem's queued work) is where conflicts and breakage across subsystems show up before the merge window.
- Sending to Linus directly is almost never right ([development process](https://docs.kernel.org/process/2.Process.html)).

**Interview angle:** "How would you get a fix into the kernel?" Start with "find the owner": `get_maintainer.pl`, the subsystem list, the subsystem's own rules (`P:` entry). That shows you know Linux is many projects with one release.

## 20.2 The release cycle

### The concept

Most large OS projects release on a **schedule**, not when features are done. A short integration window admits new features, then a **feature freeze** turns the work into stabilisation: only fixes, with release candidates for testers. A feature that misses the window waits for the next one. The schedule makes releases predictable; the freeze protects them from risky late changes.

### In Linux

![Figure 20.2: one development cycle](../figures/fig-20-2-release-cycle.svg)

*Figure 20.2: features only land in the ~2-week merge window; while mainline stabilises, linux-next is already testing the next cycle's features. Stable releases begin once X.Y is out.*

1. **Merge window, about two weeks.** The bulk of the cycle's changes, already reviewed and tested in subsystem trees and linux-next, are pulled into mainline. It closes with **`-rc1`**.
2. **Release candidates, one a week.** Only fixes are accepted; regressions get top priority. A normal cycle reaches somewhere between **`-rc6` and `-rc9`** before the release ([2.Process](https://docs.kernel.org/process/2.Process.html)).
3. **Release**, every **9–10 weeks** ([kernel.org releases](https://www.kernel.org/category/releases.html)). The next merge window opens at once.
4. A new major number means nothing special: 5.0 simply followed 4.20.

What this means for you as a contributor:

- **A feature you post in week 5 lands in the *next* merge window**, so ~2 releases (~4–5 months) before it ships in a mainline release. Plan for it.
- **Fixes go in any time**, through the subsystem's "fixes" branch.
- **Many maintainers stop applying new work during the merge window** (netdev closes `net-next` entirely), and review slows. Don't post a big series or ping reviewers then.
- **"We don't cause regressions"** is the kernel's first rule: a change that breaks a working user-space program is reverted, even if the program relied on odd behaviour ([handling regressions](https://docs.kernel.org/process/handling-regressions.html)). Regressions are tracked by a bot, **regzbot**.

## 20.3 Stable, LTS and the Android kernel

### The concept

Products can't follow a release every 10 weeks. They ship a **long-lived branch** that only takes **backports**: fixes copied from the main line after they landed there. The rule "fix it in the main line first, then backport" (**upstream first**) keeps the branch from drifting. Every private change a product carries is **fork debt**: it must be rebased onto each new base and re-tested forever. Android's answer to vendor fork debt is a common kernel plus a stable interface for vendor modules; Windows and macOS solve it by owning the driver ABI.

### In Linux

- **Stable** (`X.Y.z`) releases carry fixes for the latest release, typically for a little more than one cycle. **Longterm (LTS)** releases get fixes much longer; each new LTS starts with a **2-year projected end of life**, extended when there is industry demand. In practice one LTS is picked per year. Current ones include 6.12 and 6.18 (both projected to December 2028) and 6.6 and 6.1 (December 2027) ([kernel.org releases](https://www.kernel.org/category/releases.html)).
- **Stable rules** ([stable-kernel-rules](https://docs.kernel.org/process/stable-kernel-rules.html)): the fix must already be in mainline, be obviously correct and tested, be **no more than 100 lines** with context, and fix a real bug (an oops, hang, data corruption, a real security issue, or a new device ID). No "theoretical race" fixes and no spelling fixes. The usual route is to add **`Cc: stable@vger.kernel.org`** to the patch you send for mainline; it is then picked up automatically after it lands.
- **Android Common Kernels (ACK)** sit downstream of kernel.org. `android-mainline` follows Linus's tree; product branches are named `android<release>-<kernel>`, e.g. `android14-6.1`, and merge each LTS release soon after it's posted ([ACK](https://source.android.com/docs/core/architecture/kernel/android-common)).
- **GKI** (Generic Kernel Image: one signed core kernel binary per architecture per LTS, built from ACK) moves SoC and board support into **vendor modules** that load through a stable **KMI** (Kernel Module Interface: the set of kernel symbols and types vendor modules may use, kept stable for the life of that GKI branch) ([GKI](https://source.android.com/docs/core/architecture/kernel/generic-kernel-image)).
- ACK's own rules say "make all of your changes to upstream Linux" first. Patches in ACK carry a subject prefix that says where they came from: **`UPSTREAM:`** (cherry-picked from mainline), **`BACKPORT:`** (same, but changed to apply), **`FROMGIT:`** (in a maintainer tree, not yet mainline), **`FROMLIST:`** (posted to a list, not yet accepted), **`ANDROID:`** (Android-only) ([ACK README](https://android.googlesource.com/kernel/common/+/refs/heads/android-mainline/README.md)).

```mermaid
flowchart TD
    M["Mainline (Linus)"] -->|"fix lands first"| LTS["LTS 6.12.y<br/>(backports only)"]
    M -->|"merged at every -rc"| AM["android-mainline"]
    LTS -->|"merged after each LTS release"| ACK["ACK branch<br/>android16-6.12"]
    AM -.->|"branched at LTS time"| ACK
    ACK --> GKI["GKI: one signed core kernel"]
    V["Vendor modules<br/>(SoC, board drivers)"] -->|"use only the stable KMI"| GKI
    GKI --> DEV["Device"]
    V --> DEV
```

*Figure 20.3: every downstream kernel is a backport consumer. A fix that isn't in mainline has no path to the device except a private patch.*

**Interview angle:** "Why upstream rather than carry it?" Upstream code is reviewed by the people who know the subsystem, is tested by everyone's CI, and is rebased for free. A carried patch costs a rebase and re-test at every LTS move. For a consumer device that ships on one LTS for years, upstreaming early is what makes moving to the next LTS cheap.

## 20.4 Building and booting a kernel fast

### The concept

Kernel work lives or dies on the **inner loop**: edit, rebuild, boot, test. Flashing a device takes minutes; booting the kernel you just built in a VM takes seconds. Three things make the loop fast: a **small configuration** (only what the test needs), **incremental builds**, and a VM that **shares the host's filesystem** so you don't build a disk image. You already know this world from the VMM side: here you're the guest kernel's author, and QEMU/KVM is just the test bench.

### In Linux

**Configuration.** **Kconfig** (the language of the `Kconfig` files that declare every build option, with `depends on` and `select` between them) produces a **`.config`** (the list of chosen `CONFIG_*` options).

| Command | What it gives you |
| --- | --- |
| `make defconfig` | The architecture's default config: a sane starting point. |
| `make olddefconfig` | Keeps your `.config`, answers new options with defaults. Run it after switching branches. |
| `make localmodconfig` | Your current `.config` minus modules not loaded right now: a fast build for this machine. |
| `make menuconfig` | Interactive editor; `/` searches for an option and shows its dependencies. |
| `scripts/config -e KASAN -d DEBUG_INFO_NONE` | Flip options from a script, then `make olddefconfig`. |

**Build.** `make -j$(nproc)`; add `LLVM=1` to build with Clang. Cross-building for arm64 with Clang is just `make ARCH=arm64 LLVM=1` ([LLVM build docs](https://docs.kernel.org/kbuild/llvm.html)). A full defconfig build takes minutes on a many-core machine; rebuilding after a one-file change takes seconds.

**Boot with virtme-ng.** **virtme-ng** (`vng`, a wrapper that boots a kernel under QEMU/KVM with your host's root filesystem shared as a copy-on-write snapshot) removes the disk image entirely ([virtme-ng](https://github.com/arighi/virtme-ng)):

```sh
vng --kconfig                 # write a minimal .config that boots under QEMU
vng -b                        # build the kernel in the current tree
vng                           # boot it; you get a shell on your own filesystem
vng -- ./my_test.sh           # boot, run one command, exit with its status
vng -r                        # boot the host's installed kernel instead
vng -b --arch arm64 --root /opt/chroot/arm64   # cross-build and boot arm64
vng --debug   # then, in another terminal: vng --gdb   (attach gdb)
```

Writes inside the guest don't touch the host, so `vng -- cmd` is a safe test harness and slots straight into `git bisect run` (section 20.8).

**Plain QEMU** when you need control over the machine (an arm64 `virt` board, a custom initramfs):

```sh
qemu-system-aarch64 -M virt -cpu max -smp 4 -m 2G -nographic \
    -kernel arch/arm64/boot/Image -initrd initramfs.cpio.gz \
    -append "console=ttyAMA0 nokaslr" -s
# -s opens a gdb stub on :1234; with CONFIG_GDB_SCRIPTS, `lx-symbols` loads module symbols
```

`nokaslr` keeps symbol addresses stable for gdb ([gdb kernel debugging](https://docs.kernel.org/process/debugging/gdb-kernel-debugging.html)).

**How to say it as a VMM engineer:** "My inner loop is `vng -b` then `vng -- test`; I can boot a fresh kernel in seconds because I've spent years on the other side of KVM_RUN. For arm64 I boot the QEMU `virt` machine, and only go to real hardware for drivers and power."

## 20.5 Writing a patch

### The concept

A reviewer has minutes, not hours. A good change is **one logical change** that **builds and works on its own** (so bisection and backports can take it alone), with a message that explains the problem, why it matters, and why this fix, in words a stranger can follow years later. Refactoring goes in a separate change from behaviour changes. Each change carries a **sign-off**: a statement that you have the right to contribute it under the project's license.

### In Linux

Rules from [submitting-patches](https://docs.kernel.org/process/submitting-patches.html):

- **Subject:** `subsystem: summary`, ≤ 70–75 characters, saying what *and* why. Look at `git log --oneline <file>` to copy the subsystem's prefix.
- **Body:** the problem first (symptoms, the oops or log line people will search for), then the fix in plain English. **Imperative mood:** "Use scnprintf()", not "This patch uses". Quantify any performance claim.
- **Refer to commits as** `<12+ hex chars> ("subject")`, never a bare short hash.
- **Trailers** at the end:
  - **`Fixes: <sha> ("subject")`**: the commit that introduced the bug (one line, never wrapped). Stable maintainers and tools use it to know which releases need your fix.
  - **`Reported-by:`** + **`Closes: <URL of the report>`** when someone (or a bot) reported it. **`Link:`** for background discussion, preferably a lore.kernel.org URL.
  - **`Cc: stable@vger.kernel.org`** if it should be backported.
  - **`Signed-off-by: Real Name <email>`**: your certification under the **Developer's Certificate of Origin** (DCO: you wrote it, or have the right to pass it on under the kernel's license). Every person who handles the patch adds one.
  - Tags others give you (**`Reviewed-by:`**, **`Tested-by:`**, **`Acked-by:`**) are added to the next version; drop them if the patch changed substantially, and say so.
- **Below the `---` line**: anything not for the permanent history, such as the v1→v2 changelog. `git am` discards it.
- **Tools and AI:** the kernel's own rules say AI agents must not add `Signed-off-by:`; only a human can certify the DCO and must understand and defend every line. Say which tools helped, including tools that found the bug ([coding assistants](https://docs.kernel.org/process/coding-assistants.html), [tool-generated content](https://docs.kernel.org/process/generated-content.html)).
- **Not welcome:** drive-by `checkpatch.pl` style clean-ups of code you aren't otherwise changing. Netdev says so explicitly; most subsystems agree. `drivers/staging/` is the exception.

### Worked example

Chapter 14, D8 has a `read()` handler that ignores the caller's length and offset and trusts `snprintf()`'s return value (the fixed version is in `code/kernel/review_fixes.c`). Here it is as an upstream patch against a made-up driver `drivers/misc/foo.c`; the `Fixes:` hash is a placeholder.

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

What to notice: the subject names the subsystem and the bug class; the body leads with the user-visible harm (an info leak); every claim about an API is checkable; `Fixes:` + `Cc: stable` route it to every LTS that has the bug. `scnprintf()` (returns bytes actually written, unlike `snprintf()`) and `simple_read_from_buffer()` (copies from a kernel buffer honouring `len` and `*off`) are the two names to remember.

**Commands, in order:**

```sh
git commit -s                                  # -s adds your Signed-off-by
./scripts/checkpatch.pl --strict -g HEAD       # style and common-mistake checks
git format-patch -1 --base=auto -o out/        # base-commit: trailer tells bots what to apply on
./scripts/get_maintainer.pl out/0001-*.patch   # who gets it
git send-email --to=<maintainers> --cc=<lists> out/0001-*.patch
```

For a series, add `--cover-letter` (patch `0/N` explains the whole) and number patches so each one builds.

**b4** (the kernel's own patch tool; [docs](https://b4.docs.kernel.org/)) wraps all of this and is the easier path for a first-timer: `b4 prep -n foo-read-fix` starts a series branch, `b4 prep --edit-cover` writes the cover letter, `b4 prep --auto-to-cc` fills recipients, `b4 prep --check` runs checkpatch, `b4 send --reflect` mails a copy only to you to check it, `b4 send` sends (kernel.org's web endpoint works if your mail provider has no SMTP), and `b4 trailers -u` collects `Reviewed-by:` tags from the list into your commits. Maintainers use `b4 am` / `b4 shazam` to apply a series from lore.

## 20.6 Review, revisions and patience

### The concept

Review is a conversation, and the patch author owns it. Every comment gets a reply: a change in the next version, or a reason why not. Each new version is complete on its own and says what changed since the last. Reviewers are volunteers, or are paid by someone else, so silence usually means "busy", not "no".

### In Linux

```mermaid
sequenceDiagram
    participant Y as You
    participant L as List + maintainer
    participant B as Bots (0-day, CI)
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

*Figure 20.4: a normal patch life. Two or three versions are normal; silence for a week is normal too.*

- **Expect comments within 2–3 weeks; wait at least one week before pinging or resending**, longer during a merge window. A resend with no changes is `[PATCH v2 RESEND]`; a changed patch gets a new version number ([submitting-patches](https://docs.kernel.org/process/submitting-patches.html)).
- **v2 changelog** below the `---`, newest first, crediting the reviewer:

```text
---
v2:
 - Use simple_read_from_buffer() instead of open-coding the *off checks (Jane)
 - Add Cc: stable
v1: https://lore.kernel.org/r/<message-id>
```

- **Reply inline, plain text, no top-posting.** Answer every point; if you disagree, say why with evidence, and accept the maintainer's call.
- **A bot report on your posted patch** (the Intel **0-day bot**, "kernel test robot", builds posted patches on many configs) is fixed in the next version of *that* patch; its `Reported-by`/`Closes` tags are for separate fix patches only.
- **Reviewing others' patches** is the fastest way to learn a subsystem and earns goodwill. A `Reviewed-by:` means you did a real technical review; a `Tested-by:` means you ran it.

**Interview angle:** "Tell me about a hard code review." Use the same shape: what the reviewer objected to, what evidence you brought, what changed in v2, what you'd do differently.

## 20.7 Testing a kernel change

### The concept

Kernel bugs are expensive (a crash takes the whole machine) and hard to reproduce (races, rare hardware states). So testing is layered, cheapest first: **static analysis** on every build, **unit tests** that run in seconds, **integration tests** through the real user-space interface, **sanitizers** that turn silent memory and locking bugs into loud reports (Chapter 5), **fuzzing** that generates inputs nobody thought of, and **CI on real hardware**, because emulators don't have your SoC's bugs.

### In Linux

| Tool | What it is | How you run it |
| --- | --- | --- |
| **KUnit** | In-kernel unit tests for one function or module | `./tools/testing/kunit/kunit.py run` (runs in User-Mode Linux by default; `--arch` uses QEMU) |
| **kselftest** | User-space tests of kernel interfaces under `tools/testing/selftests/` (KVM has a large suite) | `make -C tools/testing/selftests TARGETS=kvm run_tests`, inside `vng` |
| **sparse** | Static checker for kernel annotations: `__user` pointers, endianness, lock context | `make C=1` (changed files) or `C=2` (all) |
| **smatch** | Static checker for logic bugs: unchecked errors, off-by-ones, user-controlled indexes | `smatch_scripts/kchecker drivers/foo/` |
| **Coccinelle** | Semantic patches: find or rewrite a code pattern across the tree | `make coccicheck MODE=report` |
| **syzkaller / syzbot** | Coverage-guided syscall fuzzer; syzbot runs it on upstream continuously and emails reproducers | Reply `#syz test: <git tree> <branch>` to have syzbot test your fix |
| **0-day bot, KernelCI** | Build and boot testing of posted patches and trees; KernelCI runs on real boards | Automatic; read their reports |

Also build with `W=1` (extra warnings) and with the debug configs from Chapter 5 (KASAN for memory errors, lockdep for lock order, KCSAN for data races) before posting. For a new interface, ship a selftest and a syzkaller description with it.

**Interview angle:** "How do you validate a kernel change?" Static checks and `W=1` clean; a KUnit or kselftest that fails before and passes after; run under KASAN + lockdep; fuzz new interfaces; a before/after benchmark if it touches a hot path; then real hardware. Name what each layer catches.

## 20.8 Finding a regression with bisection

### The concept

Something worked in release A and fails in release B, with thousands of changes in between. If each change either has the bug or doesn't, and "broken" stays broken once introduced, you can **binary-search the history**: test the middle, keep the half that contains the flip. N suspects take about log₂(N) build-and-test rounds. Two things make it work in practice: an **automated, reliable test** (a flaky test sends the search down the wrong half) and **atomic commits** (every commit builds, so every midpoint is testable).

### In Linux

![Figure 20.5: bisecting 16 suspects](../figures/fig-20-5-bisect.svg)

*Figure 20.5: each answer throws away half the range. A whole release (roughly 12,000–15,000 commits) takes about 14 rounds.*

```sh
git bisect start
git bisect bad  v7.4-rc1         # first known-bad
git bisect good v7.3             # last known-good
git bisect run ./bisect-test.sh  # git checks out each midpoint and runs the script
git bisect log > bisect.log      # keep it; attach it to the report
git bisect reset
```

```sh
#!/bin/sh
# bisect-test.sh: exit 0 = good, 1 = bad, 125 = skip (this commit can't be tested)
make olddefconfig >/dev/null && make -j"$(nproc)" >/dev/null || exit 125
vng -- ./repro.sh                 # boot this kernel, run the reproducer, return its status
```

- **Exit 125 means "skip"**: use it when a midpoint doesn't build or can't boot for an unrelated reason (`git bisect skip` by hand).
- **Check the result:** revert the culprit on top of the bad kernel and confirm the bug goes away. That's your `Fixes:` tag.
- **Report it** to the culprit's author and list (reply to the original patch on lore if you can), with the bisect log. Regressions get priority because of the no-regressions rule ([bug-bisect](https://docs.kernel.org/admin-guide/bug-bisect.html)).
- Cut the range first: test the released versions before bisecting commits, and narrow to the paths that matter (`git bisect start -- mm/ fs/`) if you're confident.

**How to say it as a VMM engineer:** "My host kernel upgrade broke a guest. I bisect with `vng` booting each candidate and running the guest boot as the test; 14 rounds for a release, all automated."

## 20.9 Reading kernel code fast

### The concept

No one reads a tree of tens of millions of lines top to bottom. You navigate: jump to definitions and callers, read the history of the lines you care about, and read the design discussion behind them. Documentation tells you intent; history tells you why it is the way it is.

### In Linux

- **elixir.bootlin.com:** a cross-referenced kernel tree for every version in your browser. Click any identifier to see where it's defined and used. The fastest way to answer "who calls this?" in an interview take-home.
- **Locally:** `make cscope` or `make gtags` build an index; `make compile_commands.json` lets clangd do real jump-to-definition in your editor. `git grep` is fast enough for most searches.
- **History:** `git log -p --follow <file>`, `git blame -w <file>`, then read the commit message that introduced the line. `git log -S'symbol'` finds when a symbol appeared or vanished.
- **Discussion:** search lore.kernel.org for the patch subject to read the review thread (`b4 mbox <message-id>` downloads it).
- **Design:** `Documentation/` (rendered at docs.kernel.org), and **LWN.net**, whose kernel articles explain new subsystems better than anything else. Search LWN for any feature name before an interview.
- **Reading order for a subsystem:** its `Documentation/` page, its `MAINTAINERS` entry, the header that defines its main structs, the entry points (`file_operations`, `probe()`, the ioctl handler), then recent `git log` for what's actively changing.

## 20.10 Your first three patches

Pick work in an area you already know, where the maintainer will see you understand the domain. For you, that is KVM and virtio.

1. **Review and test someone else's KVM series.** Apply it with `b4 shazam`, run the KVM selftests in `vng`, and reply with what you tested and a `Tested-by:` (or a bug). It costs a maintainer nothing and teaches you the list's norms.
2. **Fix the documentation for an ioctl you've used.** `Documentation/virt/kvm/api.rst` is the KVM user-space contract; if something you hit as a VMM author is missing or wrong, a doc patch is small, reviewable and valued. Check the current text and git history first, so you're sure it's actually wrong.
3. **Add a KVM selftest for a behaviour your VMM depends on** (an ioctl's error case, an exit reason, a capability check) under `tools/testing/selftests/kvm/`. It's real code, it runs in `vng`, and you can explain it in an interview from both sides of the ioctl.

After that, fix a bug that one of the tools reports (smatch, sparse, `W=1`, syzbot) in code you understand, with a `Fixes:` tag. Avoid pure style clean-ups.

**Interview angle, with no upstream history yet:** say what you'd do in your first month: subscribe to the subsystem list, review patches, send a selftest. Then show the workflow fluently (this chapter). Being honest that you haven't upstreamed yet and fluent in how it works lands better than overstating.

## Self-test

1. Why does a large OS project route changes through a hierarchy of owners instead of one central reviewer?
   <details><summary>Answer</summary>One reviewer can't scale to thousands of changes. Area owners know their code and review it; owners higher up trust their batches (Linux calls it the chain of trust), so each person reviews a manageable slice.</details>
2. What is the merge window, and what happens after it closes?
   <details><summary>Answer</summary>About two weeks at the start of each cycle when new features are pulled into mainline. It closes with <code>-rc1</code>; after that only fixes go in, with one <code>-rc</code> a week until roughly <code>-rc6</code> to <code>-rc9</code> and the release, 9–10 weeks per cycle.</details>
3. You post a new feature in week 5 of a cycle and it gets reviewed and applied. When is it in a mainline release?
   <details><summary>Answer</summary>The maintainer queues it for the <i>next</i> merge window, so it's in the release after the current one: roughly two cycles, 4–5 months.</details>
4. What does "upstream first" mean, and why does a device team care?
   <details><summary>Answer</summary>Land the change in mainline, then backport it to the product branch. Carried private patches must be rebased and re-tested at every kernel move; upstream code is reviewed by experts, tested by everyone's CI and carried forward for free.</details>
5. What are GKI and the KMI?
   <details><summary>Answer</summary>GKI is one signed core Android kernel per architecture per LTS, built from the Android Common Kernel. SoC and board code are vendor modules, which may only use the KMI: the kernel symbols and types frozen for that GKI branch's life.</details>
6. Name three requirements for a stable backport and how you request one.
   <details><summary>Answer</summary>Already in mainline; obviously correct and tested; at most 100 lines with context; fixes a real bug (not a theoretical race or a typo). Add <code>Cc: stable@vger.kernel.org</code> to the patch you send for mainline.</details>
7. What does <code>Fixes:</code> contain, and who uses it?
   <details><summary>Answer</summary>The first 12+ hex characters of the commit that introduced the bug plus its subject in quotes, on one line. Reviewers use it to understand the bug; stable maintainers and tools use it to know which releases need the fix.</details>
8. What does <code>Signed-off-by</code> certify, and can an AI assistant add it?
   <details><summary>Answer</summary>The Developer's Certificate of Origin: you wrote the code or have the right to submit it under the kernel's license. No: kernel rules say only a human can certify it, and that person must understand and defend the whole patch.</details>
9. Where do the v1→v2 changes go, and why there?
   <details><summary>Answer</summary>Below the <code>---</code> line. They help reviewers now but aren't permanent history, and <code>git am</code> drops everything after <code>---</code>.</details>
10. Nobody has replied to your patch after four days. What do you do?
    <details><summary>Answer</summary>Wait: give it at least a week (longer in a merge window) before a polite ping or a <code>RESEND</code>. Meanwhile check you sent it to the people and lists <code>get_maintainer.pl</code> names.</details>
11. A guest stopped booting after a host kernel upgrade from 7.3 to 7.4-rc1. How do you find the cause?
    <details><summary>Answer</summary><code>git bisect start; bad v7.4-rc1; good v7.3; git bisect run</code> a script that builds, boots with <code>vng</code> and runs the guest boot, exiting 125 for untestable commits. About 14 rounds. Confirm by reverting the culprit, then report to its author with the bisect log.</details>
12. Why must every commit in a series build and work on its own?
    <details><summary>Answer</summary>So bisection can test any commit (a broken midpoint wastes or misleads the search) and so stable can backport just the fix.</details>
13. Match the tool to the bug: unchecked <code>__user</code> pointer dereference; a race found only under random syscall sequences; one function's edge cases.
    <details><summary>Answer</summary>sparse (address-space annotations); syzkaller/syzbot (fuzzing with sanitizers); KUnit (in-kernel unit test).</details>
14. How do you boot a kernel you just built, in seconds, without making a disk image?
    <details><summary>Answer</summary><code>vng -b</code> then <code>vng</code> (or <code>vng -- cmd</code>): virtme-ng boots it under QEMU/KVM with the host filesystem shared copy-on-write.</details>
15. Why are checkpatch-only clean-up patches often unwelcome?
    <details><summary>Answer</summary>They cost reviewer time, churn history (making <code>git blame</code> and backports harder) and fix nothing for users. Clean up code you're changing anyway, or in <code>drivers/staging/</code>.</details>
