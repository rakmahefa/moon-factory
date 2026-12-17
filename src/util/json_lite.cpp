#include "util/json_lite.h"

#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace moon::jsonlite {
namespace {

void append_utf8(std::string* out, uint32_t cp) {
    if (cp <= 0x7F) {
        out->push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_quoted(std::string_view text, std::size_t* pos, std::string* out) {
    if (*pos >= text.size() || text[*pos] != '"') return false;
    ++(*pos);
    std::string result;
    while (*pos < text.size()) {
        const char c = text[*pos];
        if (c == '"') {
            ++(*pos);
            *out = std::move(result);
            return true;
        }
        if (c != '\\') {
            result.push_back(c);
            ++(*pos);
            continue;
        }
        ++(*pos);
        if (*pos >= text.size()) return false;
        const char esc = text[*pos];
        ++(*pos);
        switch (esc) {
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            case '/': result.push_back('/'); break;
            case 'b': result.push_back('\b'); break;
            case 'f': result.push_back('\f'); break;
            case 'n': result.push_back('\n'); break;
            case 'r': result.push_back('\r'); break;
            case 't': result.push_back('\t'); break;
            case 'u': {
                if (*pos + 4 > text.size()) return false;
                uint32_t cp = 0;
                for (int i = 0; i < 4; ++i) {
                    const int d = hex_digit(text[*pos + static_cast<std::size_t>(i)]);
                    if (d < 0) return false;
                    cp = (cp << 4) | static_cast<uint32_t>(d);
                }
                *pos += 4;
                append_utf8(&result, cp);
                break;
            }
            default: return false;
        }
    }
    return false;
}

void skip_ws(std::string_view text, std::size_t* pos) {
    while (*pos < text.size() &&
           std::isspace(static_cast<unsigned char>(text[*pos]))) {
        ++(*pos);
    }
}

}  // namespace

std::string escape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0xF]);
                    out.push_back(kHex[c & 0xF]);
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

std::string unescape(std::string_view value) {
    std::size_t pos = 0;
    std::string out;
    if (parse_quoted(value, &pos, &out)) return out;
    // Accept an already-unquoted value too.
    return std::string(value);
}

bool parse_flat_object(std::string_view line,
                       std::map<std::string, std::string>* out) {
    if (!out) return false;
    out->clear();
    std::size_t pos = 0;
    skip_ws(line, &pos);
    if (pos >= line.size() || line[pos] != '{') return false;
    ++pos;
    bool first = true;
    while (pos < line.size()) {
        skip_ws(line, &pos);
        if (pos >= line.size()) return false;
        if (line[pos] == '}') return true;
        if (!first) {
            if (line[pos] != ',') return false;
            ++pos;
            skip_ws(line, &pos);
        }
        first = false;
        std::string key;
        if (!parse_quoted(line, &pos, &key)) return false;
        skip_ws(line, &pos);
        if (pos >= line.size() || line[pos] != ':') return false;
        ++pos;
        skip_ws(line, &pos);
        if (pos >= line.size()) return false;
        if (line[pos] == '"') {
            std::string value;
            if (!parse_quoted(line, &pos, &value)) return false;
            (*out)[key] = value;
        } else if (line[pos] == '{' || line[pos] == '[') {
            const char open = line[pos];
            const char close = open == '{' ? '}' : ']';
            const std::size_t start = pos;
            int depth = 0;
            bool in_string = false;
            bool escaped = false;
            for (; pos < line.size(); ++pos) {
                const char c = line[pos];
                if (in_string) {
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == '"') in_string = false;
                    continue;
                }
                if (c == '"') { in_string = true; continue; }
                if (c == open) ++depth;
                else if (c == close) {
                    --depth;
                    if (depth == 0) { ++pos; break; }
                }
            }
            if (depth != 0) return false;
            (*out)[key] = std::string(line.substr(start, pos - start));
        } else {
            const std::size_t start = pos;
            while (pos < line.size() && line[pos] != ',' && line[pos] != '}' &&
                   !std::isspace(static_cast<unsigned char>(line[pos]))) {
                ++pos;
            }
            (*out)[key] = std::string(line.substr(start, pos - start));
        }
    }
    return false;
}

bool find_value(std::string_view text, std::string_view key,
                std::size_t* value_offset) {
    if (!value_offset) return false;
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t search = 0;
    while ((search = text.find(needle, search)) != std::string_view::npos) {
        const std::size_t after = search + needle.size();
        std::size_t pos = after;
        while (pos < text.size() &&
               std::isspace(static_cast<unsigned char>(text[pos]))) {
            ++pos;
        }
        if (pos < text.size() && text[pos] == ':') {
            ++pos;
            while (pos < text.size() &&
                   std::isspace(static_cast<unsigned char>(text[pos]))) {
                ++pos;
            }
            *value_offset = pos;
            return pos < text.size();
        }
        search = after;
    }
    return false;
}

bool get_string(std::string_view text, std::string_view key, std::string* out) {
    std::size_t pos = 0;
    if (!find_value(text, key, &pos) || !out) return false;
    if (pos < text.size() && text[pos] == '"') return parse_quoted(text, &pos, out);
    const std::size_t start = pos;
    while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
           !std::isspace(static_cast<unsigned char>(text[pos]))) {
        ++pos;
    }
    *out = std::string(text.substr(start, pos - start));
    return true;
}

bool get_u64(std::string_view text, std::string_view key, uint64_t* out) {
    std::size_t pos = 0;
    if (!find_value(text, key, &pos) || !out) return false;
    if (pos < text.size() && (text[pos] == '"')) {
        ++pos;
    }
    uint64_t value = 0;
    bool any = false;
    for (; pos < text.size(); ++pos) {
        const char c = text[pos];
        if (c < '0' || c > '9') break;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        any = true;
    }
    if (!any) return false;
    *out = value;
    return true;
}

bool get_i64(std::string_view text, std::string_view key, int64_t* out) {
    std::size_t pos = 0;
    if (!find_value(text, key, &pos) || !out) return false;
    bool negative = false;
    if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) {
        negative = text[pos] == '-';
        ++pos;
    }
    int64_t value = 0;
    bool any = false;
    for (; pos < text.size(); ++pos) {
        const char c = text[pos];
        if (c < '0' || c > '9') break;
        value = value * 10 + static_cast<int64_t>(c - '0');
        any = true;
    }
    if (!any) return false;
    *out = negative ? -value : value;
    return true;
}

bool get_bool(std::string_view text, std::string_view key, bool* out) {
    std::size_t pos = 0;
    if (!find_value(text, key, &pos) || !out) return false;
    if (text.compare(pos, 4, "true") == 0) { *out = true; return true; }
    if (text.compare(pos, 5, "false") == 0) { *out = false; return true; }
    return false;
}

bool array_objects(std::string_view text, std::string_view key,
                   std::vector<std::string>* out) {
    if (!out) return false;
    out->clear();
    std::size_t pos = 0;
    if (!find_value(text, key, &pos)) return false;
    if (pos >= text.size() || text[pos] != '[') return false;
    ++pos;
    while (pos < text.size()) {
        skip_ws(text, &pos);
        if (pos >= text.size()) return false;
        if (text[pos] == ']') return true;
        if (text[pos] != '{') return false;
        const std::size_t start = pos;
        int depth = 0;
        bool in_string = false;
        bool escaped = false;
        for (; pos < text.size(); ++pos) {
            const char c = text[pos];
            if (in_string) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') in_string = false;
                continue;
            }
            if (c == '"') { in_string = true; continue; }
            if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) { ++pos; break; }
            }
        }
        if (depth != 0) return false;
        out->emplace_back(text.substr(start, pos - start));
        skip_ws(text, &pos);
        if (pos < text.size() && text[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < text.size() && text[pos] == ']') return true;
        return false;
    }
    return false;
}

}  // namespace moon::jsonlite
