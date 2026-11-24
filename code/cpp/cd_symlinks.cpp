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
