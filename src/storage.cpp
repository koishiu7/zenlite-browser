#include "storage.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace zenlite {

namespace {

std::string get_xdg_dir(const char* env_var, const std::string& fallback_subpath) {
    const char* val = std::getenv(env_var);
    if (val && val[0] != '\0') {
        return std::string(val) + "/zenlite";
    }
    const char* home = std::getenv("HOME");
    std::string base = home ? std::string(home) : "/tmp";
    return base + "/" + fallback_subpath + "/zenlite";
}

} // namespace

Storage::Storage() {
    config_dir_ = get_xdg_dir("XDG_CONFIG_HOME", ".config");
    data_dir_ = get_xdg_dir("XDG_DATA_HOME", ".local/share");
    cache_dir_ = get_xdg_dir("XDG_CACHE_HOME", ".cache");

    std::error_code ec;
    fs::create_directories(config_dir_, ec);
    fs::create_directories(data_dir_, ec);
    fs::create_directories(cache_dir_, ec);
}

std::string Storage::sanitize_field(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return out;
}

BrowserConfig Storage::load_config() const {
    BrowserConfig cfg;
    std::ifstream f(config_dir_ + "/config.ini");
    if (!f.is_open()) return cfg;

    std::string line;
    while (std::getline(f, line)) {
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
    std::ofstream f(config_dir_ + "/config.ini", std::ios::trunc);
    if (!f.is_open()) return;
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
    f << "max_awake_tabs=" << cfg.max_awake_tabs << "\n";
    f << "idle_sleep_seconds=" << cfg.idle_sleep_seconds << "\n";
    f << "search_engine=" << sanitize_field(cfg.search_engine) << "\n";
}

std::vector<Bookmark> Storage::load_bookmarks() const {
    std::vector<Bookmark> list;
    std::ifstream f(config_dir_ + "/bookmarks.tsv");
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
    std::ofstream f(config_dir_ + "/bookmarks.tsv", std::ios::trunc);
    if (!f.is_open()) return;
    for (const auto& b : bookmarks) {
        f << sanitize_field(b.url) << '\t' << sanitize_field(b.title) << '\n';
    }
}

bool Storage::is_bookmarked(const std::vector<Bookmark>& bookmarks, const std::string& url) const {
    for (const auto& b : bookmarks) {
        if (b.url == url) return true;
    }
    return false;
}

std::vector<HistoryEntry> Storage::load_history() const {
    std::vector<HistoryEntry> list;
    std::ifstream f(data_dir_ + "/history.tsv");
    if (!f.is_open()) return list;

    std::string line;
    while (std::getline(f, line)) {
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
    std::ofstream f(data_dir_ + "/history.tsv", std::ios::trunc);
    if (!f.is_open()) return;
    for (const auto& h : history) {
        f << h.timestamp << '\t' << sanitize_field(h.url) << '\t' << sanitize_field(h.title) << '\n';
    }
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
    std::ifstream f(config_dir_ + "/session.tsv");
    if (!f.is_open()) return list;

    std::string line;
    while (std::getline(f, line)) {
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
    std::ofstream f(config_dir_ + "/session.tsv", std::ios::trunc);
    if (!f.is_open()) return;
    for (const auto& t : tabs) {
        f << t.workspace_id << '\t'
          << (t.pinned ? 1 : 0) << '\t'
          << (t.active ? 1 : 0) << '\t'
          << sanitize_field(t.url) << '\t'
          << sanitize_field(t.title) << '\n';
    }
}

} // namespace zenlite
