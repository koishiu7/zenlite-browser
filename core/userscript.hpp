#pragma once

#include "utils.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace zenlite {

struct UserScriptMeta {
    std::string name;
    std::string filename;
    std::vector<std::string> matches;
    std::vector<std::string> excludes;
    bool run_at_start = false; // false = document-end (default), true = document-start
    std::string source;
};

namespace detail {

inline std::string trim_ws(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Wildcard glob matching ('*' matches 0+ chars, '?' matches 1 char).
inline bool wildcard_match(const std::string& pat, const std::string& text) {
    size_t p = 0, t = 0;
    size_t star = std::string::npos, match_t = 0;
    while (t < text.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pat.size() && pat[p] == '*') {
            star = p++;
            match_t = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++match_t;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

} // namespace detail

inline bool userscript_pattern_matches(const std::string& pattern, const std::string& url) {
    if (pattern.empty() || url.empty()) return false;
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return false;
    if (pattern == "<all_urls>" || pattern == "*" || pattern == "*://*/*") return true;

    // Handle Chrome/Tampermonkey subdomain wildcard "*://*.example.com/*" matching apex too
    std::string p = pattern;
    if (p.find("://*.") != std::string::npos) {
        if (detail::wildcard_match(p, url)) return true;
        // Also match apex domain (e.g. https://example.com/... matches *://*.example.com/*)
        size_t pos = p.find("://*.");
        std::string apex_pat = p.substr(0, pos + 3) + p.substr(pos + 5);
        return detail::wildcard_match(apex_pat, url);
    }
    return detail::wildcard_match(p, url);
}

inline bool userscript_matches_url(const UserScriptMeta& script, const std::string& url) {
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return false;
    for (const auto& ex : script.excludes) {
        if (userscript_pattern_matches(ex, url)) return false;
    }
    if (script.matches.empty()) return true;
    for (const auto& m : script.matches) {
        if (userscript_pattern_matches(m, url)) return true;
    }
    return false;
}

inline UserScriptMeta parse_userscript(const std::string& source, const std::string& filename = "") {
    UserScriptMeta meta;
    meta.filename = filename;
    meta.name = filename.empty() ? "Unnamed Script" : filename;
    meta.source = source;

    std::istringstream iss(source);
    std::string line;
    bool in_header = false;
    int scanned = 0;

    while (std::getline(iss, line) && scanned < 200) {
        ++scanned;
        std::string trimmed = detail::trim_ws(line);
        if (!in_header) {
            if (trimmed.find("==UserScript==") != std::string::npos) {
                in_header = true;
            }
            continue;
        }
        if (trimmed.find("==/UserScript==") != std::string::npos) {
            break;
        }
        if (trimmed.rfind("//", 0) != 0) continue;
        std::string body = detail::trim_ws(trimmed.substr(2));
        if (body.empty() || body[0] != '@') continue;

        size_t sp = body.find_first_of(" \t");
        if (sp == std::string::npos) continue;
        std::string key = to_lower_ascii(body.substr(1, sp - 1));
        std::string val = detail::trim_ws(body.substr(sp + 1));
        if (val.empty()) continue;

        if (key == "name") {
            meta.name = val;
        } else if (key == "match" || key == "include") {
            meta.matches.push_back(val);
        } else if (key == "exclude" || key == "exclude-match") {
            meta.excludes.push_back(val);
        } else if (key == "run-at") {
            meta.run_at_start = (to_lower_ascii(val) == "document-start");
        }
    }

    return meta;
}

inline std::vector<UserScriptMeta> load_userscripts_from_dir(const std::string& dir_path) {
    std::vector<UserScriptMeta> out;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir(dir_path);
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return out;

    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        fs::path p = entry.path();
        std::string fname = p.filename().string();
        if (fname.empty() || fname[0] == '.') continue;
        if (to_lower_ascii(p.extension().string()) != ".js") continue;
        auto fsz = entry.file_size(ec);
        if (ec || fsz == 0 || fsz > 2 * 1024 * 1024) continue; // Cap at 2 MB per script
        files.push_back(std::move(p));
    }

    std::sort(files.begin(), files.end());
    for (const auto& p : files) {
        std::ifstream f(p, std::ios::binary);
        if (!f.is_open()) continue;
        std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (src.size() >= 3 && static_cast<unsigned char>(src[0]) == 0xEF &&
            static_cast<unsigned char>(src[1]) == 0xBB && static_cast<unsigned char>(src[2]) == 0xBF) {
            src.erase(0, 3); // Strip UTF-8 BOM
        }
        if (!src.empty()) {
            out.push_back(parse_userscript(src, p.filename().string()));
        }
    }
    return out;
}

// Wraps a parsed UserScript with an inline Tampermonkey-compatible URL glob matcher
// (@match / @include / @exclude) and @run-at timing guard so identical scripts run
// identically on both Linux (WebKitGTK) and Windows (WebView2).
inline std::string wrap_userscript_for_webview(const UserScriptMeta& script, bool emit_ready_guard = true) {
    auto json_array = [](const std::vector<std::string>& items) {
        std::string s = "[";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) s += ",";
            s += json_escape(items[i]);
        }
        s += "]";
        return s;
    };

    std::ostringstream js;
    js << "(function(){\n"
       << "  try {\n"
       << "    var href = String(window.location && window.location.href || '');\n"
       << "    if (!/^https?:\\/\\//i.test(href)) return;\n"
       << "    function globMatch(pat, u) {\n"
       << "      if (pat === '<all_urls>' || pat === '*' || pat === '*://*/*') return true;\n"
       << "      function compile(p) {\n"
       << "        var esc = p.replace(/[.+^${}()|[\\]\\\\]/g, '\\\\$&').replace(/\\*/g, '.*').replace(/\\?/g, '.');\n"
       << "        return new RegExp('^' + esc + '$');\n"
       << "      }\n"
       << "      if (compile(pat).test(u)) return true;\n"
       << "      var idx = pat.indexOf('://*.');\n"
       << "      if (idx >= 0) {\n"
       << "        var apex = pat.slice(0, idx + 3) + pat.slice(idx + 5);\n"
       << "        return compile(apex).test(u);\n"
       << "      }\n"
       << "      return false;\n"
       << "    }\n"
       << "    var inc = " << json_array(script.matches) << ";\n"
       << "    var exc = " << json_array(script.excludes) << ";\n"
       << "    for (var i = 0; i < exc.length; i++) { if (globMatch(exc[i], href)) return; }\n"
       << "    if (inc.length > 0) {\n"
       << "      var ok = false;\n"
       << "      for (var j = 0; j < inc.length; j++) { if (globMatch(inc[j], href)) { ok = true; break; } }\n"
       << "      if (!ok) return;\n"
       << "    }\n"
       << "    var run = function() {\n"
       << "      try {\n"
       << script.source << "\n"
       << "      } catch (e) { console.warn('[ZenLite UserScript ' + " << json_escape(script.name) << " + ']', e); }\n"
       << "    };\n";

    if (emit_ready_guard && !script.run_at_start) {
        js << "    if (document.readyState === 'loading') {\n"
           << "      document.addEventListener('DOMContentLoaded', run, { once: true });\n"
           << "    } else { run(); }\n";
    } else {
        js << "    run();\n";
    }

    js << "  } catch (e) {}\n"
       << "})();\n";
    return js.str();
}

} // namespace zenlite
