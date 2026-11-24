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
