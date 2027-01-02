#pragma once

#include "storage.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace zenlite {

struct PortableCredential {
    std::string origin;
    std::string username;
    std::string password;
};

namespace detail {

inline std::string html_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

inline std::string html_unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ) {
        if (s[i] == '&') {
            auto semi = s.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 10) {
                std::string ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi + 1; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi + 1; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi + 1; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi + 1; continue; }
                if (ent == "apos" || ent == "#39" || ent == "#x27" || ent == "#X27") {
                    out.push_back('\'');
                    i = semi + 1;
                    continue;
                }
            }
        }
        out.push_back(s[i++]);
    }
    return out;
}

inline std::string csv_escape_field(const std::string& s) {
    bool needs_quote = false;
    for (char c : s) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

inline std::vector<std::vector<std::string>> parse_csv_rows(const std::string& input) {
    std::vector<std::vector<std::string>> rows;
    size_t i = 0;
    // Strip UTF-8 BOM if present
    if (input.size() >= 3 &&
        static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB &&
        static_cast<unsigned char>(input[2]) == 0xBF) {
        i = 3;
    }

    std::vector<std::string> row;
    std::string field;
    bool in_quotes = false;
    bool field_started = false;

    while (i < input.size()) {
        char c = input[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < input.size() && input[i + 1] == '"') {
                    field.push_back('"');
                    i += 2;
                } else {
                    in_quotes = false;
                    ++i;
                }
            } else {
                field.push_back(c);
                ++i;
            }
        } else {
            if (c == '"' && !field_started) {
                in_quotes = true;
                field_started = true;
                ++i;
            } else if (c == ',') {
                row.push_back(std::move(field));
                field.clear();
                field_started = false;
                ++i;
            } else if (c == '\r' || c == '\n') {
                row.push_back(std::move(field));
                field.clear();
                field_started = false;
                if (!row.empty() && !(row.size() == 1 && row[0].empty())) {
                    rows.push_back(std::move(row));
                }
                row.clear();
                if (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n') i += 2;
                else ++i;
            } else {
                field.push_back(c);
                field_started = true;
                ++i;
            }
        }
    }

    if (field_started || !field.empty() || !row.empty()) {
        row.push_back(std::move(field));
        if (!(row.size() == 1 && row[0].empty())) {
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

inline std::string trim_ascii(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

inline std::string host_display_name(const std::string& url) {
    auto pos = url.find("://");
    std::string h = (pos != std::string::npos) ? url.substr(pos + 3) : url;
    auto slash = h.find('/');
    if (slash != std::string::npos) h = h.substr(0, slash);
    return h.empty() ? url : h;
}

} // namespace detail

// Exports bookmarks in standard Netscape Bookmark HTML format (Chrome / Firefox / Edge / Zen compatible).
inline std::string export_bookmarks_netscape_html(const std::vector<Bookmark>& bookmarks) {
    long long now = static_cast<long long>(std::time(nullptr));
    std::ostringstream oss;
    oss << "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
        << "<!-- Exported by ZenLite Browser -->\n"
        << "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
        << "<TITLE>Bookmarks</TITLE>\n"
        << "<H1>Bookmarks</H1>\n"
        << "<DL><p>\n"
        << "    <DT><H3 ADD_DATE=\"" << now << "\" LAST_MODIFIED=\"" << now << "\">ZenLite Bookmarks</H3>\n"
        << "    <DL><p>\n";
    for (const auto& b : bookmarks) {
        if (b.url.empty()) continue;
        std::string title = b.title.empty() ? b.url : b.title;
        oss << "        <DT><A HREF=\"" << detail::html_escape(b.url)
            << "\" ADD_DATE=\"" << now << "\">"
            << detail::html_escape(title) << "</A>\n";
    }
    oss << "    </DL><p>\n"
        << "</DL><p>\n";
    return oss.str();
}

// Imports bookmarks from Netscape Bookmark HTML exported by Chrome, Firefox, Edge, Safari, or Zen.
inline std::vector<Bookmark> import_bookmarks_netscape_html(const std::string& html) {
    std::vector<Bookmark> out;
    std::unordered_set<std::string> seen;
    std::string low = to_lower_ascii(html);

    size_t pos = 0;
    while (pos < low.size()) {
        size_t a_start = low.find("<a", pos);
        if (a_start == std::string::npos) break;
        if (a_start + 2 >= low.size() ||
            !(low[a_start + 2] == ' ' || low[a_start + 2] == '\t' || low[a_start + 2] == '\n' || low[a_start + 2] == '\r')) {
            pos = a_start + 2;
            continue;
        }
        size_t tag_end = html.find('>', a_start + 2);
        if (tag_end == std::string::npos) break;

        size_t close_a = low.find("</a>", tag_end + 1);
        if (close_a == std::string::npos) break;

        // Locate href= inside tag attributes
        std::string tag_low = low.substr(a_start, tag_end - a_start);
        size_t href_pos = tag_low.find("href=");
        if (href_pos != std::string::npos) {
            size_t val_start = a_start + href_pos + 5;
            while (val_start < tag_end && (html[val_start] == ' ' || html[val_start] == '\t')) ++val_start;
            std::string raw_url;
            if (val_start < tag_end && (html[val_start] == '"' || html[val_start] == '\'')) {
                char q = html[val_start++];
                size_t val_end = html.find(q, val_start);
                if (val_end != std::string::npos && val_end < tag_end) {
                    raw_url = html.substr(val_start, val_end - val_start);
                }
            } else {
                size_t val_end = val_start;
                while (val_end < tag_end && html[val_end] != ' ' && html[val_end] != '\t') ++val_end;
                raw_url = html.substr(val_start, val_end - val_start);
            }

            std::string url = detail::trim_ascii(detail::html_unescape(raw_url));
            std::string url_low = to_lower_ascii(url);
            bool valid_scheme = (url_low.rfind("http://", 0) == 0 || url_low.rfind("https://", 0) == 0);
            if (valid_scheme && seen.insert(url).second) {
                std::string raw_title = html.substr(tag_end + 1, close_a - (tag_end + 1));
                std::string title = detail::trim_ascii(detail::html_unescape(raw_title));
                if (title.empty()) title = url;
                out.push_back({title, url});
            }
        }
        pos = close_a + 4;
    }
    return out;
}

// Exports credentials in Chrome / Edge / Bitwarden-compatible RFC 4180 CSV format.
inline std::string export_passwords_csv(const std::vector<PortableCredential>& creds) {
    std::ostringstream oss;
    oss << "name,url,username,password\n";
    for (const auto& c : creds) {
        if (c.origin.empty() || c.password.empty()) continue;
        oss << detail::csv_escape_field(detail::host_display_name(c.origin)) << ","
            << detail::csv_escape_field(c.origin) << ","
            << detail::csv_escape_field(c.username) << ","
            << detail::csv_escape_field(c.password) << "\n";
    }
    return oss.str();
}

// Imports credentials from Chrome, Edge, Firefox, or Bitwarden CSV exports.
// Automatically maps header column names (url/origin/login_uri, username/login_username, password/login_password).
inline std::vector<PortableCredential> import_passwords_csv(const std::string& csv) {
    std::vector<PortableCredential> out;
    auto rows = detail::parse_csv_rows(csv);
    if (rows.empty()) return out;

    int col_url = -1;
    int col_user = -1;
    int col_pass = -1;
    size_t start_row = 0;

    // Detect header row
    const auto& hdr = rows[0];
    for (size_t c = 0; c < hdr.size(); ++c) {
        std::string h = to_lower_ascii(detail::trim_ascii(hdr[c]));
        if (col_url < 0 && (h == "url" || h == "origin" || h == "login_uri" || h == "hostname" || h == "website")) {
            col_url = static_cast<int>(c);
        } else if (col_user < 0 && (h == "username" || h == "login_username" || h == "user" || h == "email")) {
            col_user = static_cast<int>(c);
        } else if (col_pass < 0 && (h == "password" || h == "login_password" || h == "pass")) {
            col_pass = static_cast<int>(c);
        }
    }

    if (col_url >= 0 && col_pass >= 0) {
        start_row = 1;
    } else if (hdr.size() >= 3) {
        // Headerless fallback: url,username,password (or name,url,username,password)
        std::string first_low = to_lower_ascii(detail::trim_ascii(hdr[0]));
        if (first_low.rfind("http://", 0) == 0 || first_low.rfind("https://", 0) == 0) {
            col_url = 0; col_user = 1; col_pass = 2;
        } else if (hdr.size() >= 4) {
            col_url = 1; col_user = 2; col_pass = 3;
        } else {
            return out;
        }
    } else {
        return out;
    }

    for (size_t r = start_row; r < rows.size(); ++r) {
        const auto& row = rows[r];
        if (col_url >= static_cast<int>(row.size()) || col_pass >= static_cast<int>(row.size())) continue;
        std::string url = detail::trim_ascii(row[static_cast<size_t>(col_url)]);
        std::string user = (col_user >= 0 && col_user < static_cast<int>(row.size()))
                               ? row[static_cast<size_t>(col_user)]
                               : "";
        std::string pass = row[static_cast<size_t>(col_pass)];
        if (url.empty() || pass.empty()) continue;

        // Auto-prefix https:// if a Bitwarden/Firefox CSV stored bare domain like "github.com"
        std::string ulow = to_lower_ascii(url);
        if (ulow.rfind("http://", 0) != 0 && ulow.rfind("https://", 0) != 0) {
            if (url.find('.') != std::string::npos && url.find(' ') == std::string::npos) {
                url = "https://" + url;
            } else {
                continue;
            }
        }
        out.push_back({std::move(url), std::move(user), std::move(pass)});
    }
    return out;
}

} // namespace zenlite
