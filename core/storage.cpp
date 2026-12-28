#include "storage.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace zenlite {

namespace {

#ifdef _WIN32
std::string utf8_from_wide(const std::wstring& w) {
    if (w.empty()) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring wide_from_utf8(const std::string& s) {
    if (s.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string get_known_folder_utf8(REFKNOWNFOLDERID rfid, const char* fallback_env) {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &raw)) && raw) {
        std::wstring ws(raw);
        CoTaskMemFree(raw);
        return utf8_from_wide(ws) + "\\ZenLite";
    }
    const char* env = std::getenv(fallback_env);
    if (env && env[0] != '\0') return std::string(env) + "\\ZenLite";
    return ".\\ZenLite";
}
#else
std::string get_xdg_dir(const char* env_var, const std::string& fallback_subpath) {
    const char* val = std::getenv(env_var);
    if (val && val[0] != '\0') {
        return std::string(val) + "/zenlite";
    }
    const char* home = std::getenv("HOME");
    std::string base = home ? std::string(home) : "/tmp";
    return base + "/" + fallback_subpath + "/zenlite";
}
#endif

} // namespace

Storage::Storage(const std::string& root_override) {
    if (!root_override.empty()) {
        config_dir_ = (fs::path(root_override) / "config").string();
        data_dir_ = (fs::path(root_override) / "data").string();
        cache_dir_ = (fs::path(root_override) / "cache").string();
    } else {
#ifdef _WIN32
        config_dir_ = get_known_folder_utf8(FOLDERID_RoamingAppData, "APPDATA");
        data_dir_ = get_known_folder_utf8(FOLDERID_LocalAppData, "LOCALAPPDATA");
        cache_dir_ = (fs::path(data_dir_) / "Cache").string();
#else
        config_dir_ = get_xdg_dir("XDG_CONFIG_HOME", ".config");
        data_dir_ = get_xdg_dir("XDG_DATA_HOME", ".local/share");
        cache_dir_ = get_xdg_dir("XDG_CACHE_HOME", ".cache");
#endif
    }

    std::error_code ec;
    fs::create_directories(fs::path(config_dir_), ec);
    fs::create_directories(fs::path(data_dir_), ec);
    fs::create_directories(fs::path(cache_dir_), ec);
}

std::string Storage::sanitize_field(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return out;
}

bool Storage::write_file_atomic(const std::string& path, const std::string& content) {
#ifdef _WIN32
    std::wstring wpath = wide_from_utf8(path);
    std::wstring wtmp = wpath + L".tmp." + std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    const char* p = content.data();
    size_t remaining = content.size();
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written == 0) {
            CloseHandle(h);
            DeleteFileW(wtmp.c_str());
            return false;
        }
        p += written;
        remaining -= written;
    }
    FlushFileBuffers(h);
    CloseHandle(h);

    if (!MoveFileExW(wtmp.c_str(), wpath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp.c_str());
        return false;
    }
    return true;
#else
    std::string tmp = path + ".tmp." + std::to_string(getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;

    const char* p = content.data();
    size_t remaining = content.size();
    while (remaining > 0) {
        ssize_t w = write(fd, p, remaining);
        if (w <= 0) {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        p += w;
        remaining -= static_cast<size_t>(w);
    }

    fsync(fd);
    close(fd);

    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
#endif
}

BrowserConfig Storage::load_config() const {
    BrowserConfig cfg;
    std::ifstream f(fs::path(config_dir_) / "config.ini");
    if (!f.is_open()) return cfg;

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = line.substr(0, pos);
        std::string v = line.substr(pos + 1);

        if (k == "memory_profile") {
            int p = std::atoi(v.c_str());
            if (p >= 0 && p <= 2) cfg.memory_profile = static_cast<MemoryProfile>(p);
        } else if (k == "layout_mode") {
            cfg.layout_mode = (v == "1") ? LayoutMode::ZenUnified : LayoutMode::Hybrid;
        } else if (k == "dark_theme") {
            cfg.dark_theme = (v != "0");
        } else if (k == "accent") {
            if (!v.empty()) cfg.accent = v;
        } else if (k == "adblock_enabled") {
            cfg.adblock_enabled = (v != "0");
        } else if (k == "eco_mode") {
            cfg.eco_mode = (v == "1");
        } else if (k == "block_images") {
            cfg.block_images = (v == "1");
        } else if (k == "workspace_auto_sleep") {
            cfg.workspace_auto_sleep = (v != "0");
        } else if (k == "sidebar_visible") {
            cfg.sidebar_visible = (v != "0");
        } else if (k == "password_autofill") {
            cfg.password_autofill = (v != "0");
        } else if (k == "password_autosave_silent") {
            cfg.password_autosave_silent = (v == "1");
        } else if (k == "restore_session") {
            cfg.restore_session = (v != "0");
        } else if (k == "sys_oom_guard") {
            cfg.sys_oom_guard = (v != "0");
        } else if (k == "pss_limit_mb") {
            cfg.pss_limit_mb = std::max(0, std::atoi(v.c_str()));
        } else if (k == "max_awake_tabs") {
            cfg.max_awake_tabs = std::max(0, std::atoi(v.c_str()));
        } else if (k == "idle_sleep_seconds") {
            cfg.idle_sleep_seconds = std::max(0, std::atoi(v.c_str()));
        } else if (k == "search_engine") {
            if (!v.empty()) cfg.search_engine = v;
        }
    }
    return cfg;
}

void Storage::save_config(const BrowserConfig& cfg) const {
    std::ostringstream f;
    f << "memory_profile=" << static_cast<int>(cfg.memory_profile) << "\n";
    f << "layout_mode=" << static_cast<int>(cfg.layout_mode) << "\n";
    f << "dark_theme=" << (cfg.dark_theme ? 1 : 0) << "\n";
    f << "accent=" << sanitize_field(cfg.accent) << "\n";
    f << "adblock_enabled=" << (cfg.adblock_enabled ? 1 : 0) << "\n";
    f << "eco_mode=" << (cfg.eco_mode ? 1 : 0) << "\n";
    f << "block_images=" << (cfg.block_images ? 1 : 0) << "\n";
    f << "workspace_auto_sleep=" << (cfg.workspace_auto_sleep ? 1 : 0) << "\n";
    f << "sidebar_visible=" << (cfg.sidebar_visible ? 1 : 0) << "\n";
    f << "password_autofill=" << (cfg.password_autofill ? 1 : 0) << "\n";
    f << "password_autosave_silent=" << (cfg.password_autosave_silent ? 1 : 0) << "\n";
    f << "restore_session=" << (cfg.restore_session ? 1 : 0) << "\n";
    f << "sys_oom_guard=" << (cfg.sys_oom_guard ? 1 : 0) << "\n";
    f << "pss_limit_mb=" << cfg.pss_limit_mb << "\n";
    f << "max_awake_tabs=" << cfg.max_awake_tabs << "\n";
    f << "idle_sleep_seconds=" << cfg.idle_sleep_seconds << "\n";
    f << "search_engine=" << sanitize_field(cfg.search_engine) << "\n";
    write_file_atomic((fs::path(config_dir_) / "config.ini").string(), f.str());
}

std::vector<Bookmark> Storage::load_bookmarks() const {
    std::vector<Bookmark> list;
    std::ifstream f(fs::path(config_dir_) / "bookmarks.tsv");
    if (!f.is_open()) {
        list = {
            {"GitHub", "https://github.com"},
            {"DuckDuckGo", "https://duckduckgo.com"},
            {"Wikipedia", "https://en.wikipedia.org"},
            {"Hacker News", "https://news.ycombinator.com"}
        };
        return list;
    }

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        Bookmark b;
        b.url = line.substr(0, tab);
        b.title = line.substr(tab + 1);
        if (!b.url.empty()) list.push_back(std::move(b));
    }
    return list;
}

void Storage::save_bookmarks(const std::vector<Bookmark>& bookmarks) const {
    std::ostringstream f;
    for (const auto& b : bookmarks) {
        f << sanitize_field(b.url) << '\t' << sanitize_field(b.title) << '\n';
    }
    write_file_atomic((fs::path(config_dir_) / "bookmarks.tsv").string(), f.str());
}

bool Storage::is_bookmarked(const std::vector<Bookmark>& bookmarks, const std::string& url) const {
    for (const auto& b : bookmarks) {
        if (b.url == url) return true;
    }
    return false;
}

std::vector<HistoryEntry> Storage::load_history() const {
    std::vector<HistoryEntry> list;
    std::ifstream f(fs::path(data_dir_) / "history.tsv");
    if (!f.is_open()) return list;

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        auto t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        HistoryEntry h;
        h.timestamp = std::atoll(line.substr(0, t1).c_str());
        h.url = line.substr(t1 + 1, t2 - t1 - 1);
        h.title = line.substr(t2 + 1);
        if (!h.url.empty()) list.push_back(std::move(h));
    }
    return list;
}

void Storage::save_history(const std::vector<HistoryEntry>& history) const {
    std::ostringstream f;
    for (const auto& h : history) {
        f << h.timestamp << '\t' << sanitize_field(h.url) << '\t' << sanitize_field(h.title) << '\n';
    }
    write_file_atomic((fs::path(data_dir_) / "history.tsv").string(), f.str());
}

void Storage::append_history(std::vector<HistoryEntry>& history, const std::string& title, const std::string& url) const {
    if (url.empty() || url.rfind("about:", 0) == 0 || url.rfind("zenlite:", 0) == 0) return;

    history.erase(std::remove_if(history.begin(), history.end(),
        [&](const HistoryEntry& e) { return e.url == url; }), history.end());

    HistoryEntry entry;
    entry.timestamp = static_cast<long long>(std::time(nullptr));
    entry.url = url;
    entry.title = title.empty() ? url : title;
    history.insert(history.begin(), std::move(entry));

    if (history.size() > 400) {
        history.resize(400);
    }
    save_history(history);
}

void Storage::clear_history(std::vector<HistoryEntry>& history) const {
    history.clear();
    save_history(history);
}

std::vector<SessionTab> Storage::load_session() const {
    std::vector<SessionTab> list;
    std::ifstream f(fs::path(config_dir_) / "session.tsv");
    if (!f.is_open()) return list;

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> parts;
        size_t start = 0;
        while (true) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                parts.push_back(line.substr(start));
                break;
            }
            parts.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (parts.size() >= 5) {
            SessionTab st;
            st.workspace_id = std::atoi(parts[0].c_str());
            st.pinned = (parts[1] == "1");
            st.active = (parts[2] == "1");
            st.url = parts[3];
            st.title = parts[4];
            if (!st.url.empty()) list.push_back(std::move(st));
        }
    }
    return list;
}

void Storage::save_session(const std::vector<SessionTab>& tabs) const {
    std::ostringstream f;
    for (const auto& t : tabs) {
        f << t.workspace_id << '\t'
          << (t.pinned ? 1 : 0) << '\t'
          << (t.active ? 1 : 0) << '\t'
          << sanitize_field(t.url) << '\t'
          << sanitize_field(t.title) << '\n';
    }
    write_file_atomic((fs::path(config_dir_) / "session.tsv").string(), f.str());
}

} // namespace zenlite
