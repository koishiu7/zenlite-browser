#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../core/memory_policy.hpp"
#include "../core/storage.hpp"
#include "adblock_win.hpp"
#include "d2d_renderer.hpp"
#include "engine_manager.hpp"
#include "memory_sampler_win.hpp"
#include "tab_host.hpp"

#include <atomic>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

namespace zenlite::win {

inline constexpr UINT WM_ZEN_MEM_READY = WM_APP + 101;
inline constexpr ULONG_PTR kCopyDataOpenUrl = 0x5A454E31; // "ZEN1"

struct WinWorkspace {
    int id = 0;
    std::string name;
    std::string icon;
};

struct WinClosedTab {
    std::string url;
    std::string title;
    int workspace_id = 0;
};

class ShellWindow {
public:
    ShellWindow(HINSTANCE hinst,
                const std::string& profile_root_override = "",
                bool persist_session = true,
                bool cleanup_profile_on_exit = false);
    ~ShellWindow();

    bool create(const std::string& initial_url = "");
    void show(int nCmdShow = SW_SHOW);
    HWND hwnd() const { return hwnd_; }

    void open_url_in_new_tab(const std::string& url, bool switch_to = true);

    static constexpr const wchar_t* kWindowClass = L"ZenLiteBrowserMainWindow";
    static constexpr const wchar_t* kToastClass = L"ZenLiteToastOverlay";
    static constexpr const wchar_t* kFindClass = L"ZenLiteFindOverlay";

private:
    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND omnibox_edit_ = nullptr;
    HWND ntp_edit_ = nullptr;
    HWND toast_hwnd_ = nullptr;
    HWND find_popup_hwnd_ = nullptr;
    HWND find_edit_ = nullptr;
    HFONT ui_font_ = nullptr;
    HBRUSH edit_brush_dark_ = nullptr;
    HBRUSH edit_brush_light_ = nullptr;
    bool find_visible_ = false;
    bool fullscreen_ = false;
    bool persist_session_ = true;
    bool cleanup_profile_on_exit_ = false;
    std::string temp_profile_dir_;
    WINDOWPLACEMENT prev_placement_{sizeof(WINDOWPLACEMENT)};

    Storage storage_;
    BrowserConfig config_;
    AdBlockWin adblock_;
    EngineManager engine_;
    MemorySamplerWin mem_sampler_;
    D2DRenderer renderer_;

    std::vector<Bookmark> bookmarks_;
    std::vector<HistoryEntry> history_;
    std::vector<WinWorkspace> workspaces_;
    std::vector<std::unique_ptr<TabHost>> tabs_;
    std::vector<WinClosedTab> closed_tabs_;

    int next_tab_id_ = 1;
    int active_tab_id_ = -1;
    int active_workspace_id_ = 0;
    float sidebar_scroll_y_ = 0.0f;
    D2D1_POINT_2F hover_dip_{-1.0f, -1.0f};
    bool tracking_mouse_ = false;

    WinMemorySnapshot last_mem_;
    std::string toast_text_;
    int64_t last_web_activity_sec_ = 0;
    int64_t last_reclaim_sec_ = 0;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::atomic<bool> mem_sampling_{false};

    // Lifecycle & UI helpers
    void apply_dwm_attributes();
    void update_fonts_and_controls();
    void relayout();
    void reposition_overlays();
    void invalidate();
    void sync_edit_controls();
    void restore_or_seed_tabs(const std::string& initial_url);
    void save_session_now();

    // Tab management
    TabHost* find_tab(int tab_id);
    TabHost* active_tab();
    TabCallbacks make_tab_callbacks();
    int create_tab(const std::string& url, bool switch_to = true, bool pinned = false,
                   int workspace_id = -1, const std::string& title_override = "");
    void activate_tab(int tab_id);
    void wake_tab(TabHost* tab, bool make_visible);
    void close_tab(int tab_id);
    void reopen_closed_tab();
    void switch_workspace(int workspace_id);
    void switch_relative_tab(int delta);
    void navigate_active(const std::string& raw_input);
    void toggle_bookmark_current();
    void deep_purge_memory();
    void stop_engine_if_idle(bool force = false);
    void toggle_fullscreen(bool enter);
    void toggle_find_bar(bool show);

    // Memory monitoring & watchdog
    MemoryPolicyConfig current_policy_config() const;
    void trigger_memory_sample();
    void on_memory_snapshot_ready(const WinMemorySnapshot& snap,
                                  const WebViewProcessSnapshot& proc_snap);
    void apply_policy_decision(const PolicyDecision& decision, const WinMemorySnapshot& snap);

    // Menus & input
    void show_toast(const std::string& msg);
    void hide_toast();
    void show_tab_context_menu(int tab_id, POINT screen_pt);
    void show_bookmarks_menu(POINT screen_pt);
    void show_settings_menu(POINT screen_pt);
    bool handle_shortcut(UINT vkey, bool ctrl, bool shift, bool alt);
    void handle_left_click(float dip_x, float dip_y);
    void handle_middle_click(float dip_x, float dip_y);
    void handle_right_click(float dip_x, float dip_y);
    RenderModel build_render_model() const;

    // Window procedures
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK toast_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK find_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                               UINT_PTR id, DWORD_PTR ref_data);
};

} // namespace zenlite::win
