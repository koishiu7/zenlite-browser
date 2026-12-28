#pragma once

#include <string>
#include <vector>

namespace zenlite {

struct Bookmark {
    std::string title;
    std::string url;
};

struct HistoryEntry {
    std::string title;
    std::string url;
    long long timestamp = 0;
};

struct SessionTab {
    std::string url;
    std::string title;
    int workspace_id = 0;
    bool pinned = false;
    bool active = false;
};

enum class MemoryProfile {
    Extreme = 0,   // Max 3 awake tabs, 128MB WebProcess limit, 280MB PSS cap, 120s idle sleep
    Balanced = 1,  // Max 5 awake tabs, 280MB WebProcess limit, 520MB PSS cap, 300s idle sleep
    Relaxed = 2    // Unlimited awake tabs, 560MB WebProcess limit, 900MB PSS cap, 600s idle sleep
};

enum class LayoutMode {
    Hybrid = 0,    // Chrome-like slim top omnibox + Zen vertical sidebar
    ZenUnified = 1 // Pure Zen single-toolbar: omnibox & nav inside left sidebar
};

struct BrowserConfig {
    MemoryProfile memory_profile = MemoryProfile::Extreme;
    LayoutMode layout_mode = LayoutMode::Hybrid;
    bool dark_theme = true;
    std::string accent = "indigo"; // indigo, coral, emerald, sky
    bool adblock_enabled = true;
    bool eco_mode = false;
    bool block_images = false;
    bool workspace_auto_sleep = true;
    bool sidebar_visible = true;
    bool password_autofill = true;
    bool password_autosave_silent = false;
    bool restore_session = true;
    bool sys_oom_guard = true;     // Auto-reclaim when system RAM >= 88% or available < 512 MB
    int pss_limit_mb = 280;        // Browser total PSS watchdog ceiling (0 = off)
    int max_awake_tabs = 3;        // 0 = unlimited
    int idle_sleep_seconds = 120;  // 0 = off
    std::string search_engine = "duckduckgo"; // duckduckgo, google, bing, baidu
};

class Storage {
public:
    explicit Storage(const std::string& root_override = "");

    const std::string& config_dir() const { return config_dir_; }
    const std::string& data_dir() const { return data_dir_; }
    const std::string& cache_dir() const { return cache_dir_; }

    BrowserConfig load_config() const;
    void save_config(const BrowserConfig& cfg) const;

    std::vector<Bookmark> load_bookmarks() const;
    void save_bookmarks(const std::vector<Bookmark>& bookmarks) const;
    bool is_bookmarked(const std::vector<Bookmark>& bookmarks, const std::string& url) const;

    std::vector<HistoryEntry> load_history() const;
    void append_history(std::vector<HistoryEntry>& history, const std::string& title, const std::string& url) const;
    void clear_history(std::vector<HistoryEntry>& history) const;

    std::vector<SessionTab> load_session() const;
    void save_session(const std::vector<SessionTab>& tabs) const;

private:
    std::string config_dir_;
    std::string data_dir_;
    std::string cache_dir_;

    static std::string sanitize_field(const std::string& s);
    static bool write_file_atomic(const std::string& path, const std::string& content);
    void save_history(const std::vector<HistoryEntry>& history) const;
};

} // namespace zenlite
