// Serialize a string->string map whose keys and values may contain ANY bytes.
#include <cassert>
#include <map>
#include <stdexcept>
#include <string>

using KV = std::map<std::string, std::string>;

static void put(std::string& out, const std::string& s) {
    out += std::to_string(s.size());
    out += ':';
    out += s;                                   // raw bytes, no escaping
}

std::string serialize(const KV& kv) {
    std::string out;
    for (const auto& [k, v] : kv) {
        put(out, k);
        put(out, v);
    }
    return out;
}

// Reads one length-prefixed string starting at pos and advances pos past it.
static std::string take(const std::string& in, size_t& pos) {
    size_t colon = in.find(':', pos);
    if (colon == std::string::npos || colon == pos)
        throw std::runtime_error("missing length");
    size_t len = 0;
    for (size_t i = pos; i < colon; i++) {
        if (in[i] < '0' || in[i] > '9') throw std::runtime_error("bad length");
        len = len * 10 + static_cast<size_t>(in[i] - '0');
        if (len > in.size()) throw std::runtime_error("length too large");
    }
    if (len > in.size() - (colon + 1)) throw std::runtime_error("truncated");
    pos = colon + 1 + len;
    return in.substr(colon + 1, len);
}

KV deserialize(const std::string& in) {
    KV kv;
    size_t pos = 0;
    while (pos < in.size()) {
        std::string k = take(in, pos);
        std::string v = take(in, pos);          // throws if the value is missing
        kv.emplace(std::move(k), std::move(v));
    }
    return kv;
}

int main() {
    KV kv{{"plain", "value"},
          {"has:colon", "line1\nline2"},
          {"3:abc", "looks like an encoding"},
          {"", "empty key"},
          {"empty value", ""},
          {std::string("nul\0byte", 8), "binary ok"}};
    assert(deserialize(serialize(kv)) == kv);
    assert(deserialize("").empty());
    assert(serialize({{"ab", "c"}}) == "2:ab1:c");

    for (const char* bad : {"5:ab", "2:ab", "x:ab1:c", ":ab", "99999999999999999999999:a"}) {
        bool threw = false;
        try { deserialize(bad); } catch (const std::runtime_error&) { threw = true; }
        assert(threw);                          // malformed input is rejected, never trusted
    }
}
