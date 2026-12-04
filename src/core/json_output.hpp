#pragma once
#include <string>
#include <vector>
#include <utility>

// Small JSON encoder for the fixed CLI schema. Inputs to obj/array are already
// encoded values; every source-derived string goes through quote().
namespace json_output {
inline std::string number(size_t n) { return std::to_string(n); }
inline std::string quote(const std::string& s) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (c < 32) {
            out += "\\u00";
            out += digits[c >> 4];
            out += digits[c & 15];
        } else out += static_cast<char>(c);
    }
    return out + '"';
}
inline std::string array(const std::vector<std::string>& values) {
    std::string out = "[";
    for (const auto& v : values) {
        if (out.size() > 1) out += ',';
        out += v;
    }
    return out + ']';
}
inline std::string strings(const std::vector<std::string>& items) {
    std::vector<std::string> encoded;
    for (const auto& item : items) encoded.push_back(quote(item));
    return array(encoded);
}
template<class Range> std::string numbers(const Range& values) {
    std::vector<std::string> list;
    for (auto v : values) list.push_back(number(v));
    return array(list);
}
inline std::string obj(const std::vector<std::pair<std::string,std::string>>& fields) {
    std::string out = "{";
    for (const auto& [k,v] : fields) {
        if (out.size() > 1) out += ',';
        out += quote(k) + ':' + v;
    }
    return out + '}';
}
}
