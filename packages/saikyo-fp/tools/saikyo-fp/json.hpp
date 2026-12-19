#pragma once
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace saikyo_fp_cli {

struct JField {
    std::string key;
    std::string value;
};

inline std::string jstr(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof buf, "\\u%04x", unsigned(c));
                out += buf;
            } else {
                out.push_back(char(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

inline std::string jbool(bool v) { return v ? "true" : "false"; }
inline std::string jnull() { return "null"; }
inline std::string juint(uint64_t v) { return std::to_string(v); }
inline std::string jint(int64_t v) { return std::to_string(v); }

inline std::string jobj(const std::vector<JField>& fields) {
    std::string out = "{";
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i) out += ",";
        out += jstr(fields[i].key);
        out += ":";
        out += fields[i].value;
    }
    out += "}";
    return out;
}

inline std::string jarr(const std::vector<std::string>& values) {
    std::string out = "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out += ",";
        out += values[i];
    }
    out += "]";
    return out;
}

} // namespace saikyo_fp_cli
