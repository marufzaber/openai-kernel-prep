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
