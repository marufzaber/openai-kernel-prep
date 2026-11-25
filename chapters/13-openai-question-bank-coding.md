# Chapter 13: OpenAI question bank: coding

> **Why it matters:** OpenAI's coding rounds aren't LeetCode puzzles: you build one small stateful component and extend it through several gates in an hour. These eleven problems are the ones candidates keep reporting through 2026 ([Hello Interview](https://www.hellointerview.com/blog/openai-coding-questions), [InterviewLegend](https://interviewlegend.com/guides/openai), [PracHub](https://prachub.com/companies/openai), [Linkjob](https://www.linkjob.ai/interview-questions/openai-coding-interview/)). The reports come from general software loops (none from the Consumer Devices OS loop is public), so learn the shapes, not the answers.

## At a glance

**How the round works.** You get one small problem and about an hour. Once your first version works, the interviewer adds a requirement: thread safety, a time limit, bad input, scale. Each stage is called a **gate**. A problem usually has about four gates, and clearing roughly **two** with clean, tested code is the reported bar ([Exponent](https://medium.com/exponent/what-its-actually-like-to-interview-at-openai-in-2026-03a646c9436c)). The round is mostly typing, so a working gate 1 early beats an elegant design late.

**How to play it.**

- **Ask before coding:** how big can inputs get, do calls arrive in time order, will several threads call it, what counts as invalid input. Each answer is a gate you've now seen coming. Shape the function signatures so they can grow (default arguments, or one "options" struct) without breaking earlier calls.
- **Test as you go:** the empty case, one element, and the edge the prompt hints at. Interviewers grade test coverage. If the problem involves time, **inject the clock**: pass "now" in as a parameter instead of reading the system clock, so a test can jump forward an hour without sleeping.
- **After each gate, say two things unprompted:** the cost in big-O terms, and what happens on failure (bad input, a crash, a lost message).
- **2026 loops often add a debugging round:** you inherit code with a planted bug (a job scheduler stuck in "PENDING", a race between threads). Reproduce it first, read the states the code moves through, then fix it with a test that failed before.

**The eleven problems, each with the OS idea it secretly tests.** Every section first explains that OS idea in plain words, then the trick, then the code.

- **13.1 Time-based key-value store.** Keep every old value with its timestamp instead of overwriting, and answer "what was the value at time t?". OS idea: **versioning**, like filesystem snapshots. Trick: a sorted map per key; find the first entry after t and step back one.
- **13.2 Serialize a key-value store.** Turn a map into bytes and back, where keys may contain any byte. OS idea: every OS boundary **parses bytes it can't trust**. Trick: write each string's length before it (`3:abc`), so nothing needs escaping, and check every length against the bytes that remain.
- **13.3 Resumable iterator.** A cursor a caller can save and restore. OS idea: reading a huge directory a chunk at a time. Trick: the saved state is just what finds the next element, and empty rows are skipped inside `next()`.
- **13.4 Spreadsheet.** Cells depend on other cells. OS idea: **dependency ordering**, like a boot sequence starting services after what they need. Trick: recompute the changed cell's dependents in an order where each comes after its inputs, and reject a change that would make a loop.
- **13.5 Expiring GPU credits.** Grants of credit that expire. OS idea: **resource quotas** plus **timers** sorted by deadline. Trick: keep grants in a heap ordered by expiry; spend the soonest-expiring first.
- **13.6 `cd` with symlinks.** Compute the directory you end up in. OS idea: **path name resolution**, including links that point elsewhere. Trick: normalise with a stack, replace the longest linked prefix, repeat, and stop on a loop.
- **13.7 In-memory database.** A table you can filter and sort, gaining features each gate. OS idea: **interfaces that grow without breaking callers**. Trick: filter, then one stable sort with a comparator that walks the sort keys.
- **13.8 Multithreaded crawler.** Many threads fetch pages from a shared queue. OS idea: a **worker pool** and knowing when it's truly finished. Trick: finished means the queue is empty *and* no worker is mid-fetch.
- **13.9 Count nodes in a tree of machines.** Machines can only message neighbours. OS idea: **combining answers up a tree**. Trick: the request goes down, sums come up, and each node counts the replies it still awaits.
- **13.10 Bits, addresses and inputs (C).** Reverse bits, match network addresses, filter a bouncing button. OS idea: hardware registers, network rules and noisy devices.
- **13.11 Fault-tolerant work queue.** Workers can crash silently. OS idea: a **lease**, a loan with a deadline, like a driver's command timeout. Trick: every hand-out gets a deadline and a fresh token; expired leases are retried; reports with an old token are ignored.
- **Dependency version check** is also on the recurring list; it's in section 16.5.

Solutions 13.1–13.9 and 13.11 are C++17, because these problems are string- and map-heavy. Ask the recruiter which languages the team accepts. The LRU cache, bounded blocking queue and malloc questions are in Chapter 11.

### Key terms

- **Gate** — one stage of a gated coding round: a requirement added once the previous one works.
- **Big-O / amortized** — how cost grows with input size. "Amortized O(1)" means an occasional step is expensive but the average over many calls is constant.
- **Inject the clock** — pass the current time in as an argument so tests control time.
- **Lock (mutex)** — a guard only one thread can hold at a time; others wait. A **reader-writer lock** lets many readers in together, or one writer alone.
- **Sorted map** — a container (C++ `std::map`) that keeps keys in order, so "the first key after t" is a fast search.
- **Heap (priority queue)** — a container that always hands you its smallest item next in O(log n).
- **Stable sort** — a sort that keeps items which compare equal in their original order.
- **Untrusted input** — bytes written by someone who might be buggy or hostile. The reader must check everything.
- **Dependency graph / topological order** — "A must happen before B" arrows; an order that respects every arrow.
- **Symbolic link (symlink)** — a file whose content is another path; opening it opens that path instead.
- **Worker pool** — a fixed set of threads that take jobs from a shared queue.
- **Lease** — permission to hold a task for a limited time; if not renewed or finished by the deadline, the task is taken back.
- **Idempotent** — safe to do twice: running it again changes nothing further.

## 13.1 Time-based key-value store

### The concept

**Prompt and gates.** (1) `set(key, value, timestamp)` and `get(key, timestamp)`, which returns the value current at that time; (2) thread safety and locking strategies; (3) real clock time; (4) a `get` for a future timestamp.

**The OS idea: versioning.** **Versioning** means keeping old values instead of overwriting them, so you can ask "what was it at time t?". It exists because overwriting loses history: a backup taken at 3 pm, or a reader who started before an update, needs the old value. Filesystems with **snapshots** (a frozen read-only view of the whole filesystem at one moment) and databases with **MVCC** (multi-version concurrency control: each transaction reads the versions that existed when it started) both work this way.

The locking gate is the classic OS ladder for shared tables, cheapest first:

1. **One lock** around the whole store. Simple; every caller waits for every other.
2. **A reader-writer lock.** Any number of `get`s run together; a `set` waits for them and runs alone.
3. **A lock per bucket (or shard).** Split the keys into, say, 64 groups by hash, each with its own lock. Two callers now wait for each other only if their keys hash to the same group, roughly 1 time in 64 for random keys.

**Key idea.** Per key, keep a map from timestamp to value, sorted by timestamp. The value current at `t` is the last entry at or before `t`. `upper_bound(t)` (the C++ search for the first entry strictly *after* `t`) finds where to stop; step back one.

**Following one example.** Key `"k"` was set to `v10` at time 10, `v15` at 15, `v20` at 20.

```text
"k" -> std::map { 10: "v10", 15: "v15", 20: "v20" }

get("k", 17): upper_bound(17) -> 20, step back -> 15  => "v15"
get("k", 5):  upper_bound(5)  -> 10 == begin()        => nothing at or before 5
```

*The step back from `begin()` is the edge case: there's no earlier entry, so return nothing.*

**Complexity.** O(log n) per call in the versions of that key, because `std::map` is a balanced tree whose height is about log₂(n). If timestamps only increase, a vector works better: each new entry goes at the end, O(1), and binary search still finds `t`. It's also friendlier to the CPU cache, because the entries sit next to each other in memory, while a tree's nodes are scattered and each step down may miss the cache.

### In Linux

Big kernel hash tables (the one that finds a cached file name, for example) scale the same way: a lock per bucket, or **RCU** (read-copy-update: readers take no lock at all, and a writer publishes a new version and frees the old one only after every reader that might still see it has finished; section 2.8) instead of one global lock.

### Code and follow-ups

File: [`code/cpp/time_map.cpp`](../code/cpp/time_map.cpp)

```cpp
// Time-based key-value store: get(key, ts) returns the latest value set at or before ts.
#include <cassert>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class TimeMap {
public:
    void set(const std::string& key, const std::string& value, long ts) {
        std::unique_lock lock(mu_);
        data_[key][ts] = value;                 // std::map keeps timestamps sorted
    }

    std::optional<std::string> get(const std::string& key, long ts) const {
        std::shared_lock lock(mu_);             // many readers at once
        auto k = data_.find(key);
        if (k == data_.end()) return std::nullopt;
        auto it = k->second.upper_bound(ts);    // first entry strictly after ts
        if (it == k->second.begin()) return std::nullopt;   // nothing at or before ts
        return std::prev(it)->second;
    }

private:
    mutable std::shared_mutex mu_;
    std::unordered_map<std::string, std::map<long, std::string>> data_;
};

int main() {
    TimeMap m;
    m.set("k", "v10", 10);
    m.set("k", "v20", 20);
    assert(!m.get("k", 5));
    assert(*m.get("k", 10) == "v10");
    assert(*m.get("k", 15) == "v10");
    assert(*m.get("k", 99) == "v20");
    assert(!m.get("missing", 1));
    m.set("k", "v15", 15);                      // out-of-order insert still works
    assert(*m.get("k", 17) == "v15");

    std::vector<std::thread> threads;           // concurrent writers and readers
    for (int t = 0; t < 4; t++)
        threads.emplace_back([&m, t] {
            for (long i = 0; i < 2000; i++) {
                m.set("c" + std::to_string(t), std::to_string(i), i);
                m.get("k", i);
            }
        });
    for (auto& t : threads) t.join();
    assert(*m.get("c3", 5000) == "1999");
}
```

- **Locking ladder:** one mutex; then a reader-writer lock (shown), so `get`s run in parallel; then a lock per hash shard. Move up a step only when measurements show threads waiting on the lock.
- **Real timestamps:** inject the clock so tests control time. Two `set`s in the same clock tick would collide, so store `max(now, last + 1)` to keep timestamps strictly increasing.
- **Future timestamp:** `get(k, 20)` asked at time 10 returns today's latest value, and asked again later returns a value set at 15. That falls out of this design as long as results aren't cached.

## 13.2 Serialize a key-value store

### The concept

**Prompt and gates.** (1) `serialize` and `deserialize` a string-to-string map whose keys and values may contain *any* bytes, including your delimiter, without a library such as JSON; (2) reject malformed input; (3) persist to disk and recover after a crash; (4) split into size-capped files, then add thread safety. A 2026 report has exactly these gates ([PracHub](https://prachub.com/companies/openai)).

**The OS idea: parsing untrusted bytes.** Every OS boundary is a parser for bytes someone else wrote: the arguments to a system call, a network packet, a file on a USB stick, a message from another process. The writer may be buggy or hostile, so the reader must never trust a length or offset it reads; one unchecked length is how a buffer overflow becomes a security hole. You know this from the VMM side: a guest writes virtqueue descriptors (address, length, flags) into shared memory, and your device emulation must check every one before using it.

**Why length prefixes.** The naive format is "key=value;key=value". But keys may contain `=` and `;`, so you'd need **escaping** (writing `\;` for a literal `;`, then `\\` for a literal backslash), which is fiddly and easy to get wrong. Binary protocols avoid it by writing each field's length first: the reader knows how many bytes to take before it reads them, so it never searches the payload for a delimiter.

**Key idea.** Write each string as `<length>:<bytes>`.

```text
{"ab": "c", "x:y": ""}   ->   2:ab1:c3:x:y0:
                              key  val key  val
```

*The colon inside `x:y` is harmless: the reader already knows it needs 3 bytes.*

**How the reader stays safe, step by step.** For each field:

1. Read digits up to the `:`. Reject anything that isn't a digit, and reject a number that overflows while you build it (a hostile file can say `99999999999999999999:`).
2. Check the length fits in the bytes that remain. If not, the file is truncated or lying: return an error.
3. Copy exactly that many bytes and move on.

A truncated or hostile file raises an error, never reads out of bounds.

**Complexity.** Both directions are O(total bytes).

### In Linux

**Netlink** is the socket-based protocol programs use to configure the kernel's networking (it's what the `ip` command speaks). Its messages are built from **type-length-value** attributes: a type number, a length, then that many bytes, for exactly this reason ([netlink intro](https://docs.kernel.org/userspace-api/netlink/intro.html)).

### Code and follow-ups

File: [`code/cpp/kv_serialize.cpp`](../code/cpp/kv_serialize.cpp)

```cpp
// Serialize a string->string map whose keys and values may contain ANY bytes.
#include <cassert>
#include <map>
#include <stdexcept>
#include <string>

using KV = std::map<std::string, std::string>;

static void put(std::string& out, const std::string& s) {
    out += std::to_string(s.size());
    out += ':';
    out += s;                                   // raw bytes, no escaping
}

std::string serialize(const KV& kv) {
    std::string out;
    for (const auto& [k, v] : kv) {
        put(out, k);
        put(out, v);
    }
    return out;
}

// Reads one length-prefixed string starting at pos and advances pos past it.
static std::string take(const std::string& in, size_t& pos) {
    size_t colon = in.find(':', pos);
    if (colon == std::string::npos || colon == pos)
        throw std::runtime_error("missing length");
    size_t len = 0;
    for (size_t i = pos; i < colon; i++) {
        if (in[i] < '0' || in[i] > '9') throw std::runtime_error("bad length");
        len = len * 10 + static_cast<size_t>(in[i] - '0');
        if (len > in.size()) throw std::runtime_error("length too large");
    }
    if (len > in.size() - (colon + 1)) throw std::runtime_error("truncated");
    pos = colon + 1 + len;
    return in.substr(colon + 1, len);
}

KV deserialize(const std::string& in) {
    KV kv;
    size_t pos = 0;
    while (pos < in.size()) {
        std::string k = take(in, pos);
        std::string v = take(in, pos);          // throws if the value is missing
        kv.emplace(std::move(k), std::move(v));
    }
    return kv;
}

int main() {
    KV kv{{"plain", "value"},
          {"has:colon", "line1\nline2"},
          {"3:abc", "looks like an encoding"},
          {"", "empty key"},
          {"empty value", ""},
          {std::string("nul\0byte", 8), "binary ok"}};
    assert(deserialize(serialize(kv)) == kv);
    assert(deserialize("").empty());
    assert(serialize({{"ab", "c"}}) == "2:ab1:c");

    for (const char* bad : {"5:ab", "2:ab", "x:ab1:c", ":ab", "99999999999999999999999:a"}) {
        bool threw = false;
        try { deserialize(bad); } catch (const std::runtime_error&) { threw = true; }
        assert(threw);                          // malformed input is rejected, never trusted
    }
}
```

- **Persisting safely:** a crash in the middle of overwriting a file leaves half old, half new. So write a temporary file, `fsync` it (wait until the data is really on the storage device), `rename` it over the old one (an atomic swap of names), then `fsync` the directory (so the rename itself is on disk). A crash leaves the old file or the new one, never a mix. Section 16.3 walks through each step, and Chapter 17 explains why the OS needs all four.
- **Size-capped shards:** cut the byte stream into files of N bytes and let records span files. A small **manifest** file lists the shards in order, and is itself replaced atomically as above.
- **Versioning:** add a version byte and a checksum (a number computed from the bytes, which changes if any byte is damaged) if the format will outlive the code that wrote it.

## 13.3 Resumable iterator

### The concept

**Prompt and gates.** (1) An iterator with `next()`, `get_state()` and `set_state()`, so a caller can checkpoint and resume; (2) over a list of lists; (3) over a chain of files; (4) asynchronous. The reported advice is to write the tests first.

**The OS idea: a cursor that survives between calls.** A **cursor** is a small value that marks "how far you've got" through a collection. An OS hands them out because big collections can't be returned in one call: a directory with a million files is read a few hundred entries per system call, and a `/proc` file (a text file the kernel generates on the fly, such as `/proc/meminfo`) is produced a page at a time. Between calls the program may do anything, and the collection may change, so the cursor must describe what the caller has already consumed in a form that works with nothing else remembered.

**Key idea.** The state is the smallest value that finds the next element: an index for a list, `(row, column)` for a list of lists. The trap is empty inner lists. Skip them **inside `next()`**, and every state you hand out is valid, including one just past the end of a row.

**Following one example.** Rows `[[1, 2], [], [3]]`. After returning 2, the state is `(0, 2)`: past the end of row 0. That's fine. The next `next()` sees column 2 is past row 0, moves to row 1, sees it's empty, moves to row 2, and returns 3. If you had skipped ahead eagerly after returning 2, the state would be `(2, 0)`, and the code that saves state would need to know about skipping too.

![Figure 13.1: Iterator2D state while walking rows with empty rows in between](../figures/fig-13-1-iterator-state.svg)

*Figure 13.1: the state `(1, 2)` points past the end of row 1. That's fine, because `next()` does the skipping, so restoring it replays exactly the same suffix.*

**Complexity.** `next()` is O(1) amortized: each empty row is skipped once. State is O(1).

### In Linux

**`getdents()`** is the system call behind `readdir()`: it fills a buffer with as many directory entries as fit and advances the open directory's position, so the next call continues where this one stopped. The position is the cursor.

**`seq_file`** is the kernel helper most `/proc` files are written with. A driver supplies four callbacks: `start` (find the element at a position), `next` (advance), `show` (print one element) and `stop` (release any lock). The helper calls them to fill one page at a time and resumes from a position on the next `read` ([seq_file](https://docs.kernel.org/filesystems/seq_file.html)): this problem's design.

### Code and follow-ups

File: [`code/cpp/resumable_iterator.cpp`](../code/cpp/resumable_iterator.cpp)

```cpp
// Resumable iterators: get_state() / set_state() let a caller checkpoint and resume.
#include <cassert>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

class ListIterator {
public:
    using State = size_t;
    explicit ListIterator(const std::vector<int>& v) : v_(v) {}

    std::optional<int> next() {                 // nullopt means exhausted
        if (i_ >= v_.size()) return std::nullopt;
        return v_[i_++];
    }
    State get_state() const { return i_; }
    void set_state(State s) { i_ = s; }

private:
    const std::vector<int>& v_;
    size_t i_ = 0;
};

// 2D version: walks the rows in order and skips empty rows.
class Iterator2D {
public:
    using State = std::pair<size_t, size_t>;    // (row, column)
    explicit Iterator2D(const std::vector<std::vector<int>>& rows) : rows_(rows) {}

    std::optional<int> next() {
        while (r_ < rows_.size() && c_ >= rows_[r_].size()) {   // finished or empty row
            r_++;
            c_ = 0;
        }
        if (r_ >= rows_.size()) return std::nullopt;
        return rows_[r_][c_++];
    }
    State get_state() const { return {r_, c_}; }
    void set_state(State s) {
        r_ = s.first;
        c_ = s.second;
    }

private:
    const std::vector<std::vector<int>>& rows_;
    size_t r_ = 0, c_ = 0;
};

template <class It>
static std::vector<int> drain(It& it) {
    std::vector<int> out;
    while (auto v = it.next()) out.push_back(*v);
    return out;
}

int main() {
    std::vector<int> v{1, 2, 3, 4};
    ListIterator a(v);
    assert(*a.next() == 1 && *a.next() == 2);
    auto saved = a.get_state();
    assert(*a.next() == 3);
    a.set_state(saved);                         // rewind to the checkpoint
    assert(drain(a) == (std::vector<int>{3, 4}));
    assert(!a.next());                          // stays exhausted

    std::vector<std::vector<int>> rows{{}, {1, 2}, {}, {}, {3}, {}};
    Iterator2D b(rows);
    std::vector<int> all = drain(b);
    assert(all == (std::vector<int>{1, 2, 3}));

    // Property test: from every position, a saved state replays the same suffix.
    Iterator2D c(rows);
    for (size_t taken = 0; taken <= all.size(); taken++) {
        auto st = c.get_state();
        assert(drain(c) == std::vector<int>(all.begin() + taken, all.end()));
        c.set_state(st);
        c.next();
    }
}
```

- **The test that matters:** from every position, save the state, drain the iterator, restore the state, and check you get the same suffix again. The listing does this.
- **Multi-file:** the state is (file index, the inner iterator's state). Keep the inner state opaque, so the outer iterator doesn't depend on how the inner one works.
- **Async:** `next()` becomes awaitable and can prefetch ahead, but the state describes only what the caller has *consumed*, not what was prefetched.
- **Lifetime:** these iterators point into the container; built from a temporary container, they **dangle** (point at freed memory).

## 13.4 Spreadsheet with formulas

### The concept

**Prompt and gates.** (1) `set_cell` and `get_cell`, where a cell holds a number or a formula such as `=A1+B2`, computed on read; (2) O(1) reads by updating dependents on write; (3) reject circular references; (4) more operators or ranges.

**The OS idea: dependency ordering.** A **dependency graph** is a set of things with arrows meaning "this must happen before that". A **topological order** is any order that respects every arrow. An OS meets this constantly: at boot, a service starts only after the services it needs; when the device suspends, a device powers down before the bus it sits on, and powers up after it. `make` rebuilds a file only after its inputs. A **cycle** (A needs B, B needs A) has no valid order, so it's an error to report, not something to loop on.

**Key idea.** An edge `A1 → A3` means "A3 reads A1". Keep edges both ways: what each cell reads (`refs_`) and who reads it (`users_`). On `set(cell)`:

1. Collect `cell` and everything **downstream** of it (cells that read it, cells that read those, and so on), in topological order: each cell after everything it reads.
2. If any of the new formula's references is in that set, it already depends on `cell`: the write would close a cycle. Reject it before changing anything.
3. Otherwise swap in the new edges and recompute the set in order.

**Following one example.** A1 changes from 1 to 10. A3 = A1+A2, A4 = A3+A2, A5 = A3+A4, B1 sums A1..A5. A2 doesn't read A1, so it's untouched.

```mermaid
flowchart LR
    A1["A1 = 10<br/>changed (1st)"] --> A3["A3 = A1+A2<br/>(2nd)"]
    A2["A2 = 2<br/>not affected"] --> A3
    A3 --> A4["A4 = A3+A2<br/>(3rd)"]
    A2 --> A4
    A3 --> A5["A5 = A3+A4<br/>(4th)"]
    A4 --> A5
    A1 --> B1["B1 = A1+…+A5<br/>(5th)"]
    A5 --> B1
    classDef hit fill:#f9d9a8,stroke:#333
    classDef calm fill:#eeeeee,stroke:#999
    class A1,A3,A4,A5,B1 hit
    class A2 calm
```

*Figure 13.2: changing A1 affects the orange cells. Topological order recomputes A5 only after both A3 and A4, so it never sees a stale input. Setting A1 to `=B1` is a cycle, because B1 is already in A1's downstream set.*

**Why topological order:** if you recomputed A5 before A4, A5 would use A4's old value. To get the order, run a depth-first search from the changed cell along "who reads me" edges, and append each cell to a list only *after* you've finished visiting all of its readers. Every cell then lands in the list after everything that depends on it, so reversing the list puts every cell before its readers, which is exactly "after its inputs".

**Check downstream, not upstream.** Walking upstream from the new references ("does anything A1 will read eventually read A1?") is also correct, but it costs the whole upstream graph. Building a chain A2 = A1, A3 = A2, …, each new cell's check walks every cell before it: 1 + 2 + … + 10,000 ≈ 50 million steps for a 10,000-cell chain, which is quadratic. The downstream set is needed for the recompute anyway, so checking against it is free.

**Complexity.** `get` is O(1). `set` is linear in the affected cells and their edges.

### In Linux

**systemd** is the first user-space program on most Linux systems; it starts every other service. Each service declares `After=` (start me after these) and `Requires=` (I can't run without these), and systemd orders startup by them.

**Device links** are the kernel's way to record "device A (the consumer) depends on device B (the supplier)", for example a camera sensor that needs a clock chip. The **PM core** (the kernel code that runs suspend and resume) uses them to suspend the consumer before its supplier and resume it after ([device links](https://docs.kernel.org/driver-api/device_link.html)).

### Code and follow-ups

File: [`code/cpp/spreadsheet.cpp`](../code/cpp/spreadsheet.cpp)

```cpp
// Spreadsheet: a cell holds a number or a formula such as "=A1+B2+3".
// get() is O(1). set() recomputes dependents in topological order and rejects cycles.
#include <cassert>
#include <cctype>
#include <chrono>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Sheet {
public:
    long get(const std::string& cell) const {
        auto it = value_.find(cell);
        return it == value_.end() ? 0 : it->second;         // an empty cell reads as 0
    }

    void set(const std::string& cell, const std::string& text) {
        std::vector<std::string> new_refs;
        long constant = parse(text, new_refs);               // throws on bad input
        std::vector<std::string> order = topo_from(cell);    // cell first, then its dependents
        std::unordered_set<std::string> affected(order.begin(), order.end());
        for (const auto& r : new_refs)                       // r already depends on cell?
            if (affected.count(r)) throw std::invalid_argument("cycle");

        // Nothing has been modified until this point, so a rejected set() leaves no trace.
        for (const auto& r : refs_[cell]) users_[r].erase(cell);
        for (const auto& r : new_refs) users_[r].insert(cell);
        refs_[cell] = new_refs;
        constant_[cell] = constant;

        for (const auto& c : order) {                        // edits above touched only edges into cell
            long v = constant_[c];
            for (const auto& r : refs_[c]) v += get(r);
            value_[c] = v;
        }
    }

private:
    // Splits "=A1+B2+3" into references and a constant sum. "42" is a plain number.
    static long parse(const std::string& text, std::vector<std::string>& refs) {
        if (text.empty() || text[0] != '=') return std::stol(text);
        long constant = 0;
        std::stringstream ss(text.substr(1));
        std::string term;
        while (std::getline(ss, term, '+')) {
            if (term.empty()) throw std::invalid_argument("bad formula");
            if (std::isdigit(static_cast<unsigned char>(term[0]))) constant += std::stol(term);
            else refs.push_back(term);
        }
        return constant;
    }

    // The cells affected by a change to `start`, each one after everything it reads.
    std::vector<std::string> topo_from(const std::string& start) const {
        std::vector<std::string> order;
        std::unordered_set<std::string> seen;
        std::function<void(const std::string&)> dfs = [&](const std::string& c) {
            if (!seen.insert(c).second) return;
            auto it = users_.find(c);
            if (it != users_.end())
                for (const auto& u : it->second) dfs(u);
            order.push_back(c);                              // post-order
        };
        dfs(start);
        return {order.rbegin(), order.rend()};               // reversed post-order
    }

    std::unordered_map<std::string, long> value_, constant_;
    std::unordered_map<std::string, std::vector<std::string>> refs_;         // cell -> cells it reads
    std::unordered_map<std::string, std::unordered_set<std::string>> users_; // cell -> cells reading it
};

int main() {
    Sheet s;
    s.set("A1", "1");
    s.set("A2", "2");
    s.set("A3", "=A1+A2");
    s.set("A4", "=A3+A2");
    s.set("A5", "=A3+A4");
    s.set("B1", "=A1+A2+A3+A4+A5");
    assert(s.get("A3") == 3 && s.get("A4") == 5 && s.get("A5") == 8 && s.get("B1") == 19);

    s.set("A1", "10");                           // propagates through every dependent
    assert(s.get("A3") == 12 && s.get("A4") == 14 && s.get("A5") == 26 && s.get("B1") == 64);

    bool threw = false;
    try { s.set("A1", "=B1"); } catch (const std::invalid_argument&) { threw = true; }
    assert(threw && s.get("A1") == 10);          // rejected, and the sheet is unchanged
    threw = false;
    try { s.set("D1", "=D1"); } catch (const std::invalid_argument&) { threw = true; }
    assert(threw);                               // self-reference

    s.set("A3", "7");                            // a formula replaced by a constant
    s.set("A1", "0");
    assert(s.get("A3") == 7 && s.get("A4") == 9);

    s.set("C1", "=Z9+5");                        // reference to a cell that isn't set yet
    assert(s.get("C1") == 5);
    s.set("Z9", "1");
    assert(s.get("C1") == 6);

    // A chain C0 <- C1 <- ... <- C9999. Each set affects one cell, so building it is linear.
    // A cycle check that walks everything upstream would make this quadratic.
    auto t0 = std::chrono::steady_clock::now();
    s.set("C0", "1");
    for (int i = 1; i < 10000; i++)
        s.set("C" + std::to_string(i), "=C" + std::to_string(i - 1) + "+1");
    assert(s.get("C9999") == 10000);
    assert(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
}
```

- **Gate 1 version:** store formulas and evaluate recursively on `get`, with a "visiting" set to catch cycles. Simpler, and the right first answer.
- **Recursion depth:** `topo_from` recurses once per cell in a chain, and each level uses a stack frame, so a long enough chain overflows the stack (about 30,000 cells overflow an 8 MB stack under AddressSanitizer, which makes frames bigger). Use an explicit stack, or **Kahn's algorithm**: repeatedly take a cell none of whose inputs are still pending.
- **Operators and ranges:** a small **recursive-descent parser** (one function per grammar rule, calling each other); `SUM(A1:A9)` expands to a list of references.
- **Batching:** apply many writes, then recompute the union of their downstream sets once.

## 13.5 GPU credits that expire

### The concept

**Prompt and gates.** (1) `add(time, amount, expires)` grants credits, and `cost(time, amount)` deducts them if enough unexpired credit exists, all or nothing; (2) credits expire automatically; (3) events arrive out of order; (4) many customers. It's the most often reported OpenAI coding question ([Hack2Hire](https://www.hack2hire.com/blog/openai-interview-process-rounds-format-timeline-2026)).

**The OS idea: quotas and deadline-ordered timers.** Two OS ideas meet here.

- **Resource accounting** is the OS keeping a balance per user: "this group of processes may use 200 ms of CPU every second", or "this app may use 2 GB of memory". It exists so one consumer can't starve the others.
- **Timers** are "do X at time T" requests. An OS may have thousands pending, and it only ever needs the *soonest* one, to program the hardware timer to fire then. So it keeps them in a structure ordered by deadline, where the minimum is always at hand.

**Key idea.** Keep the grants in a **min-heap ordered by expiry** (a heap always gives you its smallest item in O(log n)), plus a running balance.

1. **Before any operation, expire lazily:** while the top grant's expiry is at or before `now`, pop it and subtract what was left in it from the balance. Nothing runs in the background; expiry happens when someone looks. That's enough because nobody can observe the balance except through a call, and every call expires first.
2. **To spend,** check the balance first (all or nothing). Then take from the grant on top, the one that expires soonest: it's about to vanish, so using it loses the customer the least. Pop grants as they're used up; put back the last one if it's only partly used.

![Figure 13.3: spending from the grant that expires soonest](../figures/fig-13-3-credits-timeline.svg)

*Figure 13.3: grant B expires first, so the heap puts it on top and spends it first. Using A first would waste B's 4 credits at time 40.*

**Edge cases.** A negative `cost` is refused: it would mint credit with no grant behind it. A grant with `expires <= now` is ignored.

**Complexity.** Each heap push or pop is O(log n). Each grant is pushed once and popped for good once; a `cost` call may pop many grants, but it puts back at most one partly used one. So the total heap work over all calls is about two operations per grant plus one per call: O(log n) amortized per operation.

### In Linux

**hrtimers** (high-resolution timers) are the kernel's precise "call this function at time T" mechanism, used for `nanosleep`, timeouts and the scheduler tick. Pending hrtimers are kept in a **red-black tree** (a self-balancing sorted tree) ordered by expiry, with the earliest cached, so the next one to fire is always at hand: the job the min-heap does here ([hrtimers](https://docs.kernel.org/timers/hrtimers.html)).

### Code and follow-ups

File: [`code/cpp/credits.cpp`](../code/cpp/credits.cpp)

```cpp
// GPU credits: grants expire; spending uses the grant that expires soonest.
#include <algorithm>
#include <cassert>
#include <functional>
#include <queue>
#include <vector>

class Credits {
public:
    // `amount` credits are usable from `now` until `expires` (exclusive).
    void add(long now, long amount, long expires) {
        expire_until(now);
        if (amount > 0 && expires > now) {
            grants_.push({expires, amount});
            balance_ += amount;
        }
    }

    long balance(long now) {
        expire_until(now);
        return balance_;
    }

    // All or nothing: returns false and changes nothing if the balance is short.
    bool cost(long now, long amount) {
        expire_until(now);
        if (amount < 0 || amount > balance_) return false;
        balance_ -= amount;
        while (amount > 0) {
            Grant g = grants_.top();
            grants_.pop();
            long used = std::min(amount, g.left);
            amount -= used;
            g.left -= used;
            if (g.left > 0) grants_.push(g);                 // partly used: put it back
        }
        return true;
    }

private:
    struct Grant {
        long expires, left;
        bool operator>(const Grant& o) const { return expires > o.expires; }
    };

    void expire_until(long now) {                            // drop grants with expires <= now
        while (!grants_.empty() && grants_.top().expires <= now) {
            balance_ -= grants_.top().left;
            grants_.pop();
        }
    }

    // Min-heap on expiry time.
    std::priority_queue<Grant, std::vector<Grant>, std::greater<Grant>> grants_;
    long balance_ = 0;
};

int main() {
    Credits c;
    c.add(10, 5, 20);
    assert(c.cost(15, 3));                       // 2 left, expiring at 20
    assert(c.balance(19) == 2);
    assert(c.balance(20) == 0);                  // expired

    c.add(30, 10, 100);
    c.add(31, 4, 40);                            // expires sooner, so it's spent first
    assert(c.cost(32, 5));                       // 4 from the second grant, 1 from the first
    assert(c.balance(41) == 9);                  // nothing was left to expire at 40
    assert(!c.cost(41, 10));                     // short by one: refused
    assert(c.balance(41) == 9);                  // and unchanged
    assert(c.cost(41, 9) && c.balance(41) == 0);
    assert(!c.cost(50, 1));

    c.add(60, 5, 100);
    assert(!c.cost(60, -5) && c.balance(60) == 5);   // a negative cost can't mint credit
    assert(!c.cost(61, 10) && c.cost(61, 5));
}
```

- **Time order:** this version assumes calls arrive in time order. If events can arrive out of order (reported in 2026), keep every event sorted by time and answer a query by replaying up to that time, O(n) per query; add periodic snapshots of the balance if queries are frequent.
- **Which credits first?** Soonest-to-expire favours the customer; some reports say oldest-granted. Ask; it changes only the heap's key.
- **Many customers:** a map from customer to `Credits`, a lock per customer. Integers for money, never floats (floats can't represent 0.1 exactly, so balances drift).

## 13.6 `cd` with symbolic links

### The concept

**Prompt and gates.** (1) `cd(current, target)` returns the new absolute path, handling `.`, `..`, absolute targets and repeated slashes, with going above `/` an error; (2) `~` is the home directory; (3) a symlink table where the longest matching link wins and links chain; (4) a link cycle is an error.

**The OS idea: path name resolution.** Every `open("/a/b/c")` makes the OS turn a string into a file. It walks one **component** (the part between slashes) at a time: start at `/`, find `a` in it, find `b` in that, and so on. `.` means "stay here" and `..` means "go to the parent". A **symbolic link** is a special file whose content is another path; when the walk reaches one, it continues from the path the link names. Links can point at other links, and can form loops (`/a → /b`, `/b → /a`), so the OS caps how many it follows; otherwise one bad link would hang the system call forever.

**Key idea.** Three small functions:

1. **Join:** an absolute target (starting with `/`) replaces the current directory; `~` becomes home; otherwise append the target to the current directory.
2. **Normalise** with a stack: split on `/`, skip empty parts (from `//`) and `.`, pop on `..` (error if the stack is already empty: that's above `/`), push anything else.
3. **Resolve links:** find the longest prefix of the path that is in the link table (try the whole path first, then each parent), replace it with the link's target, normalise, and repeat until no link applies.

**Following one example.** Links: `/foo/bar → /abc`, `/abc → /bcd`, `/bcd/baz → /xyz`.

```mermaid
flowchart TD
    S["cd('/foo/bar', 'baz')"] --> J["join: /foo/bar/baz"]
    J --> N["normalise: /foo/bar/baz"]
    N --> L1["longest link: /foo/bar → /abc<br/>path = /abc/baz"]
    L1 --> L2["longest link: /abc → /bcd<br/>path = /bcd/baz"]
    L2 --> L3["longest link: /bcd/baz → /xyz<br/>path = /xyz"]
    L3 --> R["no link applies: return /xyz"]
```

*Figure 13.4: each step replaces the longest linked prefix and keeps the rest. The loop stops when nothing matches, when a path repeats (a cycle), or after 40 links.*

**Two ways to loop forever.** A cycle (`/a → /b`, `/b → /a`) repeats a path, so a `seen` set catches it. A link that grows the path (`/a → /a/b` gives `/a/b`, then `/a/b/b`, then `/a/b/b/b`, …) never repeats, so the `seen` set never fires; only a hop limit stops it. Use 40, the same limit Linux uses.

**Complexity.** Each step tries O(depth) prefixes, each a map lookup on a string of length O(L); at most 40 steps.

### In Linux

The kernel's path walk (documented in [path-lookup](https://docs.kernel.org/filesystems/path-lookup.html)) follows at most 40 symbolic links in one lookup, then fails the system call with `ELOOP`, the error code whose message is "Too many levels of symbolic links".

### Code and follow-ups

File: [`code/cpp/cd_symlinks.cpp`](../code/cpp/cd_symlinks.cpp)

```cpp
// cd(current, target, home, links): the resulting absolute path, or nullopt on error.
#include <cassert>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using Links = std::map<std::string, std::string>;

// Collapse ".", ".." and repeated slashes. Going above "/" is an error.
static std::optional<std::string> normalize(const std::string& path) {
    std::vector<std::string> parts;
    std::stringstream ss(path);
    std::string p;
    while (std::getline(ss, p, '/')) {
        if (p.empty() || p == ".") continue;
        if (p == "..") {
            if (parts.empty()) return std::nullopt;
            parts.pop_back();
        } else {
            parts.push_back(p);
        }
    }
    std::string out;
    for (const auto& s : parts) out += "/" + s;
    return out.empty() ? "/" : out;
}

// Replace the longest linked prefix, again and again, until no link applies.
static std::optional<std::string> resolve(std::string path, const Links& links) {
    std::set<std::string> seen;
    for (int hops = 0;; hops++) {
        // Same path twice is a cycle. A link that grows the path (/a -> /a/b) never repeats
        // a path, so also cap the links followed, as Linux does (ELOOP after 40).
        if (!seen.insert(path).second || hops > 40) return std::nullopt;
        bool replaced = false;
        // Candidate prefixes, longest first: the whole path, then each parent directory.
        for (size_t end = path.size(); end > 0; end = path.rfind('/', end - 1)) {
            auto it = links.find(path.substr(0, end));
            if (it == links.end()) continue;
            auto next = normalize(it->second + path.substr(end));
            if (!next) return std::nullopt;
            path = *next;
            replaced = true;
            break;
        }
        if (!replaced) return path;
    }
}

std::optional<std::string> cd(const std::string& cur, const std::string& target,
                              const std::string& home = "/home/user",
                              const Links& links = {}) {
    std::string joined;
    if (!target.empty() && target[0] == '/')
        joined = target;                                     // absolute
    else if (target == "~" || target.rfind("~/", 0) == 0)
        joined = home + target.substr(1);                    // home-relative
    else
        joined = cur + "/" + target;                         // relative
    auto norm = normalize(joined);
    return norm ? resolve(*norm, links) : std::nullopt;
}

int main() {
    assert(*cd("/foo/bar", "baz") == "/foo/bar/baz");
    assert(*cd("/foo/../", "./baz") == "/baz");
    assert(*cd("/", "foo/bar/../baz") == "/foo/baz");
    assert(!cd("/", ".."));                                  // above the root
    assert(*cd("/a", "/x//y/.") == "/x/y");
    assert(*cd("/a", "~/docs", "/home/me") == "/home/me/docs");
    assert(*cd("/a", "~", "/home/me") == "/home/me");

    assert(*cd("/foo/bar", "baz", "/h", {{"/foo/bar", "/abc"}}) == "/abc/baz");
    assert(*cd("/foo/bar", "baz", "/h",
               {{"/foo/bar", "/abc"}, {"/abc", "/bcd"}, {"/bcd/baz", "/xyz"}}) == "/xyz");
    assert(*cd("/foo/bar", "baz", "/h",
               {{"/foo/bar", "/abc"}, {"/foo/bar/baz", "/xyz"}}) == "/xyz");   // longest wins
    assert(!cd("/", "a", "/h", {{"/a", "/b"}, {"/b", "/a"}}));                // cycle
    assert(!cd("/", "a", "/h", {{"/a", "/a/b"}}));                            // grows forever
}
```

- **Clarify the semantics.** The reported examples apply links to the already-normalised path. A real kernel resolves links component by component as it walks, so `..` after a symlink means the parent of the link's *target*, not of the link. Say this unprompted.
- **Relative link targets:** treated as absolute here; a real one is resolved from the directory containing the link.
- **Faster prefix matching:** a **trie** (a tree with one level per path component) finds the longest linked prefix in one walk.

## 13.7 In-memory database

### The concept

**Prompt and gates.** (1) Create a table from column names and insert rows; (2) `select` with ANDed conditions using `=`, `<` and `>`; (3) order by one column; (4) order by several columns, each ascending or descending. No SQL parsing, and no gate may break earlier calls.

**The OS idea: interfaces that grow without breaking callers.** The graded skill is **interface evolution**. An OS can never change a system call in a way that breaks programs already written against it: those programs are on millions of devices and won't be recompiled. So every OS interface is designed to grow: new optional fields, flags that default to "old behaviour". Here, gate 1's calls must still compile and behave the same at gate 4 (section 3.4 covers this for kernel interfaces).

**Key idea.** A row is a map from column name to value. `select` keeps rows that pass every condition, then does one **stable sort** with a comparator that walks the order-by list: compare on the first key, and only if that ties, on the second, and so on. That single comparator handles any number of keys, which is why gate 4 doesn't need new sorting code. A sort is **stable** if items that compare equal keep their original order, so rows tied on every key stay in insertion order, and the output is the same every run.

```text
order_by = [score desc, age asc]
  compare(a, b):  a.score != b.score ? a.score > b.score
                : a.age   != b.age   ? a.age   < b.age
                : false   (equal: stable_sort keeps insertion order)
```

**Complexity.** O(n · c) to filter n rows on c conditions, then O(m log m · k) to sort m matches on k keys.

### In Linux

New system calls are designed to grow. **`openat2()`** is a newer form of `open` that takes a pointer to a **`struct open_how`** plus that struct's size. A later kernel can add fields to the end; it tells versions apart by the size the program passed, and refuses non-zero values in fields it doesn't know ([openat2(2)](https://man7.org/linux/man-pages/man2/openat2.2.html)). Default arguments or an options struct do the same job in your C++ API.

### Code and follow-ups

File: [`code/cpp/memdb.cpp`](../code/cpp/memdb.cpp)

```cpp
// In-memory table: insert rows, select with AND-ed conditions and multi-column ordering.
#include <algorithm>
#include <cassert>
#include <map>
#include <string>
#include <vector>

using Row = std::map<std::string, long>;                    // column -> value

struct Cond {
    std::string col;
    char op;                                                // '=', '<' or '>'
    long val;
};

struct Order {
    std::string col;
    bool desc = false;
};

class Table {
public:
    void insert(Row r) { rows_.push_back(std::move(r)); }

    // Defaults keep earlier call sites working as features are added.
    std::vector<Row> select(const std::vector<Cond>& where = {},
                            const std::vector<Order>& order_by = {}) const {
        std::vector<Row> out;
        for (const Row& r : rows_)
            if (std::all_of(where.begin(), where.end(),
                            [&](const Cond& c) { return matches(r, c); }))
                out.push_back(r);

        // stable_sort keeps insertion order among rows that compare equal.
        std::stable_sort(out.begin(), out.end(), [&](const Row& a, const Row& b) {
            for (const Order& o : order_by) {
                long x = a.at(o.col), y = b.at(o.col);
                if (x != y) return o.desc ? x > y : x < y;
            }
            return false;
        });
        return out;
    }

private:
    static bool matches(const Row& r, const Cond& c) {
        auto it = r.find(c.col);
        if (it == r.end()) return false;                    // unknown column never matches
        switch (c.op) {
        case '=': return it->second == c.val;
        case '<': return it->second < c.val;
        case '>': return it->second > c.val;
        }
        return false;
    }

    std::vector<Row> rows_;
};

int main() {
    Table t;
    t.insert({{"id", 1}, {"age", 30}, {"score", 70}});
    t.insert({{"id", 2}, {"age", 25}, {"score", 90}});
    t.insert({{"id", 3}, {"age", 30}, {"score", 90}});
    t.insert({{"id", 4}, {"age", 41}, {"score", 50}});

    assert(t.select().size() == 4);                         // no filter returns every row
    auto r = t.select({{"age", '=', 30}});
    assert(r.size() == 2 && r[0].at("id") == 1 && r[1].at("id") == 3);
    r = t.select({{"age", '>', 26}, {"score", '>', 60}});    // AND of two conditions
    assert(r.size() == 2);
    r = t.select({}, {{"score", true}, {"age", false}});    // score descending, then age
    assert(r[0].at("id") == 2 && r[1].at("id") == 3 && r[2].at("id") == 1 && r[3].at("id") == 4);
    assert(t.select({{"nope", '=', 1}}).empty());
}
```

- **API evolution** is what the interviewer watches: default arguments (or an options struct) keep gate 1's calls compiling at gate 4.
- **Indexes:** a hash index per column makes equality lookups O(1); a sorted index serves ranges.
- **OR conditions:** a small expression tree (AND and OR nodes over condition leaves).

## 13.8 Multithreaded web crawler

### The concept

**Prompt and gates.** (1) Crawl from a seed URL; (2) with several threads; (3) fetch each URL at most once and survive failed fetches; (4) stop cleanly when there's nothing left, then rate-limit.

**The OS idea: a worker pool, and knowing when it's drained.** A **worker pool** is a fixed set of threads that take jobs from one shared queue. OSes use them everywhere: to run deferred driver work, to do disk I/O for many callers. The subtle part is **drain detection**: knowing the pool is truly finished. "The queue is empty" isn't enough, because a worker in the middle of a job can still add new jobs. The pool is drained only when the queue is empty **and** no worker is running a job.

**Key idea.** A shared queue and a visited set under one mutex, plus a `busy` count of workers mid-fetch and a **condition variable** (a place where threads sleep until another thread signals "something changed, check again"). Mark a URL as seen when it's **queued**, not when fetched. If you marked it on fetch, two pages linking to the same URL could both find it unseen in the gap before either worker fetched it, and queue it twice.

```mermaid
stateDiagram-v2
    [*] --> Waiting
    Waiting --> Fetching: queue not empty, so pop a URL, busy += 1, unlock
    Fetching --> Merging: fetch returns or throws, then lock
    Merging --> Waiting: busy -= 1, queue unseen links, notify_all
    Waiting --> Done: queue empty AND busy == 0
    Done --> [*]: notify_all, so the others exit too
```

*Figure 13.5: one worker's life. Waiting only for "queue not empty" deadlocks at the end; exiting on "queue empty" alone stops while others can still add work.*

**Following the end of a crawl.** Two workers. Worker 1 is fetching the last page; worker 2 finds the queue empty. If worker 2 exits now, and worker 1's page contains three new links, nobody fetches them. If worker 2 instead waits for "queue not empty", and worker 1's page has no links, worker 2 sleeps forever. With the combined rule, worker 2 waits; worker 1 finishes, sets `busy` to 0, and wakes everyone; both see "empty and nobody busy" and exit.

**Don't hold the lock during the fetch,** or only one thread fetches at a time and the crawler is single-threaded with extra steps. Draining a VMM's I/O thread pool before a snapshot follows the same done rule.

**Complexity.** O(V + E) fetches and set operations (V pages, E links); the speed-up comes from overlapping fetches.

### In Linux

A **workqueue** is the kernel's worker pool: drivers queue small functions ("work items") and kernel threads run them later, where sleeping is allowed. **`flush_workqueue()`** sleeps until every work item queued before the call has finished, and isn't livelocked by items queued after it ([workqueue](https://docs.kernel.org/core-api/workqueue.html)). Drivers call it before freeing data those items use.

### Code and follow-ups

File: [`code/cpp/crawler.cpp`](../code/cpp/crawler.cpp)

```cpp
// Multithreaded crawler: N workers, each URL fetched at most once, clean shutdown.
#include <cassert>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// A fetch function returns the links found on a page. Injecting it makes the crawler testable.
using Fetch = std::function<std::vector<std::string>(const std::string&)>;

std::set<std::string> crawl(const std::string& seed, const Fetch& fetch, int workers) {
    std::mutex mu;                              // protects todo, seen and busy
    std::condition_variable cv;
    std::queue<std::string> todo;
    std::set<std::string> seen{seed};
    int busy = 0;                               // workers currently inside fetch()

    todo.push(seed);
    auto worker = [&] {
        std::unique_lock lock(mu);
        for (;;) {
            cv.wait(lock, [&] { return !todo.empty() || busy == 0; });
            if (todo.empty()) {                 // nothing queued and nobody can add more
                cv.notify_all();
                return;
            }
            std::string url = std::move(todo.front());
            todo.pop();
            busy++;
            lock.unlock();                      // never hold the lock across I/O

            std::vector<std::string> links;
            try {
                links = fetch(url);
            } catch (...) {
                // A failed page contributes no links. A real crawler would retry.
            }

            lock.lock();
            busy--;
            for (auto& l : links)
                if (seen.insert(l).second)      // dedupe when enqueuing, under the lock
                    todo.push(std::move(l));
            cv.notify_all();
        }
    };

    std::vector<std::thread> pool;
    for (int i = 0; i < workers; i++) pool.emplace_back(worker);
    for (auto& t : pool) t.join();
    return seen;
}

int main() {
    std::map<std::string, std::vector<std::string>> web{
        {"a", {"b", "c"}}, {"b", {"c", "d", "a"}}, {"c", {"a"}},
        {"d", {"e", "boom"}}, {"e", {}}};
    std::mutex m;
    std::map<std::string, int> hits;
    Fetch fetch = [&](const std::string& url) {
        {
            std::lock_guard<std::mutex> g(m);
            hits[url]++;
        }
        if (url == "boom") throw std::runtime_error("fetch failed");
        return web.at(url);
    };

    for (int round = 0; round < 200; round++) {             // repeat to shake out races
        hits.clear();
        auto seen = crawl("a", fetch, 8);
        assert(seen == (std::set<std::string>{"a", "b", "c", "d", "e", "boom"}));
        for (const auto& [url, n] : hits) assert(n == 1);   // every page fetched exactly once
    }
}
```

- **Rate limiting:** a **token bucket** per host: tokens refill at a fixed rate up to a maximum (the allowed burst); each fetch spends one token or waits for one.
- **Backpressure:** bound the queue, so producers slow down when consumers fall behind instead of memory growing without limit.
- **Dedupe:** normalise URLs before the visited check; stay on one domain if asked.
- **Failures:** retry with backoff (wait longer after each failure); persist the visited set so a crash can resume.

## 13.9 Count the nodes in a tree of machines

### The concept

**Prompt and gates.** (1) Each node is a machine that can only message its parent and children through an asynchronous `send`; implement `receive` so the root learns how many machines exist; (2) messages arrive in any order; (3) messages can be lost or nodes die; (4) several counts at once.

**The OS idea: aggregation up a tree.** On a machine with many CPUs, one shared counter that every CPU updates becomes a bottleneck: the cache line holding it bounces between CPUs on every update. The fix is to arrange the CPUs in a tree: each one reports to a small group leader, leaders report up, and the root learns the total once everyone has checked in. Ask everyone, combine answers on the way back, act when the last arrives.

**Key idea.** A "count" request travels down; answers are summed on the way up.

1. On receiving the request, a node sends it to each child, records how many children haven't replied (`pending`), and starts its sum at 1 (itself).
2. Each reply adds to the sum and decrements `pending`.
3. When `pending` hits zero, the node replies to its parent with its sum. A leaf has no children, so it replies at once.

```mermaid
sequenceDiagram
    participant R as Root
    participant A as Node A
    participant L as Leaf L
    participant B as Leaf B
    R->>A: count
    R->>B: count
    B-->>R: result 1
    A->>L: count
    L-->>A: result 1
    A-->>R: result 2 (A + L)
    Note over R: pending hits 0: total = 1 + 1 + 2 = 4
```

*Figure 13.6: replies arrive in any order. Each node acts only on how many replies are pending, never on their sequence.*

**Complexity.** 2(n − 1) messages (one request and one reply per edge) and O(depth) rounds.

### In Linux

**RCU** (section 2.8) must learn when every CPU has passed a **quiescent state**, a moment when it can't be holding any old pointer (for example, it went idle or switched tasks). **Tree RCU**, the implementation used on most systems, collects those reports up a tree of `struct rcu_node` records (one per group of CPUs), so the root learns that every CPU has checked in without all CPUs fighting over one lock.

### Code and follow-ups

File: [`code/cpp/node_count.cpp`](../code/cpp/node_count.cpp)

```cpp
// Count machines in a tree where a node can only message its parent and children.
#include <cassert>
#include <deque>
#include <map>
#include <string>
#include <vector>

struct Message {
    int from, to;
    std::string type;
    int value;
};

static std::deque<Message> network;             // stands in for the async transport

struct Node {
    int id = 0, parent = -1;                    // parent is -1 at the root
    std::vector<int> children;
    int pending = 0, sum = 0, result = -1;

    void send(int to, const std::string& type, int value = 0) {
        network.push_back({id, to, type, value});
    }

    void receive(const Message& m) {
        if (m.type == "count") {                // request travelling down
            pending = static_cast<int>(children.size());
            sum = 1;                            // count myself
            if (pending == 0) {
                reply();                        // a leaf answers at once
                return;
            }
            for (int c : children) send(c, "count");
        } else if (m.type == "result") {        // answer travelling up
            sum += m.value;
            if (--pending == 0) reply();
        }
    }

    void reply() {
        if (parent < 0) result = sum;           // the root is done
        else send(parent, "result", sum);
    }
};

int main() {
    std::map<int, Node> nodes;
    auto link = [&](int p, int c) {
        nodes[p].id = p;
        nodes[c].id = c;
        nodes[c].parent = p;
        nodes[p].children.push_back(c);
    };
    link(0, 1); link(0, 2); link(1, 3); link(1, 4); link(2, 5); link(2, 6);

    nodes[0].receive({-1, 0, "count", 0});      // kick off at the root
    bool from_front = false;
    while (!network.empty()) {                  // deliver in a scrambled order
        Message m = from_front ? network.front() : network.back();
        if (from_front) network.pop_front();
        else network.pop_back();
        from_front = !from_front;
        nodes[m.to].receive(m);
    }
    assert(nodes[0].result == 7);
}
```

- **The real question is failure.** A lost message or dead child leaves `pending` above zero forever, and the root hangs. Add a request ID, a per-child timeout and retries; remember which children answered for that ID, so a duplicate reply isn't counted twice.
- **Partial answers:** after a deadline, report a partial count flagged incomplete rather than hang.
- **Concurrent counts:** key `pending` and `sum` by request ID.

## 13.10 Bit, address and input utilities (C)

### The concept

**Prompt and gates.** Short C questions with evidence for OpenAI: (1) reverse the bits of a 32-bit integer, then make it fast, and (2) debounce a button (both listed for OpenAI embedded roles, [Dataford](https://dataford.io/interview-guides/openai/embedded-engineer)); (3) is an IPv4 address inside a CIDR range; (4) cover an address range with the fewest CIDR blocks (reported for OpenAI screens through 2026, [FastPrep](https://www.fastprep.io/openai-interview)).

**The OS ideas.** Three everyday OS jobs need this bit-level care:

- **Device registers** pack several fields into one 32-bit word (bits 0–3 a mode, bit 7 an enable flag), so drivers shift and mask constantly.
- **Routing and firewall rules** match addresses against a prefix: "everything in 192.168.0.0/16 goes to Wi-Fi".
- **Input drivers** clean up noisy hardware signals before reporting a key press.

**Reverse bits.** Swap ever-larger groups: neighbouring bits, then pairs, then nibbles (4 bits), then bytes, then 16-bit halves. Each step doubles the group size, and 2⁵ = 32, so five mask-and-shift steps reverse all 32 bits, with no loop. It works because reversing a word is the same as swapping its two halves and reversing each half, applied all the way down.

**CIDR membership.** **CIDR** notation writes a block of addresses as a starting address and a prefix length: `192.168.0.0/16` means "every address whose first 16 bits equal those of 192.168.0.0". Build a **mask** with that many leading one-bits; an address is inside if `(ip & mask) == (net & mask)`.

**Range to CIDR blocks.** Cover a range like `.7 to .16` with as few blocks as possible. At the current start, the biggest block you may use is limited by two things. First, **alignment**: a CIDR block of size 2^k fixes the top 32 − k bits and lets the low k bits vary, so it must start at a multiple of 2^k; the start's lowest set bit is therefore the biggest size allowed. Second, what's left of the range. Take the biggest allowed block, advance past it, repeat.

Any IPv4 range needs at most 62 blocks. Going up from the start, alignment lets the blocks only grow, using each size at most once; going down towards the end, the remaining length lets them only shrink, again each size at most once. Sizes 2⁰ to 2³⁰ give 31 sizes on each side: 2 × 31 = 62.

```text
ip       192.168.1.77  = 11000000 10101000 00000001 01001101
net      192.168.0.0   = 11000000 10101000 00000000 00000000
mask /16               = 11111111 11111111 00000000 00000000
(ip & mask) == (net & mask)   ->  inside

range 255.0.0.7 .. 255.0.0.16:
  start .7  (lowest set bit 1)  -> 255.0.0.7/32
  start .8  (lowest set bit 8)  -> 255.0.0.8/29   covers .8-.15
  start .16 (only 1 left)       -> 255.0.0.16/32
```

*The `/0` mask is all zeros and matches everything. Build it as a special case, because shifting a 32-bit value by 32 is undefined behaviour in C (the compiler may produce anything). The range walk uses 64-bit arithmetic so "one past 255.255.255.255" fits.*

**Leading zeros are a security bug.** `inet_pton()` (the modern C function that parses an address string) rejects `010.0.0.1`, but the older `inet_aton()` reads a leading 0 as octal (base 8): 8.0.0.1. If an allow-list check and the code that connects parse the same string differently, an attacker can pass the check with one meaning and connect with the other. So this parser refuses leading zeros.

**Debounce.** A mechanical button's metal contacts physically bounce for a few milliseconds when pressed, so the signal flips on-off-on several times. Reading every flip as a key press would type "aaaa". **Debouncing** means: sample the input on a timer (say every millisecond), and accept a new level only after N consecutive samples agree. Pick N so that N samples span longer than a bounce lasts: with 1 ms samples and bounces under 5 ms, N = 5 means a level is accepted only once it has stayed put for 5 ms, which a brief bounce never does, while a real press (held for tens of milliseconds) always does.

**Complexity.** Reverse, membership and each debounce sample are O(1); the range walk emits at most 62 blocks.

### In Linux

**`gpio-keys`** is the kernel driver for buttons wired to general-purpose I/O pins (power and volume keys on most phones). Its **device-tree** entry (the hardware description file the board ships with) takes a `debounce-interval` property in milliseconds, default 5 ([binding](https://www.kernel.org/doc/Documentation/devicetree/bindings/input/gpio-keys.txt)).

### Code and follow-ups

File: [`code/c/bit_utils.c`](../code/c/bit_utils.c)

```c
/* Bit, address and input utilities: reverse bits, CIDR, range-to-CIDR, debounce. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Reverse 32 bits by swapping ever-larger groups: five steps, no loop. */
static uint32_t reverse_bits(uint32_t x)
{
	x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);    /* neighbours */
	x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);    /* pairs */
	x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);    /* nibbles */
	x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);    /* bytes */
	return (x >> 16) | (x << 16);                               /* halves */
}

/* Parse "a.b.c.d" into host byte order. Returns false on malformed input. */
static bool parse_ipv4(const char *s, uint32_t *out)
{
	uint32_t ip = 0;

	for (int i = 0; i < 4; i++) {
		unsigned v = 0, digits = 0;

		while (*s >= '0' && *s <= '9') {
			if (digits && v == 0)
				return false;   /* leading zero: inet_aton() reads "010" as octal */
			v = v * 10 + (unsigned)(*s++ - '0');
			if (++digits > 3 || v > 255)
				return false;
		}
		if (!digits || *s != (i < 3 ? '.' : '\0'))
			return false;
		if (i < 3)
			s++;
		ip = ip << 8 | v;
	}
	*out = ip;
	return true;
}

/* Is ip inside net/prefix? Shifting by 32 is undefined, so /0 is special-cased. */
static bool in_cidr(uint32_t ip, uint32_t net, unsigned prefix)
{
	uint32_t mask;

	if (prefix > 32)
		return false;
	mask = prefix ? ~UINT32_C(0) << (32 - prefix) : 0;
	return (ip & mask) == (net & mask);
}

/* Cover [first, last] with the fewest CIDR blocks. Returns how many were written. */
struct cidr {
	uint32_t net;
	unsigned prefix;
};

static unsigned range_to_cidr(uint32_t first, uint32_t last, struct cidr *out, unsigned max)
{
	uint64_t start = first, end = (uint64_t)last + 1;   /* half-open; 64-bit so 2^32 fits */
	unsigned n = 0;

	while (first <= last && start < end && n < max) {
		/* Biggest block aligned at start (its lowest set bit), shrunk to fit. */
		uint64_t size = start ? (start & -start) : UINT64_C(1) << 32;
		unsigned prefix = 32;

		while (size > end - start)
			size >>= 1;
		for (uint64_t s = size; s > 1; s >>= 1)
			prefix--;
		out[n].net = (uint32_t)start;
		out[n++].prefix = prefix;
		start += size;
	}
	return n;
}

/* Debounce: accept a new level only after `threshold` consecutive samples of it. */
struct debounce {
	bool state;             /* debounced output */
	unsigned count;         /* consecutive samples that disagree with state */
};

static bool debounce_sample(struct debounce *d, bool raw, unsigned threshold)
{
	if (raw == d->state) {
		d->count = 0;
	} else if (++d->count >= threshold) {
		d->state = raw;
		d->count = 0;
	}
	return d->state;
}

int main(void)
{
	uint32_t ip, net, scratch, lo, hi;
	struct cidr c[64];
	struct debounce d = { 0 };
	bool noisy[] = { 1, 0, 1, 1, 0, 1, 1, 1, 1, 0, 1 };
	bool want[]  = { 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1 };

	assert(reverse_bits(0x00000001u) == 0x80000000u);
	assert(reverse_bits(0x12345678u) == 0x1E6A2C48u);
	assert(reverse_bits(reverse_bits(0xDEADBEEFu)) == 0xDEADBEEFu);

	assert(parse_ipv4("192.168.1.77", &ip) && ip == 0xC0A8014Du);
	assert(parse_ipv4("192.168.0.0", &net));
	assert(in_cidr(ip, net, 16) && !in_cidr(ip, net, 24));
	assert(in_cidr(ip, 0, 0));              /* 0.0.0.0/0 matches everything */
	assert(in_cidr(ip, ip, 32) && !in_cidr(ip, ip, 33));
	assert(!parse_ipv4("256.1.1.1", &scratch));
	assert(!parse_ipv4("1.2.3", &scratch));
	assert(!parse_ipv4("1.2.3.4.5", &scratch));
	assert(!parse_ipv4("1..2.3", &scratch));
	assert(!parse_ipv4("010.0.0.1", &scratch));    /* octal or decimal? refuse */
	assert(parse_ipv4("10.0.0.0", &scratch) && scratch == 0x0A000000u);

	/* 255.0.0.7 .. 255.0.0.16 -> 255.0.0.7/32, 255.0.0.8/29, 255.0.0.16/32 */
	assert(parse_ipv4("255.0.0.7", &lo) && parse_ipv4("255.0.0.16", &hi));
	assert(range_to_cidr(lo, hi, c, 64) == 3);
	assert(c[0].net == lo && c[0].prefix == 32);
	assert(c[1].net == lo + 1 && c[1].prefix == 29);
	assert(c[2].net == hi && c[2].prefix == 32);
	assert(range_to_cidr(0, UINT32_MAX, c, 64) == 1 && c[0].prefix == 0);
	assert(range_to_cidr(0x0A000000u, 0x0A0000FFu, c, 64) == 1 && c[0].prefix == 24);
	assert(range_to_cidr(1, UINT32_MAX - 1, c, 64) == 62);     /* the worst case */
	assert(range_to_cidr(5, 4, c, 64) == 0);

	for (unsigned i = 0; i < sizeof(noisy) / sizeof(noisy[0]); i++)
		assert(debounce_sample(&d, noisy[i], 3) == want[i]);
	puts("bits ok");
	return 0;
}
```

- **Reverse bits, three ways:** the loop (32 iterations), the swap (5 steps), and a 256-entry byte table (memory for speed). On Arm a single instruction does it (`RBIT`).
- **Range given as start + count:** convert to `[start, start + count − 1]` first, checking for overflow past 255.255.255.255.
- **Debounce in an interrupt:** an **interrupt** is the CPU stopping what it's doing to run a short handler the instant a device signals. A bouncing button fires one per bounce, so don't count inside it: let the first edge start a sampling timer, and count in the timer.

## 13.11 Fault-tolerant work queue

### The concept

**Prompt and gates.** "Implement an in-process work queue. Producers submit tasks; workers take and process them. Every task must eventually be completed, or deliberately set aside. A worker failure shows up as a failure report or as silence." Reported as a two-part OpenAI screen in October 2026, with variants adding retries, a dead-letter queue and task dependencies ([PracHub](https://prachub.com/interview-questions/implement-a-fault-tolerant-work-queue-that-never-loses-tasks-when-workers-fail)). Likely gates: (1) submit/take/complete with tests; (2) a silent worker's task is retried; (3) bounded retries and a dead-letter list; (4) thread safety, or dependencies between tasks.

**The OS idea: a lease.** A **lease** is a loan with a deadline: the queue hands a task to a worker for a bounded time, and the worker must finish (or renew, by sending a **heartbeat**: "still working") before it runs out.

- **Why it exists.** A crashed worker sends nothing. The queue can't tell "dead" from "still working" by waiting for a message that will never come, so its own clock decides: past the deadline, the task is taken back and handed to someone else.
- **The catch.** A worker presumed dead may only have been slow. When it finally reports "done", the task may already belong to another worker. So every hand-out carries a fresh **token** (a number that changes each time the task is leased), and a report quoting an old token is ignored.
- **Poison tasks.** A task that crashes every worker would be retried forever. Count attempts; after a limit, move it to a **dead-letter list**, where a human looks at it.

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Ready: submit
    Ready --> Leased: take<br/>(new token, deadline)
    Leased --> Done: complete<br/>(token matches)
    Leased --> Ready: fail or expired,<br/>attempts < max
    Leased --> Dead: fail or expired,<br/>attempts == max
```

*Figure 13.7: every task is in exactly one state, and no transition drops it. A heartbeat keeps a task Leased with a later deadline; a report whose token isn't the current one changes nothing.*

**Following one example.** Worker W1 takes task 7 at time 0: token 1, deadline 30. W1 stalls. At time 31 the queue's next operation notices the lease expired and moves task 7 back to Ready. W2 takes it: token 2, deadline 61. At time 40 W1 wakes up and reports `complete(7, token 1)`. The task is leased under token 2, so the report is rejected. At time 50 W2 reports `complete(7, token 2)`: accepted, task 7 is Done.

**Key idea.**

1. **States, not a queue:** a map from task ID to {state, token, deadline, attempts}, plus a FIFO of ready IDs. The ready FIFO is only an index into that map.
2. **Expiry without scanning:** push (deadline, task, token) into a min-heap on every take and heartbeat. Before each operation, pop expired entries; skip any whose token or deadline is no longer current (it was renewed or reported).
3. **Stale reports:** `complete`, `fail` and `heartbeat` act only if the task is still leased under that exact token.
4. **Poison tasks:** count attempts on each take; on failure or expiry at the limit, move the task to the dead-letter list instead of retrying forever.
5. **Testability:** time is a parameter (a **logical clock**: just a number the caller advances), so tests can expire a lease without sleeping.

**Complexity.** Each operation is O(log n) amortized: a heap push per lease or heartbeat, and each heap entry is popped once.

### In Linux

Storage drivers face the same stale-report problem. An **NVMe** SSD (the fast flash storage in phones and laptops) receives commands, each with a **command ID**, and later posts a completion quoting that ID. If a command times out, the driver may abort and retry it, and a late or duplicate completion for the old attempt must not be taken for the live one. Linux's NVMe driver puts a 4-bit generation counter in each command ID and rejects completions whose counter doesn't match the request ([commit e7006de6c238](https://lkml.iu.edu/hypermail/linux/kernel/2109.1/01837.html)): the same idea as the lease token.

### Code and follow-ups

File: [`code/cpp/work_queue.cpp`](../code/cpp/work_queue.cpp)

```cpp
// Fault-tolerant work queue: leases, stale-report rejection, bounded retries.
// Time is a logical clock passed in by the caller, so tests control it.
#include <cassert>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class WorkQueue {
public:
    struct Lease {
        long task;   // which task
        long token;  // which attempt: a report must quote it
        std::string payload;
    };

    WorkQueue(long lease_ticks, int max_attempts)
        : lease_ticks_(lease_ticks), max_attempts_(max_attempts) {}

    long submit(std::string payload) {
        std::lock_guard<std::mutex> g(mu_);
        long id = next_task_++;
        tasks_[id] = Task{std::move(payload)};
        ready_.push_back(id);
        return id;
    }

    // Hand out the oldest ready task under a fresh lease, or nothing.
    std::optional<Lease> take(long now) {
        std::lock_guard<std::mutex> g(mu_);
        reclaim_expired(now);
        if (ready_.empty()) return std::nullopt;
        long id = ready_.front();
        ready_.pop_front();
        Task& t = tasks_[id];
        t.state = State::Leased;
        t.token = next_token_++;
        t.deadline = now + lease_ticks_;
        t.attempts++;
        deadlines_.push({t.deadline, id, t.token});
        return Lease{id, t.token, t.payload};
    }

    // A slow worker extends its lease. False if the lease is no longer its own.
    bool heartbeat(const Lease& l, long now) {
        std::lock_guard<std::mutex> g(mu_);
        reclaim_expired(now);
        Task* t = current(l);
        if (!t) return false;
        t->deadline = now + lease_ticks_;
        deadlines_.push({t->deadline, l.task, l.token});
        return true;
    }

    // False for a stale or duplicate report: the task was already re-leased or done.
    bool complete(const Lease& l, long now) {
        std::lock_guard<std::mutex> g(mu_);
        reclaim_expired(now);
        Task* t = current(l);
        if (!t) return false;
        t->state = State::Done;
        return true;
    }

    // Explicit failure: retry, or dead-letter after max_attempts.
    bool fail(const Lease& l, long now) {
        std::lock_guard<std::mutex> g(mu_);
        reclaim_expired(now);
        Task* t = current(l);
        if (!t) return false;
        retry_or_bury(l.task, *t);
        return true;
    }

    std::vector<long> dead_letters() {
        std::lock_guard<std::mutex> g(mu_);
        return dead_;
    }

    // Every task is in exactly one place: ready, leased, done or dead.
    bool all_accounted(long submitted) {
        std::lock_guard<std::mutex> g(mu_);
        return (long)tasks_.size() == submitted;
    }

    bool is_done(long id) {
        std::lock_guard<std::mutex> g(mu_);
        return tasks_.at(id).state == State::Done;
    }

private:
    enum class State { Ready, Leased, Done, Dead };
    struct Task {
        std::string payload;
        State state = State::Ready;
        long token = 0, deadline = 0;
        int attempts = 0;
    };
    struct Deadline {
        long when, task, token;
        bool operator>(const Deadline& o) const { return when > o.when; }
    };

    // The task, if this lease is still the current one.
    Task* current(const Lease& l) {
        auto it = tasks_.find(l.task);
        if (it == tasks_.end()) return nullptr;
        Task& t = it->second;
        return t.state == State::Leased && t.token == l.token ? &t : nullptr;
    }

    void retry_or_bury(long id, Task& t) {
        if (t.attempts >= max_attempts_) {
            t.state = State::Dead;
            dead_.push_back(id);
        } else {
            t.state = State::Ready;
            ready_.push_back(id);
        }
    }

    // Pop expired deadlines. Entries made stale by a heartbeat or a report are skipped.
    void reclaim_expired(long now) {
        while (!deadlines_.empty() && deadlines_.top().when <= now) {
            Deadline d = deadlines_.top();
            deadlines_.pop();
            Task& t = tasks_[d.task];
            if (t.state == State::Leased && t.token == d.token && t.deadline == d.when)
                retry_or_bury(d.task, t);   // silent worker: presume it dead
        }
    }

    std::mutex mu_;
    long lease_ticks_;
    int max_attempts_;
    long next_task_ = 1, next_token_ = 1;
    std::unordered_map<long, Task> tasks_;
    std::deque<long> ready_;
    std::priority_queue<Deadline, std::vector<Deadline>, std::greater<Deadline>> deadlines_;
    std::vector<long> dead_;
};

int main() {
    // A worker crashes (goes silent): the task is handed out again after the lease.
    {
        WorkQueue q(10, 3);
        long a = q.submit("a");
        auto l1 = q.take(0);
        assert(l1 && l1->task == a);
        assert(!q.take(5));                       // still leased
        auto l2 = q.take(10);                     // lease expired at 10
        assert(l2 && l2->task == a && l2->token != l1->token);
        assert(!q.complete(*l1, 11));             // the "dead" worker reports late: rejected
        assert(q.complete(*l2, 11));
        assert(!q.complete(*l2, 12));             // duplicate report: rejected
        assert(q.is_done(a));
    }
    // A slow worker keeps its lease with heartbeats.
    {
        WorkQueue q(10, 3);
        q.submit("slow");
        auto l = q.take(0);
        assert(q.heartbeat(*l, 8) && q.heartbeat(*l, 16));
        assert(!q.take(17));                      // deadline is now 26
        assert(q.complete(*l, 25));
    }
    // A task that always fails ends in the dead-letter list, not in a loop.
    {
        WorkQueue q(10, 3);
        long bad = q.submit("poison");
        long good = q.submit("ok");
        for (int i = 0; i < 3; i++) {
            auto l = q.take(i);
            if (l->task == good) { assert(q.complete(*l, i)); l = q.take(i); }
            assert(l->task == bad && q.fail(*l, i));
        }
        assert(!q.take(5));
        assert(q.dead_letters() == std::vector<long>{bad});
        assert(q.is_done(good));
    }
    // Expired leases also count as attempts.
    {
        WorkQueue q(1, 2);
        long t = q.submit("hang");
        q.take(0);
        q.take(1);                                // attempt 2 after the first lease expired
        assert(!q.take(2));                       // second lease expired: dead, not ready
        assert(q.dead_letters() == std::vector<long>{t});
    }
    // Threads: every task completes exactly once even when some workers "crash".
    {
        WorkQueue q(50, 1000);
        const long n = 200;
        for (long i = 0; i < n; i++) q.submit(std::to_string(i));
        std::mutex clock_mu;
        long clock = 0, completed = 0;
        auto tick = [&] { std::lock_guard<std::mutex> g(clock_mu); return ++clock; };
        std::vector<std::thread> workers;
        for (int w = 0; w < 4; w++) {
            workers.emplace_back([&, w] {
                for (int iter = 0; iter < 100000; iter++) {
                    auto l = q.take(tick());
                    if (!l) {
                        std::lock_guard<std::mutex> g(clock_mu);
                        if (completed == n) return;
                        continue;
                    }
                    if (w == 0 && l->task % 7 == 0) continue;   // worker 0 drops these: a crash
                    if (q.complete(*l, tick())) {
                        std::lock_guard<std::mutex> g(clock_mu);
                        completed++;
                    }
                }
            });
        }
        for (auto& t : workers) t.join();
        assert(completed == n && q.all_accounted(n));
        for (long i = 1; i <= n; i++) assert(q.is_done(i));
    }
    return 0;
}
```

- **Delivery guarantee:** this is **at-least-once**: every task runs, but some may run twice. A worker that finished but whose report was rejected did the work, and so did its replacement. Tasks must be **idempotent** (safe to repeat) or carry an idempotency key (an ID the receiving side uses to ignore duplicates) if they have side effects such as sending an email.
- **Where retries go:** to the back here, so one poison task can't starve the rest. Ask whether ordering matters.
- **Surviving a restart:** append every state change to a log on disk and replay it on start (the write-ahead idea of Chapter 17); leased tasks come back as ready.
- **Separate processes over a network:** the token becomes a **fencing token** that the storage layer itself checks, so a worker that lost its lease can't overwrite the new holder's result (section 15.1).
- **Dependencies:** keep a count of unfinished prerequisites per task; it enters Ready at zero (the spreadsheet's graph, section 13.4).

## Self-test

1. What is a gate, and what's the reported bar for passing a gated round?
   <details><summary>Answer</summary>A requirement added once the previous version works; a problem has about four. Clearing roughly two with clean, tested code is the reported bar.</details>
2. In the time-based store, how does `get(k, t)` find the right value, and what's the edge case?
   <details><summary>Answer</summary><code>upper_bound(t)</code> gives the first entry after <code>t</code>; step back one. If that iterator is <code>begin()</code>, nothing was set at or before <code>t</code>.</details>
3. Why does length-prefixing need no escaping, and what must the reader still check?
   <details><summary>Answer</summary>The reader knows how many bytes to take before it reads them, so it never scans the payload for a delimiter. It must still check each length is all digits, doesn't overflow, and fits in the remaining bytes.</details>
4. Why skip empty rows inside `next()` rather than right after returning an element?
   <details><summary>Answer</summary>Then every state is valid, including one past the end of a row, and restoring it replays exactly the same suffix.</details>
5. How do you detect a spreadsheet cycle in time linear in the affected cells, and why recompute in topological order?
   <details><summary>Answer</summary>Compute the cell's downstream set (needed for the recompute anyway); a new reference inside it is a cycle. Topological order makes a cell that reads two changed cells wait for both, so it never uses a stale input.</details>
6. Why spend the soonest-expiring credits first, and what's the cost per operation?
   <details><summary>Answer</summary>They're about to vanish, so spending them loses the customer the least. O(log n) amortized with a min-heap on expiry.</details>
7. Give a link table that makes a naive "seen set" symlink resolver loop forever.
   <details><summary>Answer</summary><code>/a → /a/b</code>. The path grows each time and never repeats, so you also need a hop limit (Linux: 40, then <code>ELOOP</code>).</details>
8. What's the crawler's termination condition, and what goes wrong with simpler ones?
   <details><summary>Answer</summary>Queue empty AND no worker fetching. Waiting only for "not empty" deadlocks at the end; exiting on "empty" stops while an in-flight fetch could still add URLs.</details>
9. In the node count, what breaks if a message is lost, and how do you fix it?
   <details><summary>Answer</summary><code>pending</code> never reaches zero, so the root hangs. Add request IDs, per-child timeouts and retries, and dedupe replies per request ID.</details>
10. Why is `/0` special in the CIDR check, and what limits each block when covering a range?
    <details><summary>Answer</summary>The mask would be <code>~0u &lt;&lt; 32</code>, undefined behaviour in C; use a mask of 0. Each block is limited by the start's alignment (its lowest set bit) and by how much of the range is left.</details>
11. Why does a button need debouncing, and where should the counting happen?
    <details><summary>Answer</summary>The contacts bounce for a few milliseconds, so one press looks like several. Sample on a timer and accept a level after N agreeing samples; the edge interrupt only starts the timer.</details>
12. In the work queue, a worker is presumed dead, its task is re-leased, and then the first worker reports "done". What happens, and why?
    <details><summary>Answer</summary>The report is rejected: it quotes the old lease's token, and the task is now leased under a new one. Without tokens, the late report would mark the task done while the new holder is still working, or be counted twice.</details>
13. Why is the work queue at-least-once, and what does that demand of tasks?
    <details><summary>Answer</summary>A worker can finish and then lose its lease before reporting, so the task runs again. Tasks with side effects must be idempotent or carry an idempotency key.</details>
14. When is a worker pool truly drained, and where does an OS need that test?
    <details><summary>Answer</summary>When the queue is empty and no worker is running a job, because a running job can queue more. Shutting down an I/O thread pool, or flushing a kernel workqueue before freeing what its work items touch.</details>
