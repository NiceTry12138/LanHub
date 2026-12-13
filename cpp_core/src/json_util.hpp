#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace lanhub::json {

inline std::string escape(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
            case '\"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[7]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline std::string quote(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 2);
    out.push_back('\"');
    out.append(escape(input));
    out.push_back('\"');
    return out;
}

/* Minimal parser for flat JSON objects {"key": "str", "num": 123} used in UDP discovery beacons */
inline std::unordered_map<std::string, std::string> parse_flat_object(std::string_view text) {
    std::unordered_map<std::string, std::string> result;
    size_t pos = 0;

    auto skip_ws = [&]() {
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
            ++pos;
        }
    };

    auto parse_string = [&]() -> std::optional<std::string> {
        skip_ws();
        if (pos >= text.size() || text[pos] != '\"') {
            return std::nullopt;
        }
        ++pos;
        std::string value;
        while (pos < text.size()) {
            char c = text[pos++];
            if (c == '\"') {
                return value;
            }
            if (c == '\\' && pos < text.size()) {
                char esc = text[pos++];
                switch (esc) {
                    case '\"': value.push_back('\"'); break;
                    case '\\': value.push_back('\\'); break;
                    case '/': value.push_back('/'); break;
                    case 'b': value.push_back('\b'); break;
                    case 'f': value.push_back('\f'); break;
                    case 'n': value.push_back('\n'); break;
                    case 'r': value.push_back('\r'); break;
                    case 't': value.push_back('\t'); break;
                    default: value.push_back(esc); break;
                }
            } else {
                value.push_back(c);
            }
        }
        return std::nullopt;
    };

    skip_ws();
    if (pos >= text.size() || text[pos] != '{') {
        return result;
    }
    ++pos;

    while (pos < text.size()) {
        skip_ws();
        if (pos >= text.size() || text[pos] == '}') {
            break;
        }
        auto key = parse_string();
        if (!key.has_value()) {
            break;
        }
        skip_ws();
        if (pos >= text.size() || text[pos] != ':') {
            break;
        }
        ++pos;
        skip_ws();
        if (pos >= text.size()) {
            break;
        }

        if (text[pos] == '\"') {
            auto val = parse_string();
            if (!val.has_value()) {
                break;
            }
            result[*key] = *val;
        } else {
            size_t start = pos;
            while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
                   !std::isspace(static_cast<unsigned char>(text[pos]))) {
                ++pos;
            }
            result[*key] = std::string(text.substr(start, pos - start));
        }

        skip_ws();
        if (pos < text.size() && text[pos] == ',') {
            ++pos;
        }
    }
    return result;
}

} // namespace lanhub::json
