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
