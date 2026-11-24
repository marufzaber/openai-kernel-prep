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
