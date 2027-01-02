#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wrl.h>
#include <WebView2.h>

#include "../core/tab_model.hpp"
#include "../core/userscript.hpp"
#include "adblock_win.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace zenlite::win {

struct TabCallbacks {
    std::function<void(int tab_id)> on_state_changed;
    std::function<void(int tab_id, const std::string& url, const std::string& title)> on_navigation_finished;
    std::function<void(const std::string& url)> on_new_tab_requested;
    std::function<void(const std::string& msg)> on_toast;
    std::function<void(const std::string& filename, const std::string& dest_path, bool completed, bool failed)> on_download_event;
    std::function<bool(UINT vkey, bool ctrl, bool shift, bool alt)> on_accelerator;
    std::function<void(bool fullscreen)> on_fullscreen_changed;
};

// Manages a single browser tab on Windows with T0 (Active) / T1 (Frozen) / T2 (Discarded)
// lifecycle, GhostHistoryStack, scroll-Y recovery, and sanitized downloads.
class TabHost {
public:
    int id = 0;
    int workspace_id = 0;
    std::string url;
    std::string title;
    bool pinned = false;
    bool is_loading = false;
    bool playing_audio = false;
    bool muted = false;
    bool has_active_download = false;
    double zoom_factor = 1.0;
    double estimated_mb = 0.0;
    int64_t last_active_sec = 0;
    int64_t frozen_since_sec = 0;
    TabLifecycleState state = TabLifecycleState::Ntp;
    GhostHistoryStack ghost_history;

    TabHost(int tab_id, int ws_id, const std::string& initial_url,
            const std::string& title_override = "", bool is_pinned = false);
    ~TabHost();

    bool has_controller() const { return controller_ != nullptr; }
    ICoreWebView2* webview() const { return webview_.Get(); }

    // Creates WebView2 controller & navigates (or restores from T1/T2).
    void attach_and_load(HWND parent_hwnd,
                         RECT bounds,
                         ICoreWebView2Environment* env,
                         const AdBlockWin& adblock,
                         const std::vector<UserScriptMeta>& userscripts,
                         bool adblock_enabled,
                         bool eco_mode,
                         bool dark_mode,
                         bool incognito,
                         bool visible,
                         const TabCallbacks& callbacks);

    void set_bounds(RECT bounds);
    void set_visible(bool visible);
    void notify_parent_position_changed();
    void focus();

    // T0 -> T1: hides WebView and calls ICoreWebView2_3::TrySuspend (instant resume)
    bool freeze(std::function<void()> on_state_changed = nullptr);
    // T1 -> T0: calls Resume() and shows WebView
    void resume(bool make_visible);
    // Live-update Edge tracking prevention level on active webview
    void set_tracking_prevention(bool strict);
    // Audio-playing background tab: drops MemoryUsageTargetLevel to LOW without suspending
    void set_low_memory_target(bool low);
    // T0/T1 -> T2: closes Controller so renderer process exits cleanly (0 MB RAM)
    bool discard();

    void navigate(const std::string& target_url);
    bool can_go_back() const;
    bool can_go_forward() const;
    void go_back();
    void go_forward();
    void reload_or_stop();
    void toggle_mute();
    void adjust_zoom(double delta, bool reset = false);
    void open_devtools();
    bool open_downloads_dialog();
    static std::wstring downloads_dir();
    void find_in_page(const std::string& query, bool backward = false);
    void clear_find();

private:
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
    bool creating_ = false;
    bool pending_visible_ = false;
    bool suspend_in_flight_ = false;
    bool resume_requested_while_suspending_ = false;
    bool low_memory_target_ = false;
    bool navigating_from_ghost_ = false;
    int pending_restore_scroll_y_ = 0;
    RECT last_bounds_{};
    std::string pending_nav_url_;

    void restore_scroll_if_needed();
    void capture_scroll_async();
};

} // namespace zenlite::win
