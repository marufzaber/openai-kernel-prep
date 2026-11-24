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
