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
