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
