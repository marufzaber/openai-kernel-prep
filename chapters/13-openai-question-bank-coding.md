# Chapter 13: OpenAI question bank: coding

**Part 3** (Chapters 13–15) collects questions candidates report from OpenAI interviews, with solutions. The coding questions are not LeetCode puzzles. They ask you to build a small stateful component and then extend it two or three times in the same hour.

Two cautions. These reports come from prep sites that aggregate candidate accounts, mostly for general software roles, and prompts rotate. Nothing here is confirmed for the Consumer Devices team, so learn the shapes, not the answers.

| Question | Reported in | Solution |
| --- | --- | --- |
| Time-based or versioned key-value store, thread-safe | [Hello Interview](https://www.hellointerview.com/blog/openai-coding-questions), [Linkjob](https://www.linkjob.ai/interview-questions/openai-coding-interview/) | 13.1 |
| Serialize a key-value store; persist it to disk | Hello Interview, Linkjob | 13.2 |
| Resumable iterator with get and set state; 2D; multi-file | Hello Interview, Linkjob | 13.3 |
| Spreadsheet with formulas and cycle detection | Hello Interview, [Aced](https://www.aced.io/guides/openai-software-engineer-interview), Linkjob | 13.4 |
| GPU credits that expire | Aced, Linkjob | 13.5 |
| `cd` with `..`, `~` and symbolic links | Hello Interview, Linkjob | 13.6 |
| In-memory database with where and order-by | Hello Interview, Linkjob | 13.7 |
| Multithreaded web crawler | Hello Interview | 13.8 |
| Count nodes in a tree of machines | Linkjob | 13.9 |
| LRU or LFU cache | Glassdoor reports | 11.2 |
| Bounded blocking queue; malloc and free | [Dataford](https://dataford.io/interview-guides/openai/embedded-engineer) (embedded roles) | 11.5, 11.6 |
| Reverse bits; IPv4 in a CIDR range; button debounce | Dataford (embedded roles) | 13.10 |

Solutions 13.1–13.9 are in C++17, because these problems are string- and map-heavy. Ask the recruiter which languages the team accepts. Every program below is complete, and I compiled and ran each one with its tests.

## 13.1 Time-based key-value store

**Prompt.** `set(key, value, timestamp)` and `get(key, timestamp)`, which returns the value that was current at that time. Follow-ups: make it thread-safe and compare locking strategies; use real clock time; handle a `get` for a future timestamp.

**Approach.** Keep a sorted map of timestamp to value per key. `get` finds the first entry after the timestamp and steps back one.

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

**Discussion.**

- Both operations are O(log n) per key. If timestamps always increase, a vector with binary search appends in O(1) and is friendlier to the cache.
- **Locking ladder:** one mutex, then a reader-writer lock (shown), then one lock per key or per hash shard so writers to different keys don't contend. Be ready to say when each is worth its complexity: only measure-driven.
- **Real timestamps:** inject the clock as a parameter or interface so tests control time. To keep timestamps strictly increasing, store `max(now, last + 1)`.
- **Future timestamp:** `get(k, 20)` asked at time 10 returns today's latest. If a value is set at 15, the same call later returns it. That falls out of this design as long as results aren't cached.

## 13.2 Serialize a key-value store

**Prompt.** Write `serialize` and `deserialize` for a string-to-string map whose keys and values may contain any characters, including your delimiter and newlines, without a library such as JSON. Follow-up: persist it to disk.

**Approach.** Length-prefix every string: `<length>:<bytes>`. Nothing needs escaping, because the reader never searches the payload for a delimiter.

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

**Discussion.**

- This is the same idea as Redis's wire protocol and most binary formats: length first, then bytes.
- Treat the input as untrusted. The length is bounds-checked before use, and the overflow check stops a huge number from wrapping around.
- **Persisting safely:** write to a temporary file, `fsync` it, `rename` it over the old file, then `fsync` the directory. A crash leaves either the old file or the new one, never half of each.
- **Fixed-size shards** (a reported variant): cut the byte stream into files of N bytes and let records span files. A small manifest lists the shards in order. The length prefix makes it possible to resume reading mid-stream.
- Add a version byte and a checksum if the format will outlive the code that wrote it.

## 13.3 Resumable iterator

**Prompt.** Implement an iterator with `get_state()` and `set_state()`, so a caller can checkpoint and later resume from that point. Then extend it: a list of lists, a chain of files, an asynchronous version.

**Approach.** The state is whatever is enough to find the next element: an index for a list, a (row, column) pair for a 2D list. The reported advice is to write the tests first.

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

**Discussion.**

- The reported interface has no `has_next()`. Exhaustion is signalled by the return value (or by `StopIteration` in Python).
- The trap in the 2D and multi-file versions is empty inner containers. Skip them inside `next()`, in one loop, and the saved state stays valid whether it was taken before or after the skip.
- **Multi-file:** the state is (file index, position inside that file's iterator). It's the 2D iterator with rows that are opened lazily. Make the inner state opaque, so the outer iterator doesn't care what kind of iterator is inside.
- **Async:** `next()` becomes awaitable, and the iterator can prefetch the next file while the caller consumes the current one. The state must describe only what the caller has consumed, not what was prefetched.
- State should be a plain value that can be serialized, so a job can resume after a restart.

## 13.4 Spreadsheet with formulas

**Prompt.** Implement `set_cell` and `get_cell`. A cell holds a number or a formula that adds other cells, such as `=A1+B2`. Part 1: compute on read. Part 2: make reads O(1) by updating dependents on write. Detect circular references.

**Approach.** It's a dependency graph. Store two edge maps: what each cell reads, and who reads each cell. On `set`, first check that the new references can't reach the cell itself. Then recompute the cell and everything downstream in topological order.

File: [`code/cpp/spreadsheet.cpp`](../code/cpp/spreadsheet.cpp)

```cpp
// Spreadsheet: a cell holds a number or a formula such as "=A1+B2+3".
// get() is O(1). set() recomputes dependents in topological order and rejects cycles.
#include <cassert>
#include <cctype>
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
        if (reaches(new_refs, cell))                         // would cell depend on itself?
            throw std::invalid_argument("cycle");

        // Nothing has been modified until this point, so a rejected set() leaves no trace.
        for (const auto& r : refs_[cell]) users_[r].erase(cell);
        for (const auto& r : new_refs) users_[r].insert(cell);
        refs_[cell] = new_refs;
        constant_[cell] = constant;

        for (const auto& c : topo_from(cell)) {              // cell first, then its dependents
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

    // Can `target` be reached from any of `starts` by following references?
    bool reaches(const std::vector<std::string>& starts, const std::string& target) const {
        std::unordered_set<std::string> seen;
        std::vector<std::string> stack(starts);
        while (!stack.empty()) {
            std::string c = stack.back();
            stack.pop_back();
            if (c == target) return true;
            if (!seen.insert(c).second) continue;
            auto it = refs_.find(c);
            if (it != refs_.end()) stack.insert(stack.end(), it->second.begin(), it->second.end());
        }
        return false;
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
}
```

**Discussion.**

- **Why topological order:** a cell that reads two changed cells must be recomputed after both. A plain depth-first walk could compute it early with a stale input. Reversed post-order gives the right order.
- **Cycle check before mutation:** the check walks the existing reference graph from the proposed references. Doing it first means a rejected write needs no undo.
- **Costs:** `get` is O(1). `set` is linear in the number of affected cells and their edges.
- **Part 1 version:** store only the formulas and evaluate recursively on `get`, with a "visiting" set to catch cycles. It's simpler, and it's the right first answer before optimizing.
- **Follow-ups:** other operators and parentheses (swap the parser for a small recursive-descent one); ranges like `SUM(A1:A9)`; batching many writes before one recompute.

## 13.5 GPU credits that expire

**Prompt.** Track credits for a customer. `add` grants an amount at a time, with an expiry. `cost` at a time deducts an amount if enough unexpired credit exists and otherwise fails. Credits expire automatically.

**Approach.** Keep grants in a min-heap ordered by expiry. Before any operation, drop grants that have expired. Spend from the grant that expires soonest, since that loses the customer the least.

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
        if (amount > balance_) return false;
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
}
```

**Discussion.**

- Each grant enters and leaves the heap a bounded number of times, so operations are O(log n) amortized.
- This version assumes calls arrive in time order. Ask whether that holds.
- **Out-of-order events** (a reported twist): keep every event in a list sorted by timestamp, and answer a query by replaying events up to that time. It's O(n) per query; add periodic snapshots if queries are frequent.
- **Ask which credits are spent first.** Soonest-to-expire favours the customer. Oldest-granted is the other common rule, and it changes only the heap's ordering key.
- **Many customers:** a map from customer to `Credits`, with a lock per customer.
- Use integers for money-like values. Never floating point.

## 13.6 `cd` with symbolic links

**Prompt.** Implement `cd(current, target)` and return the new absolute path. Handle `.`, `..`, absolute targets and repeated slashes; going above `/` is an error. Part 2: `~` means the home directory. Part 3: a table of symbolic links. The longest matching link wins, links chain, and a cycle is an error.

**Approach.** Three small functions: join, normalize with a stack, then resolve links by repeatedly replacing the longest linked prefix until none applies.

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
    for (;;) {
        if (!seen.insert(path).second) return std::nullopt;  // same path twice: a cycle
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
}
```

**Discussion.**

- **Normalize** is a stack: push names, pop on `..`, ignore `.` and empty parts.
- **Cycle detection:** resolution is deterministic, so seeing the same path twice means it will loop forever.
- **Clarify the semantics.** This follows the reported examples, which apply links to the already-normalized path. A real kernel resolves links one component at a time during the walk, so `..` after a symlink means the parent of the link's target. It also caps the number of links followed (Linux returns `ELOOP` after 40) instead of detecting cycles exactly. Saying this unprompted is a good signal for an OS role.
- **Faster prefix matching:** a trie keyed by path component finds the longest linked prefix in one walk.

## 13.7 In-memory database

**Prompt.** Tables are created from column names. Support insert and `select(table, where, order_by)`. Multiple conditions are ANDed, with `=`, `<` and `>`. Then sort by one column, then by several. No SQL parsing. Each new requirement must not break the earlier API.

**Approach.** Rows are maps from column to value. `select` filters with all conditions, then does a stable sort with a comparator that walks the order-by list.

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

**Discussion.**

- The interviewer is watching API evolution: default arguments (or an options struct) let part 1's calls keep compiling in part 4.
- A stable sort plus a comparator over the key list handles any number of sort columns in one pass.
- **Follow-ups:** a hash index per column for equality and a sorted index for ranges; OR conditions (a small expression tree); string and typed columns (a variant); validating column names at insert.

## 13.8 Multithreaded web crawler

**Prompt.** Crawl from a seed URL with several threads. Fetch each URL at most once, survive failed fetches, and stop cleanly when there's nothing left. Likely follow-up: rate limiting.

**Approach.** A shared queue and a visited set under one mutex. The hard part is termination: the crawl is finished only when the queue is empty **and** no worker is still fetching, because a worker in flight may add more URLs.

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

**Discussion.**

- **Dedupe at enqueue time.** Marking a URL as seen when it's queued, not when it's fetched, stops two workers from queuing the same link.
- **Don't hold the lock during I/O.** The fetch is the slow part; holding the mutex across it would make the crawler single-threaded.
- **The termination predicate** is the piece people get wrong. Waiting only for "queue not empty" deadlocks at the end. Exiting on "queue empty" alone stops early.
- **Rate limiting:** one token bucket per host (section 11.4), checked before each fetch.
- **More follow-ups:** bound the queue for backpressure; normalize URLs before dedupe; stay on one domain; retry with backoff; persist the visited set so a crash can resume.

## 13.9 Count the nodes in a tree of machines

**Prompt.** Each node in a tree is a machine that can only message its parent and children, through an asynchronous `send`. Implement `receive` so the root can learn how many machines exist.

**Approach.** A request travels down; answers are summed on the way up. A node remembers how many children haven't replied and forwards its subtotal when that reaches zero. A leaf answers 1 immediately.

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

**Discussion.**

- The algorithm is correct for any delivery order, because each node only acts on a count of replies, not on their sequence. The test scrambles delivery to show it.
- **Message count:** two per edge, so 2(n − 1) in total.
- **The real question is failure.** A lost message or dead child leaves `pending` above zero forever. Add a request ID, a timeout per child, and retries. Make handling idempotent by remembering which children have answered for that request ID, so a duplicate reply isn't counted twice.
- If a child never answers, the parent reports a partial count flagged as incomplete, which is better than hanging.
- Concurrent count requests need their state keyed by request ID instead of stored in single fields.

## 13.10 Bit and address utilities (C)

Three short questions reported for OpenAI embedded roles: reverse the bits of a 32-bit integer, test whether an IPv4 address falls in a CIDR range, and debounce a button.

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

	for (unsigned i = 0; i < sizeof(noisy) / sizeof(noisy[0]); i++)
		assert(debounce_sample(&d, noisy[i], 3) == want[i]);
	puts("bits ok");
	return 0;
}
```

**Discussion.**

- **Reverse bits:** the loop version shifts one bit at a time, 32 iterations. The swap version is five constant steps. On Arm there's a single instruction for it (`RBIT`), and a byte-indexed lookup table is the classic speed-for-memory trade. Mention all three.
- **CIDR:** build the mask from the prefix length, then compare the masked values. The `/0` case is the trap, because shifting a 32-bit value by 32 is undefined behaviour in C.
- **Debounce:** a mechanical switch bounces for a few milliseconds. Sample it on a timer, for example every 5 ms, and accept a change only after several consecutive samples agree. Don't debounce inside the edge interrupt itself; let the interrupt start the sampling timer.
