// Dependency version check: find the earliest version that supports a feature,
// using as few calls to an expensive is_supported(version) API as possible.
// Part 1: support is monotonic (once on, it stays on) -> one binary search.
// Part 2: support can turn off again between major versions, but is monotonic
//         within a major -> binary search inside each major group.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

struct Version {
    std::vector<long> parts;                    // "103.003.02" -> {103, 3, 2}
    std::string text;

    static Version parse(const std::string& s) {
        Version v{{}, s};
        size_t i = 0;
        while (true) {
            size_t j = s.find('.', i);
            std::string p = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
            if (p.empty() || p.find_first_not_of("0123456789") != std::string::npos || p.size() > 18)
                throw std::invalid_argument("bad version: " + s);
            v.parts.push_back(std::stol(p));    // numeric: "10" > "9", "003" == "3"
            if (j == std::string::npos) break;
            i = j + 1;
        }
        return v;
    }
    // Missing trailing parts count as 0, so "1.2" == "1.2.0".
    friend bool operator<(const Version& a, const Version& b) {
        size_t n = std::max(a.parts.size(), b.parts.size());
        for (size_t i = 0; i < n; i++) {
            long x = i < a.parts.size() ? a.parts[i] : 0, y = i < b.parts.size() ? b.parts[i] : 0;
            if (x != y) return x < y;
        }
        return false;
    }
};

using Oracle = std::function<bool(const std::string&)>;

std::vector<Version> sorted_versions(const std::vector<std::string>& in) {
    std::vector<Version> v;
    for (auto& s : in) v.push_back(Version::parse(s));
    std::sort(v.begin(), v.end());              // don't trust input order
    return v;
}

// First index in [lo, hi) where ok() is true, assuming false...false true...true.
static size_t first_true(size_t lo, size_t hi, const std::function<bool(size_t)>& ok) {
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ok(mid)) hi = mid; else lo = mid + 1;
    }
    return lo;
}

// Part 1. O(log n) oracle calls, O(n log n) to sort.
std::optional<std::string> earliest_monotonic(const std::vector<std::string>& in, const Oracle& sup) {
    auto v = sorted_versions(in);
    size_t i = first_true(0, v.size(), [&](size_t k) { return sup(v[k].text); });
    if (i == v.size()) return std::nullopt;
    return v[i].text;
}

// Part 2. For each major group in order: if its newest version is unsupported, the
// whole group is (monotonic inside a group), so skip it with one call; otherwise
// binary search inside it. At most G + log n calls: the loop returns at the first supported group.
std::optional<std::string> earliest_per_major(const std::vector<std::string>& in, const Oracle& sup) {
    auto v = sorted_versions(in);
    for (size_t g = 0; g < v.size();) {
        size_t end = g;
        while (end < v.size() && v[end].parts[0] == v[g].parts[0]) end++;
        if (sup(v[end - 1].text)) {
            size_t i = first_true(g, end - 1, [&](size_t k) { return sup(v[k].text); });
            return v[i].text;
        }
        g = end;
    }
    return std::nullopt;
}

int main() {
    // Parsing and comparison are numeric, not string order.
    assert(Version::parse("1.9.9") < Version::parse("1.10.0"));
    assert(Version::parse("103.003.02") < Version::parse("103.003.03"));
    assert(!(Version::parse("1.2") < Version::parse("1.2.0")) && !(Version::parse("1.2.0") < Version::parse("1.2")));
    bool threw = false;
    try { Version::parse("1..2"); } catch (const std::invalid_argument&) { threw = true; }
    assert(threw);

    // Part 1 on the reported example, given out of order.
    int calls = 0;
    std::vector<std::string> ex = {"203.003.02", "103.003.02", "103.003.03"};
    auto sup1 = [&](const std::string& s) { calls++; return !(Version::parse(s) < Version::parse("103.003.03")); };
    assert(*earliest_monotonic(ex, sup1) == "103.003.03");
    assert(!earliest_monotonic(ex, [](const std::string&) { return false; }));
    assert(!earliest_monotonic({}, sup1));

    // Part 2: the newest 103 version is unsupported, so under "monotonic within a
    // major" no 103 version is; one call skips the group and we search 203.
    std::vector<std::string> ex2 = {"103.003.01", "103.003.02", "103.003.03", "203.000.01", "203.003.02"};
    auto sup2 = [](const std::string& s) { return s == "203.000.01" || s == "203.003.02"; };
    assert(*earliest_per_major(ex2, sup2) == "203.000.01");

    // Randomized check against a linear scan, and a bound on oracle calls.
    std::mt19937 rng(5);
    for (int trial = 0; trial < 2000; trial++) {
        int majors = 1 + (int)(rng() % 6);
        std::vector<std::string> vs;
        std::vector<int> start(majors);         // index inside the group where support begins
        std::vector<int> size(majors);
        for (int m = 0; m < majors; m++) {
            size[m] = 1 + (int)(rng() % 40);
            start[m] = (int)(rng() % (size[m] + 1));       // == size -> none in this group
            for (int k = 0; k < size[m]; k++) vs.push_back(std::to_string(m + 1) + "." + std::to_string(k / 10) + "." + std::to_string(k % 10));
        }
        std::shuffle(vs.begin(), vs.end(), rng);
        auto sup = [&](const std::string& s) {
            calls++;
            Version v = Version::parse(s);
            int m = (int)v.parts[0] - 1, k = (int)(v.parts[1] * 10 + v.parts[2]);
            return k >= start[m];
        };
        std::optional<std::string> want;         // linear reference
        for (auto& v : sorted_versions(vs)) if (sup(v.text)) { want = v.text; break; }
        calls = 0;
        auto got = earliest_per_major(vs, sup);
        assert(got == want);
        int bound = majors + 7;                  // one probe per group + log2(40) < 6 inside one
        assert(calls <= bound);
        if (majors == 1) {                       // monotonic case: Part 1 must agree
            calls = 0;
            assert(earliest_monotonic(vs, sup) == want);
            assert(calls <= 7);
        }
    }

    // Scale: 200k versions, monotonic support -> about 18 calls (log2 200k).
    std::vector<std::string> big;
    for (int i = 0; i < 200000; i++) big.push_back("1." + std::to_string(i / 1000) + "." + std::to_string(i % 1000));
    calls = 0;
    auto r = earliest_monotonic(big, [&](const std::string& s) { calls++; return !(Version::parse(s) < Version::parse("1.177.123")); });
    assert(*r == "1.177.123" && calls <= 18);
    std::printf("version_check: ok (200k versions, %d oracle calls)\n", calls);
}
