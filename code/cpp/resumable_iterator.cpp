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
