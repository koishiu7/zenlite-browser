#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace zenlite {

inline constexpr const char* kNewTabUrl = "zenlite://newtab";

inline std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string url_encode(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

inline bool is_private_172_ipv4(const std::string& s) {
    if (s.rfind("172.", 0) != 0 || s.size() < 7) return false;
    size_t dot = s.find('.', 4);
    if (dot == std::string::npos || dot == 4 || dot - 4 > 2) return false;
    int octet = 0;
    for (size_t i = 4; i < dot; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
        octet = octet * 10 + (s[i] - '0');
    }
    return octet >= 16 && octet <= 31;
}

inline bool looks_like_host_port(const std::string& s) {
    size_t slash = s.find('/');
    std::string authority = (slash == std::string::npos) ? s : s.substr(0, slash);
    size_t colon = authority.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= authority.size()) return false;
    std::string host = authority.substr(0, colon);
    std::string port = authority.substr(colon + 1);
    if (port.size() > 5) return false;
    for (char c : port) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    if (host.front() == '[' && host.back() == ']') return host.size() > 2;
    for (unsigned char c : host) {
        if (!(std::isalnum(c) || c == '-' || c == '.')) return false;
    }
    return true;
}

inline std::string resolve_input_to_url(const std::string& raw, const std::string& search_engine) {
    size_t start = raw.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return kNewTabUrl;
    size_t end = raw.find_last_not_of(" \t\r\n");
    std::string s = raw.substr(start, end - start + 1);

    if (s == kNewTabUrl || s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0 ||
        s.rfind("file://", 0) == 0 || s.rfind("about:", 0) == 0) {
        return s;
    }

    bool has_space = s.find(' ') != std::string::npos;
    bool looks_local = (s.rfind("localhost", 0) == 0 ||
                        s.rfind("127.", 0) == 0 ||
                        s.rfind("192.168.", 0) == 0 ||
                        s.rfind("10.", 0) == 0 ||
                        s.rfind("[::1]", 0) == 0 ||
                        is_private_172_ipv4(s) ||
                        looks_like_host_port(s));
    bool has_dot = s.find('.') != std::string::npos;

    if (!has_space && looks_local) return "http://" + s;
    if (!has_space && has_dot) return "https://" + s;

    std::string encoded = url_encode(s);
    if (search_engine == "google") return "https://www.google.com/search?q=" + encoded;
    if (search_engine == "bing") return "https://www.bing.com/search?q=" + encoded;
    if (search_engine == "baidu") return "https://www.baidu.com/s?wd=" + encoded;
    return "https://duckduckgo.com/?q=" + encoded;
}

// Safe JSON string escaping for injecting values into scripts.
inline std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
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
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

namespace detail {

inline void skip_json_ws(const std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) {
        ++pos;
    }
}

inline void append_utf8(std::string& out, unsigned int cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline bool parse_hex4(const std::string& s, size_t pos, unsigned int& out) {
    if (pos + 4 > s.size()) return false;
    unsigned int val = 0;
    for (size_t i = 0; i < 4; ++i) {
        char c = s[pos + i];
        val <<= 4;
        if (c >= '0' && c <= '9') val |= static_cast<unsigned int>(c - '0');
        else if (c >= 'a' && c <= 'f') val |= static_cast<unsigned int>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') val |= static_cast<unsigned int>(c - 'A' + 10);
        else return false;
    }
    out = val;
    return true;
}

inline bool parse_json_string(const std::string& s, size_t& pos, std::string& out) {
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < s.size()) {
        char c = s[pos++];
        if (c == '"') return true;
        if (c == '\\') {
            if (pos >= s.size()) return false;
            char esc = s[pos++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (!parse_hex4(s, pos, cp)) return false;
                    pos += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= s.size() &&
                        s[pos] == '\\' && s[pos + 1] == 'u') {
                        unsigned int low = 0;
                        if (parse_hex4(s, pos + 2, low) && low >= 0xDC00 && low <= 0xDFFF) {
                            pos += 6;
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return false;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

inline bool skip_json_value(const std::string& s, size_t& pos, int depth = 0) {
    if (depth > 32) return false;
    skip_json_ws(s, pos);
    if (pos >= s.size()) return false;
    char c = s[pos];
    if (c == '"') {
        std::string dummy;
        return parse_json_string(s, pos, dummy);
    }
    if (c == '{' || c == '[') {
        char close_ch = (c == '{') ? '}' : ']';
        ++pos;
        skip_json_ws(s, pos);
        if (pos < s.size() && s[pos] == close_ch) {
            ++pos;
            return true;
        }
        while (pos < s.size()) {
            if (c == '{') {
                std::string k;
                if (!parse_json_string(s, pos, k)) return false;
                skip_json_ws(s, pos);
                if (pos >= s.size() || s[pos] != ':') return false;
                ++pos;
            }
            if (!skip_json_value(s, pos, depth + 1)) return false;
            skip_json_ws(s, pos);
            if (pos >= s.size()) return false;
            if (s[pos] == ',') {
                ++pos;
                skip_json_ws(s, pos);
                continue;
            }
            if (s[pos] == close_ch) {
                ++pos;
                return true;
            }
            return false;
        }
        return false;
    }
    size_t start = pos;
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\n' && s[pos] != '\r') {
        ++pos;
    }
    return pos > start;
}

} // namespace detail

// Safe, quote/escape-aware parser for top-level string fields of a flat JSON object.
inline std::unordered_map<std::string, std::string> parse_flat_json_object(const std::string& json) {
    std::unordered_map<std::string, std::string> result;
    size_t pos = 0;
    detail::skip_json_ws(json, pos);
    if (pos >= json.size() || json[pos] != '{') return result;
    ++pos;
    detail::skip_json_ws(json, pos);
    if (pos < json.size() && json[pos] == '}') return result;

    while (pos < json.size()) {
        detail::skip_json_ws(json, pos);
        std::string key;
        if (!detail::parse_json_string(json, pos, key)) {
            result.clear();
            return result;
        }
        detail::skip_json_ws(json, pos);
        if (pos >= json.size() || json[pos] != ':') {
            result.clear();
            return result;
        }
        ++pos;
        detail::skip_json_ws(json, pos);
        if (pos < json.size() && json[pos] == '"') {
            std::string val;
            if (!detail::parse_json_string(json, pos, val)) {
                result.clear();
                return result;
            }
            result.emplace(std::move(key), std::move(val));
        } else {
            if (!detail::skip_json_value(json, pos)) {
                result.clear();
                return result;
            }
        }
        detail::skip_json_ws(json, pos);
        if (pos >= json.size()) {
            result.clear();
            return result;
        }
        if (json[pos] == ',') {
            ++pos;
            continue;
        }
        if (json[pos] == '}') {
            return result;
        }
        result.clear();
        return result;
    }
    result.clear();
    return result;
}

// Sanitizes a server-suggested download filename against path traversal, absolute paths,
// hidden dotfiles, Windows reserved characters, control characters, and overlong names.
inline std::string sanitize_download_filename(const std::string& suggested) {
    if (suggested.empty()) return "download.bin";

    size_t last_sep = suggested.find_last_of("/\\");
    std::string base = (last_sep == std::string::npos) ? suggested : suggested.substr(last_sep + 1);

    std::string clean;
    clean.reserve(base.size());
    for (unsigned char c : base) {
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' ||
            c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            continue;
        }
        clean.push_back(static_cast<char>(c));
    }

    size_t start = 0;
    while (start < clean.size() && (clean[start] == '.' || clean[start] == ' ')) {
        ++start;
    }
    clean = clean.substr(start);

    while (!clean.empty() && (clean.back() == ' ' || clean.back() == '.')) {
        clean.pop_back();
    }

    if (clean.empty() || clean == "." || clean == "..") {
        return "download.bin";
    }

    if (clean.size() > 180) {
        clean.resize(180);
    }
    return clean;
}

inline std::string extract_host_monogram(const std::string& url, const std::string& title,
                                         const char* newtab_url = kNewTabUrl) {
    if (url == newtab_url) return "✦";
    auto pos = url.find("://");
    std::string host = (pos != std::string::npos) ? url.substr(pos + 3) : url;
    auto slash = host.find('/');
    if (slash != std::string::npos) host = host.substr(0, slash);
    if (host.rfind("www.", 0) == 0) host = host.substr(4);
    if (!host.empty()) {
        return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(host[0]))));
    }
    if (!title.empty()) return title.substr(0, 1);
    return "W";
}

inline std::string shorten_label(const std::string& s, size_t max_chars) {
    if (s.size() <= max_chars) return s;
    size_t i = 0;
    size_t count = 0;
    while (i < s.size() && count < max_chars) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) break;
        i += step;
        count++;
    }
    return s.substr(0, i) + "…";
}

inline std::string format_memory_mb_core(double mb) {
    char buf[64];
    if (mb >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
    }
    return std::string(buf);
}

} // namespace zenlite
