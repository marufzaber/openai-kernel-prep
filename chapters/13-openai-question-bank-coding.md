# Chapter 13: OpenAI question bank: coding

> **Why it matters:** OpenAI's coding rounds aren't LeetCode puzzles. You build one small stateful component and extend it through several gates in the same hour. These ten problems are the ones candidates report again and again ([Hello Interview](https://www.hellointerview.com/blog/openai-coding-questions), [Aced](https://www.aced.io/guides/openai-software-engineer-interview), [Linkjob](https://www.linkjob.ai/interview-questions/openai-coding-interview/)). The reports come mostly from general software loops, so learn the shapes, not the answers.

## At a glance

**How a gated round works, and how to play it:**

- One problem grows through about **four gates**; clearing roughly **two** is reported as the pass bar. The round is mostly typing, so a working gate 1 early beats an elegant design late.
- Before coding, ask: sizes, time ordering, thread safety, what "invalid input" means. Each answer is a gate you've seen coming.
- Choose an API that can grow: default arguments or an options struct, so gate 1's calls still compile at gate 4.
- Write the tests as you go (the empty case, one element, the edge the prompt hints at). Interviewers grade "good test coverage".
- After each gate, say the complexity and the failure behaviour, unprompted.

**The problems, the OS idea behind each (in brackets), and the trick to remember:**

- **13.1 Time-based KV store** (versioned data, like snapshots): per key, a sorted map from timestamp to value. `get(k, t)` is `upper_bound(t)`, then step back one.
- **13.2 Serialize a KV store** (parsing input across a trust boundary): length-prefix every string (`3:abc`). Nothing needs escaping; bounds-check every length, because the input is untrusted.
- **13.3 Resumable iterator** (a cursor that survives between calls, like reading a directory in chunks): the state is exactly what's needed to find the next element, e.g. `(row, column)`. Skip empty rows inside `next()`, so any saved state stays valid.
- **13.4 Spreadsheet** (dependency ordering, like an init system starting services): a dependency graph. To set a cell, collect the cell and everything downstream of it; if a new reference is in that set, it's a cycle. Otherwise recompute that set in topological order.
- **13.5 Expiring GPU credits** (resource quotas and deadline-ordered timers): a min-heap by expiry. Expire lazily before each call; spend from the soonest-expiring grant.
- **13.6 `cd` with symlinks** (path name resolution): normalize with a stack, then replace the longest linked prefix again and again. Stop on a repeated path or after 40 links.
- **13.7 In-memory database** (an interface that grows without breaking old callers): filter with all conditions, then one `stable_sort` with a comparator that walks the order-by list.
- **13.8 Multithreaded crawler** (a worker pool and knowing when it's drained): a queue and a visited set under one mutex. Finished = queue empty **and** no worker mid-fetch.
- **13.9 Count nodes in a tree of machines** (aggregating up a tree): the request goes down, sums come up. Each node counts the replies it's still waiting for.
- **13.10 Bits and addresses (C)** (register fields, network masks, noisy inputs): reverse bits with five mask-and-swap steps; CIDR is `(ip & mask) == (net & mask)` with `/0` special-cased.
- **Dependency version check:** the eighth problem on the 2026 list of recurring questions; it's in section 16.5.

Solutions 13.1–13.9 are C++17, because these problems are string- and map-heavy. Ask the recruiter which languages the team accepts. The LRU cache, bounded blocking queue and malloc questions are in Chapter 11.

## 13.1 Time-based key-value store

**Prompt and gates.** (1) `set(key, value, timestamp)` and `get(key, timestamp)`, which returns the value that was current at that time; (2) make it thread-safe and compare locking strategies; (3) use real clock time; (4) handle a `get` for a future timestamp.

**The OS idea.** Answering "what was the value at time *t*?" is **versioning**: keep old values instead of overwriting them. Databases (multi-version concurrency control) and filesystems with snapshots (Btrfs, APFS, ZFS) do this so readers see a consistent past state while writers move on. The locking follow-up is the classic OS ladder: one lock, then a reader-writer lock, then one lock per hash bucket, which is how kernels keep big hash tables scalable.

**Key idea.** Keep, per key, a map from timestamp to value that's sorted by timestamp. The value current at time `t` is the last entry at or before `t`. `upper_bound(t)` finds the first entry strictly after `t`; step back one.

```text
"k" -> std::map { 10: "v10", 15: "v15", 20: "v20" }

get("k", 17): upper_bound(17) -> 20, step back -> 15  => "v15"
get("k", 5):  upper_bound(5)  -> 10 == begin()        => nothing at or before 5
```

*The step back from `begin()` is the edge case: there's no earlier entry, so return nothing.*

**Complexity.** `set` and `get` are O(log n) in the number of versions of that key. If timestamps always increase, a vector with binary search appends in O(1) and is friendlier to the cache.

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

**Follow-ups.**

- **Locking ladder:** one mutex; then a reader-writer lock (shown), so many `get`s run at once; then one lock per hash shard, so writers to different keys don't contend. Say you'd move up a step only when measurements show contention.
- **Real timestamps:** inject the clock so tests control time. To keep timestamps strictly increasing, store `max(now, last + 1)`.
- **Future timestamp:** `get(k, 20)` asked at time 10 returns today's latest. If a value is set at 15, the same call later returns it. That falls out of this design as long as results aren't cached.

## 13.2 Serialize a key-value store

**Prompt and gates.** (1) `serialize` and `deserialize` for a string-to-string map whose keys and values may contain *any* bytes, including your delimiter and newlines, without a library such as JSON; (2) reject malformed input; (3) persist it to disk safely; (4) split it into fixed-size files.

**The OS idea.** Every OS boundary is a parser for bytes someone else wrote: system-call structs, network packets, file formats, messages between processes. The rule is the same everywhere: the reader must not trust the writer. Length-prefixed fields are how binary protocols avoid escaping; Linux's netlink sockets, for example, carry type-length-value attributes.

**Key idea.** Write each string as `<length>:<bytes>`. The reader takes the length, then copies exactly that many bytes, so it never searches the payload for a delimiter, and nothing needs escaping.

```text
{"ab": "c", "x:y": ""}   ->   2:ab1:c3:x:y0:
                              key  val key  val
```

*The colon inside `x:y` is harmless: the reader already knows it needs 3 bytes.*

**Treat the input as untrusted.** Check that each length is all digits, that it can't overflow while you parse it, and that it fits in the bytes that remain. A truncated or hostile file must raise an error, never read out of bounds. Your VMM's device emulation has the same problem: it parses virtqueue descriptors the guest wrote and can't trust.

**Complexity.** Both directions are O(total bytes).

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

**Follow-ups.**

- **Persisting safely:** write a temporary file, `fsync` it, `rename` it over the old file, then `fsync` the directory. A crash leaves either the old file or the new one, never half of each (section 16.3 and Chapter 17 explain why each step is needed).
- **Fixed-size shards:** cut the byte stream into files of N bytes and let records span files. A small manifest lists the shards in order.
- **Versioning:** add a version byte and a checksum if the format will outlive the code that wrote it.

## 13.3 Resumable iterator

**Prompt and gates.** (1) An iterator with `next()`, `get_state()` and `set_state()`, so a caller can checkpoint and later resume; (2) over a list of lists; (3) over a chain of files; (4) asynchronous. The reported advice is to write the tests first.

**The OS idea.** An OS often hands out a **cursor** that must stay valid between calls: reading a large directory in chunks (`readdir`/`getdents` return a position you continue from), or a `/proc` file read a page at a time. The cursor must describe what the caller has consumed, in a form that still works if nothing else is remembered. In Linux, `/proc` files are written as `seq_file` iterators (start, next, show, stop, resumed from a position) for exactly this reason.

**Key idea.** The state is the smallest value that lets you find the next element: an index for a list, a `(row, column)` pair for a 2D list. The trap is empty inner lists. Skip them **inside `next()`**, in one loop, and then every state you hand out is valid, including one that points just past the end of a row.

![Figure 13.1: Iterator2D state while walking rows with empty rows in between](../figures/fig-13-1-iterator-state.svg)

*Figure 13.1: the state `(1, 2)` points past the end of row 1. That's fine, because `next()` does the skipping, so restoring it replays exactly the same suffix.*

**Complexity.** `next()` is O(1) amortized: each empty row is skipped once. State is O(1).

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

**Follow-ups.**

- **The test that matters:** from every position, save the state, drain, restore, and check that you get the same suffix. The listing does this.
- **No `has_next()`:** the reported interface signals exhaustion through the return value (or `StopIteration` in Python).
- **Multi-file:** the state is (file index, the inner iterator's state). Keep the inner state opaque, so the outer iterator doesn't care what kind of iterator is inside.
- **Async:** `next()` becomes awaitable and can prefetch the next file. The state must describe only what the caller has *consumed*, not what was prefetched. It's the same rule as any acknowledged protocol: resume from what was acknowledged, not from what was in flight.
- **Lifetime:** these iterators hold a reference to the container. Built from a temporary, they dangle; say so.

## 13.4 Spreadsheet with formulas

**Prompt and gates.** (1) `set_cell` and `get_cell`, where a cell holds a number or a formula such as `=A1+B2`, computed on read; (2) make reads O(1) by updating dependents on write; (3) reject circular references; (4) more operators or ranges.

**The OS idea.** Anything that must happen "after the things it depends on" is a **dependency graph** processed in **topological order**: an init system starting services (systemd's `After=` and `Requires=`), `make` rebuilding targets, and drivers suspending before the devices they depend on and resuming after them (Linux "device links"). A cycle is a configuration error that must be reported, not looped on.

**Key idea.** The cells form a **dependency graph**: an edge `A1 → A3` means "A3 reads A1". Keep the edges both ways: what each cell reads (`refs_`) and who reads each cell (`users_`). On `set(cell)`:

1. Collect `cell` and everything downstream of it (everything that reads it, directly or indirectly), in **topological order**: each cell after everything it reads.
2. If one of the new references is in that set, it already depends on `cell`, so the write would close a cycle. Reject it before changing anything.
3. Otherwise swap in the new edges and recompute the set in order.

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

**Why topological order:** a cell that reads two changed cells must be recomputed after both. A plain depth-first walk could compute it early, from a stale input. Reversed post-order of a depth-first search is a topological order.

**Check downstream, not upstream.** The obvious cycle check walks from the new references through everything they read, looking for the cell. It's correct, but it costs the size of the whole upstream graph, even when the write affects one cell, so building a 10,000-cell chain becomes quadratic (about 3 minutes under AddressSanitizer). The downstream set is needed for the recompute anyway, so checking against it is free.

**Complexity.** `get` is O(1). `set` is linear in the number of affected cells and their edges.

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

**Follow-ups.**

- **Gate 1 version:** store only the formulas and evaluate recursively on `get`, with a "visiting" set to catch cycles. It's simpler and the right first answer.
- **Recursion depth:** `topo_from` recurses once per cell in a chain. Under AddressSanitizer, a chain of about 30,000 cells overflows an 8 MB stack. In production, use an explicit stack or Kahn's algorithm.
- **Operators, parentheses, ranges:** swap the parser for a small recursive-descent one; `SUM(A1:A9)` expands to a list of references.
- **Batching:** apply many writes, then recompute the union of their downstream sets once.

## 13.5 GPU credits that expire

**Prompt and gates.** (1) `add(time, amount, expires)` grants credits for a customer, and `cost(time, amount)` deducts them if enough unexpired credit exists, all or nothing; (2) credits expire automatically; (3) events arrive out of order; (4) many customers.

**The OS idea.** Two classic OS mechanisms in one problem: **resource accounting** (a balance that grants raise and use lowers, like a CPU-time quota that refills each period) and **deadline-ordered timers** (always act on whatever expires soonest, so keep them in a priority queue). Linux keeps its high-resolution timers in a sorted tree for the same reason a min-heap works here.

**Key idea.** Keep the grants in a **min-heap ordered by expiry**, plus a running balance. Before any operation, pop the grants that have expired and subtract what was left in them. To spend, take from the grant that expires soonest: credit that's about to vanish is the cheapest to use, so this choice loses the customer the least.

![Figure 13.3: spending from the grant that expires soonest](../figures/fig-13-3-credits-timeline.svg)

*Figure 13.3: grant B expires first, so the heap puts it on top and spends it first. Using A first would waste B's 4 credits at time 40.*

**Edge cases.** A negative `cost` is refused: it would mint credit with no grant behind it, and a later `cost` would pop from an empty heap. A grant with `expires <= now` is ignored.

**Complexity.** Each grant is pushed once when it's added, and popped for good once, when it's spent or it expires. A `cost` call also puts back at most one partly used grant. So each operation is O(log n) amortized.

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

**Follow-ups.**

- **Time order:** this version assumes calls arrive in time order. Ask whether that holds. If events can arrive out of order (a reported twist), keep every event sorted by time and answer a query by replaying up to that time, O(n) per query; add periodic snapshots if queries are frequent.
- **Which credits are spent first?** Soonest-to-expire favours the customer. Oldest-granted is the other common rule; it changes only the heap's key.
- **Many customers:** a map from customer to `Credits`, with a lock per customer.
- **Money:** use integers for money-like values, never floating point.

## 13.6 `cd` with symbolic links

**Prompt and gates.** (1) `cd(current, target)` returns the new absolute path, handling `.`, `..`, absolute targets and repeated slashes, with going above `/` an error; (2) `~` means the home directory; (3) a table of symbolic links, where the longest matching link wins and links chain; (4) a link cycle is an error.

**The OS idea.** **Path name resolution**: turning `/a/b/../c` into one file. The OS walks one component at a time, handles `.` and `..`, and follows symbolic links, with a hop limit so a link cycle can't hang the kernel. This problem is a simplified version of that walk.

**Key idea.** Three small functions:

1. **Join:** an absolute target replaces the current directory; `~` becomes home; otherwise append the target to the current directory.
2. **Normalize** with a stack: split on `/`, skip empty parts and `.`, pop on `..` (error if the stack is empty), push anything else.
3. **Resolve links:** find the longest prefix of the path (whole path first, then each parent) that's in the link table, replace it with the link's target, normalize, and repeat until no link applies.

```mermaid
flowchart TD
    S["cd('/foo/bar', 'baz')"] --> J["join: /foo/bar/baz"]
    J --> N["normalize: /foo/bar/baz"]
    N --> L1["longest link: /foo/bar → /abc<br/>path = /abc/baz"]
    L1 --> L2["longest link: /abc → /bcd<br/>path = /bcd/baz"]
    L2 --> L3["longest link: /bcd/baz → /xyz<br/>path = /xyz"]
    L3 --> R["no link applies: return /xyz"]
```

*Figure 13.4: each step replaces the longest linked prefix and keeps the rest of the path. The loop stops when nothing matches, when a path repeats (a cycle), or after 40 links.*

**Two ways it can loop forever.** A cycle (`/a → /b`, `/b → /a`) repeats a path, so a `seen` set catches it. A link that grows the path (`/a → /a/b`) never repeats a path, so the loop also stops after 40 links, as Linux does: it returns `ELOOP` (the "too many symbolic links" error) after 40.

**Complexity.** Each resolution step tries O(depth) prefixes, each a map lookup on a string of length O(L). At most 40 steps.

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

**Follow-ups.**

- **Clarify the semantics.** This follows the reported examples, which apply links to the already-normalized path. A real kernel resolves links one component at a time as it walks the path, so `..` after a symlink means the parent of the link's *target*. Saying this unprompted is a good signal for an OS role.
- **Relative link targets:** this version treats every target as absolute. A real relative target is resolved from the link's directory.
- **Faster prefix matching:** a trie keyed by path component finds the longest linked prefix in one walk.

## 13.7 In-memory database

**Prompt and gates.** (1) Create a table from column names and insert rows; (2) `select` with conditions, ANDed together, using `=`, `<` and `>`; (3) order by one column; (4) order by several columns, each ascending or descending. No SQL parsing, and each new gate must not break the earlier calls.

**The OS idea.** The graded skill is **interface evolution**: each gate adds capability without breaking earlier callers. OS interfaces live by this rule: new system calls ship with a flags argument or a size-versioned struct (`openat2()`'s `struct open_how`) so they can grow later without changing what old calls mean (section 3.4). The filtering and sorting themselves are ordinary code.

**Key idea.** A row is a map from column to value. `select` keeps the rows that pass every condition, then does one **stable sort** with a comparator that walks the order-by list: compare on the first column, and if equal, move to the next. Stability keeps insertion order among rows that tie on every key.

```text
order_by = [score desc, age asc]
  compare(a, b):  a.score != b.score ? a.score > b.score
                : a.age   != b.age   ? a.age   < b.age
                : false   (equal: stable_sort keeps insertion order)
```

**Complexity.** O(n · c) to filter n rows with c conditions, then O(m log m · k) to sort the m matches on k keys.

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

**Follow-ups.**

- **API evolution** is what the interviewer watches: default arguments (or an options struct) let gate 1's calls keep compiling at gate 4.
- **Indexes:** a hash index per column for equality and a sorted index for ranges.
- **OR conditions:** a small expression tree.
- **Types and validation:** string and typed columns (a variant), and validating column names at insert. Here, ordering by a column a row lacks throws, while a condition on it simply doesn't match.

## 13.8 Multithreaded web crawler

**Prompt and gates.** (1) Crawl from a seed URL; (2) with several threads; (3) fetch each URL at most once and survive failed fetches; (4) stop cleanly when there's nothing left, then rate-limit.

**The OS idea.** A **worker pool** pulling from a shared queue, and **drain detection**: the pool is idle only when the queue is empty *and* no worker is running a job, because a running job can queue more. Every OS has this: an I/O thread pool, or Linux's workqueues, where `flush_workqueue()` (wait until every work item queued so far has finished) solves the same termination problem.

**Key idea.** A shared queue and a visited set under one mutex. Mark a URL as seen when it's **queued**, not when it's fetched, so two workers can't queue it twice. The hard part is termination: the crawl is finished only when the queue is empty **and** no worker is still fetching, because a worker in flight may add more URLs.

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

**Don't hold the lock during I/O.** The fetch is the slow part; holding the mutex across it would make the crawler single-threaded. It's the same rule as draining a VMM's I/O thread pool before a snapshot: you're done only when the queue is empty *and* nothing is in flight.

**Complexity.** O(V + E) fetches and set operations for V pages and E links; the speed-up comes from overlapping fetches.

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

**Follow-ups.**

- **Rate limiting:** one token bucket per host. Tokens refill at a fixed rate up to a burst size, and each fetch spends one or waits.
- **Backpressure:** bound the queue.
- **Correct dedupe:** normalize URLs before the visited check; stay on one domain if asked.
- **Failures:** retry with backoff; persist the visited set so a crash can resume.

## 13.9 Count the nodes in a tree of machines

**Prompt and gates.** (1) Each node is a machine that can only message its parent and children through an asynchronous `send`; implement `receive` so the root learns how many machines exist; (2) messages arrive in any order; (3) messages can be lost or nodes can die; (4) several counts at once.

**The OS idea.** **Aggregation up a tree**: ask everyone, combine answers on the way back, act when the last one arrives. Large-machine kernels use it to avoid one global counter that every CPU fights over. Linux's RCU, for example, collects "this CPU has passed a quiescent state" up a tree of nodes, so the root learns when every CPU has checked in.

**Key idea.** A "count" request travels down the tree; answers are summed on the way up. When a node gets the request, it remembers how many children haven't replied yet (`pending`) and starts its sum at 1 (itself). Each reply adds to the sum and decrements `pending`; at zero, the node replies to its parent. A leaf replies at once.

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

*Figure 13.6: replies can arrive in any order. Each node acts only on how many replies are still pending, never on their sequence.*

**Complexity.** Two messages per edge: 2(n − 1) messages and O(depth) rounds.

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

**Follow-ups.**

- **The real question is failure.** A lost message or dead child leaves `pending` above zero forever. Add a request ID, a timeout per child, and retries. Make replies idempotent by remembering which children have answered for that request ID, so a duplicate isn't counted twice.
- **Partial answers:** if a child never answers, report a partial count flagged as incomplete, which is better than hanging.
- **Concurrent counts:** key the state (`pending`, `sum`) by request ID instead of storing it in single fields.

## 13.10 Bit and address utilities (C)

**Prompt and gates.** Three short questions reported for OpenAI embedded roles: (1) reverse the bits of a 32-bit integer; (2) test whether an IPv4 address falls inside a CIDR range; (3) debounce a button.

**The OS idea.** Low-level code lives on bits: device registers pack fields into words, routing and firewall rules match addresses against masks, and input drivers must filter noisy hardware. Linux's `gpio-keys` driver, for example, has a configurable debounce interval for buttons.

**Key ideas.**

- **Reverse bits:** swap ever-larger groups: neighbouring bits, then pairs, nibbles, bytes and halves. Five mask-and-shift steps, no loop.
- **CIDR:** a range such as `192.168.0.0/16` means "the first 16 bits match". Build a mask with that many leading ones and compare the masked values.
- **Debounce:** a mechanical switch bounces for a few milliseconds. Sample it on a timer and accept a new level only after N consecutive samples agree.

```text
ip       192.168.1.77  = 11000000 10101000 00000001 01001101
net      192.168.0.0   = 11000000 10101000 00000000 00000000
mask /16               = 11111111 11111111 00000000 00000000
(ip & mask) == (net & mask)   ->  inside
```

*The `/0` mask is all zeros and matches everything. Build it as a special case, because shifting a 32-bit value by 32 is undefined behaviour in C.*

**Leading zeros.** `inet_pton()` (the standard text-to-address parser) rejects `010.0.0.1`, but the older `inet_aton()` reads it as octal: 8.0.0.1. If an allow-list check and the code that connects parse the same string differently, the check can be bypassed. This parser refuses leading zeros for that reason.

**Complexity.** All three are O(1).

File: [`code/c/bit_utils.c`](../code/c/bit_utils.c)

```c
/* Bit and address utilities often asked in embedded screens. */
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
	uint32_t ip, net, scratch;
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

	for (unsigned i = 0; i < sizeof(noisy) / sizeof(noisy[0]); i++)
		assert(debounce_sample(&d, noisy[i], 3) == want[i]);
	puts("bits ok");
	return 0;
}
```

**Follow-ups.**

- **Reverse bits, three ways:** the loop (32 iterations), the swap (5 steps), and a 256-entry byte lookup table (speed for memory). On Arm a single instruction does it (`RBIT`).
- **Debounce in an interrupt:** don't debounce inside the edge interrupt itself. Let the interrupt start the sampling timer, and do the counting there.

## Self-test

1. In the time-based store, how does `get(k, t)` find the right value, and what's the edge case?
   <details><summary>Answer</summary><code>upper_bound(t)</code> gives the first entry after <code>t</code>; step back one. If that iterator is <code>begin()</code>, nothing was set at or before <code>t</code>.</details>
2. Why does length-prefixing need no escaping?
   <details><summary>Answer</summary>The reader knows how many bytes to take before it reads them, so it never scans the payload for a delimiter.</details>
3. Why skip empty rows inside `next()` rather than right after returning an element?
   <details><summary>Answer</summary>Then every state is valid, including one past the end of a row, and restoring it replays exactly the same suffix.</details>
4. How do you detect a spreadsheet cycle in time linear in the affected cells?
   <details><summary>Answer</summary>Compute the cell's downstream set (needed for the recompute anyway). If any new reference is in it, the new reference already depends on the cell: a cycle.</details>
5. Why recompute in topological order rather than plain DFS order?
   <details><summary>Answer</summary>A cell that reads two changed cells must be computed after both; otherwise it uses a stale input.</details>
6. Why spend the soonest-expiring credits first, and what's the cost per operation?
   <details><summary>Answer</summary>They're about to vanish, so spending them loses the customer the least. O(log n) amortized with a min-heap on expiry.</details>
7. Give a link table that makes a naive "seen set" symlink resolver loop forever.
   <details><summary>Answer</summary><code>/a → /a/b</code>. The path grows each time and never repeats, so you also need a hop limit (Linux: 40, then <code>ELOOP</code>).</details>
8. What's the crawler's termination condition, and what goes wrong with simpler ones?
   <details><summary>Answer</summary>Queue empty AND no worker fetching. Waiting only for "not empty" deadlocks at the end; exiting on "empty" stops while an in-flight fetch could still add URLs.</details>
9. In the node count, what breaks if a message is lost, and how do you fix it?
   <details><summary>Answer</summary><code>pending</code> never reaches zero, so the root hangs. Add request IDs, per-child timeouts and retries, and dedupe replies per request ID.</details>
10. Why is `/0` special in the CIDR check?
    <details><summary>Answer</summary>The mask would be <code>~0u &lt;&lt; 32</code>, and shifting a 32-bit value by 32 is undefined behaviour in C. Use a mask of 0, which matches everything.</details>
11. Name two OS mechanisms that, like the spreadsheet, process a dependency graph in topological order.
    <details><summary>Answer</summary>An init system starting services after their dependencies (systemd's <code>After=</code>), and drivers suspending before the devices they depend on and resuming after them (device links in Linux). <code>make</code> is a third.</details>
12. When is a worker pool truly drained, and where does an OS need that test?
    <details><summary>Answer</summary>When the queue is empty and no worker is running a job, because a running job can queue more. Shutting down an I/O thread pool, or flushing a kernel workqueue before freeing what its work items touch.</details>
