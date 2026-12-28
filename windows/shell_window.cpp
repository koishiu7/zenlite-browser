#include "shell_window.hpp"
#include "win_utils.hpp"
#include "../core/utils.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace zenlite::win {

namespace {

constexpr UINT kIdIconZenLite = 101;

constexpr UINT_PTR kTimerMemory = 1;
constexpr UINT_PTR kTimerClock = 2;
constexpr UINT_PTR kTimerToast = 3;
constexpr UINT_PTR kTimerStartupTrim = 4;

constexpr UINT_PTR kSubOmnibox = 101;
constexpr UINT_PTR kSubNtpEdit = 102;
constexpr UINT_PTR kSubFindEdit = 103;

// Tab context menu command IDs
constexpr UINT kCmdTabFreeze = 1001;
constexpr UINT kCmdTabDiscard = 1002;
constexpr UINT kCmdTabWake = 1003;
constexpr UINT kCmdTabPin = 1004;
constexpr UINT kCmdTabDup = 1005;
constexpr UINT kCmdTabClose = 1006;
constexpr UINT kCmdTabMoveWsBase = 1020;

// Settings menu command IDs
constexpr UINT kCmdProfExtreme = 2001;
constexpr UINT kCmdProfBalanced = 2002;
constexpr UINT kCmdProfRelaxed = 2003;
constexpr UINT kCmdToggleDark = 2010;
constexpr UINT kCmdToggleAdblock = 2011;
constexpr UINT kCmdToggleOomGuard = 2012;
constexpr UINT kCmdToggleWsSleep = 2013;
constexpr UINT kCmdSearchDdg = 2020;
constexpr UINT kCmdSearchGoogle = 2021;
constexpr UINT kCmdSearchBing = 2022;
constexpr UINT kCmdSearchBaidu = 2023;
constexpr UINT kCmdDeepPurge = 2030;
constexpr UINT kCmdStopEngine = 2031;

// Bookmarks & History menu command IDs
constexpr UINT kCmdBookmarkBase = 3000;
constexpr UINT kCmdHistoryBase = 3500;
constexpr UINT kCmdClearHistory = 3999;

struct MemSampleResult {
    WinMemorySnapshot mem;
    WebViewProcessSnapshot procs;
};

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmwaDarkMode = 20;
#else
constexpr DWORD kDwmwaDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr DWORD kDwmsbtMainWindowMica = 2;

} // namespace

ShellWindow::ShellWindow(HINSTANCE hinst,
                         const std::string& profile_root_override,
                         bool persist_session,
                         bool cleanup_profile_on_exit)
    : hinst_(hinst),
      persist_session_(persist_session),
      cleanup_profile_on_exit_(cleanup_profile_on_exit),
      temp_profile_dir_(profile_root_override),
      storage_(profile_root_override),
      adblock_(storage_.config_dir()),
      engine_(storage_.data_dir()) {
    config_ = storage_.load_config();
    bookmarks_ = storage_.load_bookmarks();
    history_ = storage_.load_history();
    workspaces_ = {
        {0, "工作", "◈"},
        {1, "开发", "⌘"},
        {2, "专注", "◐"}
    };

    edit_brush_dark_ = CreateSolidBrush(RGB(27, 29, 39));
    edit_brush_light_ = CreateSolidBrush(RGB(255, 255, 255));

    engine_.set_on_engine_exited([this]() {
        if (hwnd_ && IsWindow(hwnd_)) {
            show_toast("⚡ WebView2 引擎已完全释放（0 进程待机）");
            trigger_memory_sample();
        }
    });
}

ShellWindow::~ShellWindow() {
    alive_->store(false);
    save_session_now();
    tabs_.clear();
    engine_.stop_engine();
    if (toast_hwnd_) DestroyWindow(toast_hwnd_);
    if (find_popup_hwnd_) DestroyWindow(find_popup_hwnd_);
    if (ui_font_) DeleteObject(ui_font_);
    if (edit_brush_dark_) DeleteObject(edit_brush_dark_);
    if (edit_brush_light_) DeleteObject(edit_brush_light_);

    if (cleanup_profile_on_exit_ && !temp_profile_dir_.empty()) {
        std::error_code ec;
        fs::remove_all(fs::path(temp_profile_dir_), ec);
    }
}

bool ShellWindow::create(const std::string& initial_url) {
    HICON app_icon = LoadIconW(hinst_, MAKEINTRESOURCEW(kIdIconZenLite));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &ShellWindow::wnd_proc;
    wc.hInstance = hinst_;
    wc.hIcon = app_icon;
    wc.hIconSm = app_icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW twc{};
    twc.cbSize = sizeof(twc);
    twc.lpfnWndProc = &ShellWindow::toast_wnd_proc;
    twc.hInstance = hinst_;
    twc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    twc.lpszClassName = kToastClass;
    RegisterClassExW(&twc);

    WNDCLASSEXW fwc{};
    fwc.cbSize = sizeof(fwc);
    fwc.lpfnWndProc = &ShellWindow::find_wnd_proc;
    fwc.hInstance = hinst_;
    fwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    fwc.lpszClassName = kFindClass;
    RegisterClassExW(&fwc);

    // Compute DPI-aware initial window size clamped to 92% of primary monitor work area
    HDC screen_dc = GetDC(nullptr);
    int init_dpi = screen_dc ? GetDeviceCaps(screen_dc, LOGPIXELSX) : 96;
    if (screen_dc) ReleaseDC(nullptr, screen_dc);
    RECT work{0, 0, 1920, 1040};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int work_w = std::max<int>(800, work.right - work.left);
    int work_h = std::max<int>(600, work.bottom - work.top);
    int win_w = std::min<int>(static_cast<int>(work_w * 0.90), MulDiv(1180, init_dpi, 96));
    int win_h = std::min<int>(static_cast<int>(work_h * 0.90), MulDiv(760, init_dpi, 96));
    int win_x = work.left + std::max(0, (work_w - win_w) / 2);
    int win_y = work.top + std::max(0, (work_h - win_h) / 2);

    hwnd_ = CreateWindowExW(
        0,
        kWindowClass,
        L"ZenLite",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        win_x, win_y, win_w, win_h,
        nullptr, nullptr, hinst_, this);
    if (!hwnd_) return false;

    float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    renderer_.set_dpi(dpi);
    renderer_.init(hwnd_);
    apply_dwm_attributes();

    // Native EDIT controls (themed seamlessly inside Direct2D rounded pills)
    omnibox_edit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
        0, 0, 200, 22, hwnd_, nullptr, hinst_, nullptr);
    SetWindowSubclass(omnibox_edit_, &ShellWindow::edit_subclass_proc, kSubOmnibox,
                      reinterpret_cast<DWORD_PTR>(this));

    ntp_edit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
        0, 0, 200, 24, hwnd_, nullptr, hinst_, nullptr);
    SetWindowSubclass(ntp_edit_, &ShellWindow::edit_subclass_proc, kSubNtpEdit,
                      reinterpret_cast<DWORD_PTR>(this));

    // Owned click-through layered Toast popup (renders strictly ABOVE WebView2 HWND!)
    toast_hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kToastClass, L"",
        WS_POPUP,
        0, 0, 360, 36,
        hwnd_, nullptr, hinst_, this);
    if (toast_hwnd_) {
        SetLayeredWindowAttributes(toast_hwnd_, 0, 238, LWA_ALPHA);
    }

    // Owned Find-in-Page popup (renders strictly ABOVE WebView2 HWND!)
    find_popup_hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kFindClass, L"",
        WS_POPUP,
        0, 0, 260, 36,
        hwnd_, nullptr, hinst_, this);
    if (find_popup_hwnd_) {
        find_edit_ = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
            10, 6, 240, 24, find_popup_hwnd_, nullptr, hinst_, nullptr);
        SetWindowSubclass(find_edit_, &ShellWindow::edit_subclass_proc, kSubFindEdit,
                          reinterpret_cast<DWORD_PTR>(this));
    }

    SendMessageW(omnibox_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入网址或搜索内容..."));
    SendMessageW(ntp_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索内容，或直接输入网址..."));
    if (find_edit_) {
        SendMessageW(find_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"页内查找 (Enter 下一个 / Esc 关闭)"));
    }

    update_fonts_and_controls();
    restore_or_seed_tabs(initial_url);
    relayout();

    SetTimer(hwnd_, kTimerMemory, 5000, nullptr);
    SetTimer(hwnd_, kTimerClock, 15000, nullptr);
    // Reclaim one-time Direct2D/DirectWrite init pages so cold-start NTP drops to < 10 MB!
    SetTimer(hwnd_, kTimerStartupTrim, 1800, nullptr);
    trigger_memory_sample();

    if (!EngineManager::is_runtime_installed()) {
        show_toast("⚠ 未检测到 WebView2 Runtime，请安装 Evergreen WebView2 后访问网页");
    }
    return true;
}

void ShellWindow::show(int nCmdShow) {
    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    if (TabHost* t = active_tab(); t && t->state == TabLifecycleState::Ntp) {
        SetFocus(ntp_edit_);
    }
}

void ShellWindow::open_url_in_new_tab(const std::string& url, bool switch_to) {
    create_tab(resolve_input_to_url(url, config_.search_engine), switch_to, false, active_workspace_id_);
}

void ShellWindow::apply_dwm_attributes() {
    if (!hwnd_) return;
    BOOL dark = config_.dark_theme ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, kDwmwaDarkMode, &dark, sizeof(dark));
    DWORD backdrop = kDwmsbtMainWindowMica;
    DwmSetWindowAttribute(hwnd_, kDwmwaSystemBackdropType, &backdrop, sizeof(backdrop));
}

void ShellWindow::update_fonts_and_controls() {
    if (ui_font_) DeleteObject(ui_font_);
    int height = -MulDiv(10, static_cast<int>(renderer_.dpi()), 72);
    ui_font_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Variable Text");
    if (omnibox_edit_) SendMessageW(omnibox_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    if (ntp_edit_) SendMessageW(ntp_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    if (find_edit_) SendMessageW(find_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
}

void ShellWindow::reposition_overlays() {
    if (!hwnd_ || IsIconic(hwnd_)) {
        if (toast_hwnd_) ShowWindow(toast_hwnd_, SW_HIDE);
        if (find_popup_hwnd_) ShowWindow(find_popup_hwnd_, SW_HIDE);
        return;
    }

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    float scale = renderer_.dpi() / 96.0f;
    LayoutMetrics m = renderer_.compute_layout(w, h, config_.sidebar_visible && !fullscreen_);
    if (fullscreen_) m.viewport_px = rc;

    if (toast_hwnd_ && !toast_text_.empty()) {
        int tw = std::min<int>(static_cast<int>(420.0f * scale),
                               std::max<int>(200, (m.viewport_px.right - m.viewport_px.left) - 24));
        int th = static_cast<int>(36.0f * scale);
        POINT pt{};
        pt.x = (m.viewport_px.left + m.viewport_px.right - tw) / 2;
        pt.y = m.viewport_px.bottom - th - static_cast<int>(16.0f * scale);
        ClientToScreen(hwnd_, &pt);

        SetWindowPos(toast_hwnd_, HWND_TOP, pt.x, pt.y, tw, th, SWP_NOACTIVATE);
        HRGN rgn = CreateRoundRectRgn(0, 0, tw + 1, th + 1, static_cast<int>(18.0f * scale), static_cast<int>(18.0f * scale));
        SetWindowRgn(toast_hwnd_, rgn, TRUE);
        ShowWindow(toast_hwnd_, SW_SHOWNOACTIVATE);
        InvalidateRect(toast_hwnd_, nullptr, TRUE);
    }

    if (find_popup_hwnd_) {
        if (find_visible_) {
            int fw = static_cast<int>(264.0f * scale);
            int fh = static_cast<int>(38.0f * scale);
            POINT pt{};
            pt.x = std::max<int>(m.viewport_px.left + 12, m.viewport_px.right - fw - static_cast<int>(14.0f * scale));
            pt.y = m.viewport_px.top + static_cast<int>(12.0f * scale);
            ClientToScreen(hwnd_, &pt);
            SetWindowPos(find_popup_hwnd_, HWND_TOP, pt.x, pt.y, fw, fh, SWP_NOACTIVATE);
            HRGN rgn = CreateRoundRectRgn(0, 0, fw + 1, fh + 1, static_cast<int>(12.0f * scale), static_cast<int>(12.0f * scale));
            SetWindowRgn(find_popup_hwnd_, rgn, TRUE);
            if (find_edit_) {
                int pad = static_cast<int>(8.0f * scale);
                MoveWindow(find_edit_, pad, pad, fw - pad * 2, fh - pad * 2, TRUE);
            }
            ShowWindow(find_popup_hwnd_, SW_SHOWNOACTIVATE);
            InvalidateRect(find_popup_hwnd_, nullptr, TRUE);
        } else {
            ShowWindow(find_popup_hwnd_, SW_HIDE);
        }
    }
}

void ShellWindow::relayout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    renderer_.resize(w, h, renderer_.dpi());

    bool show_sidebar = config_.sidebar_visible && !fullscreen_;
    LayoutMetrics m = renderer_.compute_layout(w, h, show_sidebar);
    if (fullscreen_) {
        m.viewport_px = rc;
    }

    if (omnibox_edit_) {
        ShowWindow(omnibox_edit_, fullscreen_ ? SW_HIDE : SW_SHOW);
        MoveWindow(omnibox_edit_, m.omnibox_edit_px.left, m.omnibox_edit_px.top,
                   m.omnibox_edit_px.right - m.omnibox_edit_px.left,
                   m.omnibox_edit_px.bottom - m.omnibox_edit_px.top, TRUE);
    }

    TabHost* cur = active_tab();
    bool is_ntp = (!cur || cur->url == kNewTabUrl);
    if (ntp_edit_) {
        ShowWindow(ntp_edit_, (is_ntp && !fullscreen_) ? SW_SHOW : SW_HIDE);
        MoveWindow(ntp_edit_, m.ntp_edit_px.left, m.ntp_edit_px.top,
                   m.ntp_edit_px.right - m.ntp_edit_px.left,
                   m.ntp_edit_px.bottom - m.ntp_edit_px.top, TRUE);
    }

    for (auto& t : tabs_) {
        if (t->has_controller()) {
            t->set_bounds(m.viewport_px);
            t->set_visible(t->id == active_tab_id_ && !is_ntp);
            if (t->id == active_tab_id_ && !is_ntp) {
                t->notify_parent_position_changed();
            }
        }
    }
    reposition_overlays();
    invalidate();
}

void ShellWindow::invalidate() {
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ShellWindow::sync_edit_controls() {
    TabHost* t = active_tab();
    if (!t) return;
    std::string disp = (t->url == kNewTabUrl) ? "" : t->url;
    if (omnibox_edit_ && GetFocus() != omnibox_edit_) {
        SetWindowTextW(omnibox_edit_, utf8_to_wide(disp).c_str());
    }
    std::string wtitle = (t->title.empty() ? "ZenLite" : (t->title + " — ZenLite"));
    SetWindowTextW(hwnd_, utf8_to_wide(wtitle).c_str());
}

void ShellWindow::restore_or_seed_tabs(const std::string& initial_url) {
    if (config_.restore_session && persist_session_) {
        auto saved = storage_.load_session();
        if (!saved.empty()) {
            int active_id = -1;
            int max_ws = static_cast<int>(workspaces_.size()) - 1;
            for (const auto& st : saved) {
                int safe_ws = (st.workspace_id >= 0 && st.workspace_id <= max_ws) ? st.workspace_id : 0;
                // Restore all background tabs in T2 Discarded (0 MB) state!
                int id = create_tab(st.url, false, st.pinned, safe_ws, st.title);
                if (st.active) active_id = id;
            }
            // Preserve existing session and open CLI URL in a new active tab!
            if (!initial_url.empty()) {
                create_tab(resolve_input_to_url(initial_url, config_.search_engine),
                           true, false, active_workspace_id_);
                return;
            }
            if (active_id < 0 && !tabs_.empty()) active_id = tabs_.back()->id;
            if (active_id >= 0) {
                activate_tab(active_id);
                return;
            }
        }
    }

    create_tab("https://github.com", false, true, 0, "GitHub");
    create_tab("https://duckduckgo.com", false, true, 0, "DuckDuckGo");
    std::string start = initial_url.empty() ? kNewTabUrl : resolve_input_to_url(initial_url, config_.search_engine);
    create_tab(start, true, false, 0);
}

void ShellWindow::save_session_now() {
    if (!config_.restore_session || !persist_session_) return;
    std::vector<SessionTab> out;
    out.reserve(tabs_.size());
    for (const auto& t : tabs_) {
        out.push_back({t->url, t->title, t->workspace_id, t->pinned, t->id == active_tab_id_});
    }
    storage_.save_session(out);
}

TabHost* ShellWindow::find_tab(int tab_id) {
    for (auto& t : tabs_) {
        if (t->id == tab_id) return t.get();
    }
    return nullptr;
}

TabHost* ShellWindow::active_tab() {
    return find_tab(active_tab_id_);
}

TabCallbacks ShellWindow::make_tab_callbacks() {
    TabCallbacks cbs;
    cbs.on_state_changed = [this](int tid) {
        if (tid == active_tab_id_) sync_edit_controls();
        invalidate();
    };
    cbs.on_navigation_finished = [this](int tid, const std::string& url, const std::string& title) {
        if (persist_session_) storage_.append_history(history_, title, url);
        save_session_now();
        if (tid == active_tab_id_) sync_edit_controls();
        trigger_memory_sample();
    };
    cbs.on_new_tab_requested = [this](const std::string& url) {
        create_tab(url, true, false, active_workspace_id_);
    };
    cbs.on_toast = [this](const std::string& msg) { show_toast(msg); };
    cbs.on_accelerator = [this](UINT vkey, bool ctrl, bool shift, bool alt) {
        return handle_shortcut(vkey, ctrl, shift, alt);
    };
    cbs.on_fullscreen_changed = [this](bool fs) { toggle_fullscreen(fs); };
    return cbs;
}

int ShellWindow::create_tab(const std::string& url, bool switch_to, bool pinned,
                            int workspace_id, const std::string& title_override) {
    int ws = (workspace_id >= 0) ? workspace_id : active_workspace_id_;
    auto tab = std::make_unique<TabHost>(next_tab_id_++, ws, url, title_override, pinned);
    int id = tab->id;
    tabs_.push_back(std::move(tab));

    if (switch_to) {
        activate_tab(id);
    } else {
        invalidate();
        save_session_now();
    }
    return id;
}

void ShellWindow::wake_tab(TabHost* tab, bool make_visible) {
    if (!tab || tab->url == kNewTabUrl) return;
    last_web_activity_sec_ = static_cast<int64_t>(std::time(nullptr));

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    LayoutMetrics m = renderer_.compute_layout(
        static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
        static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
        config_.sidebar_visible && !fullscreen_);
    if (fullscreen_) m.viewport_px = rc;

    if (tab->has_controller()) {
        tab->resume(make_visible);
        tab->set_bounds(m.viewport_px);
        return;
    }

    int tid = tab->id;
    engine_.ensure_initialized(
        config_.memory_profile,
        [this, tid, make_visible, bounds = m.viewport_px](HRESULT hr, ICoreWebView2Environment* env) {
            if (FAILED(hr) || !env) {
                show_toast("⚠ 无法启动 WebView2（请确认已安装 Evergreen WebView2 Runtime）");
                return;
            }
            TabHost* t = find_tab(tid);
            if (!t || t->url == kNewTabUrl) return;
            t->attach_and_load(hwnd_, bounds, env, adblock_, config_.adblock_enabled,
                               config_.eco_mode, config_.dark_theme,
                               make_visible && (tid == active_tab_id_), make_tab_callbacks());
            invalidate();
        });
}

void ShellWindow::activate_tab(int tab_id) {
    TabHost* t = find_tab(tab_id);
    if (!t) return;

    if (TabHost* prev = active_tab(); prev && prev->id != tab_id && prev->has_controller()) {
        prev->set_visible(false);
        prev->last_active_sec = static_cast<int64_t>(std::time(nullptr));
    }

    if (!t->pinned && t->workspace_id != active_workspace_id_) {
        active_workspace_id_ = t->workspace_id;
    }

    active_tab_id_ = tab_id;
    t->last_active_sec = static_cast<int64_t>(std::time(nullptr));

    if (t->url != kNewTabUrl) {
        wake_tab(t, true);
    }

    relayout();
    sync_edit_controls();
    save_session_now();

    if (t->url == kNewTabUrl) {
        SetFocus(ntp_edit_);
    } else if (t->has_controller()) {
        t->focus();
    }
}

void ShellWindow::close_tab(int tab_id) {
    auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const auto& p) { return p->id == tab_id; });
    if (it == tabs_.end()) return;

    if ((*it)->url != kNewTabUrl) {
        closed_tabs_.push_back({(*it)->url, (*it)->title, (*it)->workspace_id});
        if (closed_tabs_.size() > 30) closed_tabs_.erase(closed_tabs_.begin());
    }

    bool was_active = (tab_id == active_tab_id_);
    int idx = static_cast<int>(it - tabs_.begin());
    (*it)->discard();
    tabs_.erase(it);
    MemorySamplerWin::trim_host_working_set();

    if (tabs_.empty()) {
        create_tab(kNewTabUrl, true, false, active_workspace_id_);
        return;
    }

    if (was_active) {
        int next_id = -1;
        for (int i = std::min(idx, static_cast<int>(tabs_.size()) - 1); i >= 0; --i) {
            if (tabs_[static_cast<size_t>(i)]->workspace_id == active_workspace_id_ ||
                tabs_[static_cast<size_t>(i)]->pinned) {
                next_id = tabs_[static_cast<size_t>(i)]->id;
                break;
            }
        }
        if (next_id < 0) next_id = tabs_.front()->id;
        activate_tab(next_id);
    } else {
        invalidate();
        save_session_now();
    }
    trigger_memory_sample();
}

void ShellWindow::reopen_closed_tab() {
    if (closed_tabs_.empty()) {
        show_toast("没有可恢复的已关闭标签页");
        return;
    }
    WinClosedTab ct = closed_tabs_.back();
    closed_tabs_.pop_back();
    create_tab(ct.url, true, false, ct.workspace_id, ct.title);
    show_toast("已恢复标签页: " + shorten_label(ct.title, 26));
}

void ShellWindow::switch_workspace(int workspace_id) {
    if (workspace_id == active_workspace_id_) return;
    int prev_ws = active_workspace_id_;
    active_workspace_id_ = workspace_id;
    sidebar_scroll_y_ = 0.0f;

    int target_id = -1;
    for (auto& t : tabs_) {
        if (!t->pinned && t->workspace_id == workspace_id) {
            target_id = t->id;
            break;
        }
    }
    if (target_id < 0) {
        create_tab(kNewTabUrl, true, false, workspace_id);
    } else {
        activate_tab(target_id);
    }

    if (config_.workspace_auto_sleep) {
        int frozen = 0;
        for (auto& t : tabs_) {
            if (!t->pinned && t->workspace_id == prev_ws && t->id != active_tab_id_ &&
                t->state == TabLifecycleState::Active) {
                if (t->freeze([this]() { invalidate(); })) frozen++;
            }
        }
        if (frozen > 0) {
            show_toast("切换工作区 · 自动冻结 " + std::to_string(frozen) + " 个后台标签");
        }
    }
    invalidate();
}

void ShellWindow::switch_relative_tab(int delta) {
    std::vector<int> ids;
    for (auto& t : tabs_) {
        if (t->pinned || t->workspace_id == active_workspace_id_) ids.push_back(t->id);
    }
    if (ids.size() <= 1) return;
    auto it = std::find(ids.begin(), ids.end(), active_tab_id_);
    int cur = (it != ids.end()) ? static_cast<int>(it - ids.begin()) : 0;
    int next = (cur + delta + static_cast<int>(ids.size())) % static_cast<int>(ids.size());
    activate_tab(ids[static_cast<size_t>(next)]);
}

void ShellWindow::navigate_active(const std::string& raw_input) {
    TabHost* t = active_tab();
    if (!t) return;
    std::string url = resolve_input_to_url(raw_input, config_.search_engine);

    if (url == kNewTabUrl) {
        t->navigate(kNewTabUrl);
        MemorySamplerWin::trim_host_working_set();
        relayout();
        sync_edit_controls();
        save_session_now();
        trigger_memory_sample();
        return;
    }

    t->url = url;
    if (!t->has_controller()) {
        wake_tab(t, true);
    } else {
        t->navigate(url);
    }
    relayout();
    sync_edit_controls();
}

void ShellWindow::toggle_bookmark_current() {
    TabHost* t = active_tab();
    if (!t || t->url == kNewTabUrl) return;
    auto it = std::find_if(bookmarks_.begin(), bookmarks_.end(),
                           [&](const Bookmark& b) { return b.url == t->url; });
    if (it != bookmarks_.end()) {
        bookmarks_.erase(it);
        show_toast("已取消收藏");
    } else {
        bookmarks_.push_back({t->title.empty() ? t->url : t->title, t->url});
        show_toast("★ 已收藏到书签");
    }
    storage_.save_bookmarks(bookmarks_);
    invalidate();
}

void ShellWindow::deep_purge_memory() {
    int discarded = 0;
    for (auto& t : tabs_) {
        if (t->id == active_tab_id_) continue;
        if (t->playing_audio && !t->muted) {
            t->set_low_memory_target(true);
            continue;
        }
        if (t->has_active_download) continue;
        if (t->discard()) discarded++;
    }

    stop_engine_if_idle(/*force=*/true);
    MemorySamplerWin::trim_host_working_set();

    show_toast(discarded > 0
                   ? ("⚡ 已丢弃 " + std::to_string(discarded) + " 个后台标签并压缩宿主工作集")
                   : "⚡ 已压缩宿主工作集并释放闲置内存");
    invalidate();
    trigger_memory_sample();
}

void ShellWindow::stop_engine_if_idle(bool force) {
    if (!engine_.is_ready()) return;
    for (const auto& t : tabs_) {
        if (t->has_controller()) return;
    }
    if (force || (last_web_activity_sec_ > 0 &&
                  static_cast<int64_t>(std::time(nullptr)) - last_web_activity_sec_ >=
                      current_policy_config().engine_stop_idle_sec)) {
        engine_.stop_engine();
        MemorySamplerWin::trim_host_working_set();
    }
}

void ShellWindow::toggle_fullscreen(bool enter) {
    if (fullscreen_ == enter) return;
    fullscreen_ = enter;
    DWORD style = static_cast<DWORD>(GetWindowLongW(hwnd_, GWL_STYLE));
    if (enter) {
        GetWindowPlacement(hwnd_, &prev_placement_);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(hwnd_, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd_, HWND_TOP,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &prev_placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    relayout();
}

void ShellWindow::toggle_find_bar(bool show) {
    find_visible_ = show;
    reposition_overlays();
    if (show && find_edit_) {
        SetFocus(find_edit_);
        SendMessageW(find_edit_, EM_SETSEL, 0, -1);
    } else {
        if (TabHost* t = active_tab()) {
            t->clear_find();
            if (t->has_controller()) t->focus();
        }
    }
}

MemoryPolicyConfig ShellWindow::current_policy_config() const {
    MemoryPolicyConfig cfg = MemoryPolicyConfig::windows_balanced();
    if (config_.memory_profile == MemoryProfile::Extreme) cfg = MemoryPolicyConfig::windows_extreme();
    else if (config_.memory_profile == MemoryProfile::Relaxed) cfg = MemoryPolicyConfig::windows_relaxed();
    cfg.sys_oom_guard = config_.sys_oom_guard;
    return cfg;
}

void ShellWindow::trigger_memory_sample() {
    if (mem_sampling_.exchange(true)) return;

    auto alive = alive_;
    HWND target_hwnd = hwnd_;
    engine_.query_processes([this, alive, target_hwnd](WebViewProcessSnapshot proc_snap) {
        if (!alive->load()) {
            mem_sampling_.store(false);
            return;
        }
        std::thread([this, alive, target_hwnd, ps = std::move(proc_snap)]() mutable {
            if (!alive->load()) return;
            auto* res = new MemSampleResult();
            res->mem = mem_sampler_.sample(ps.all_pids);
            res->procs = std::move(ps);
            if (!alive->load() || !PostMessageW(target_hwnd, WM_ZEN_MEM_READY, 0, reinterpret_cast<LPARAM>(res))) {
                delete res;
            }
        }).detach();
    });
}

void ShellWindow::on_memory_snapshot_ready(const WinMemorySnapshot& snap,
                                           const WebViewProcessSnapshot& proc_snap) {
    last_mem_ = snap;

    for (auto& t : tabs_) {
        t->estimated_mb = 0.0;
        if (!t->has_controller()) continue;
        for (const auto& [pid, uris] : proc_snap.renderer_uris) {
            for (const auto& u : uris) {
                if (u == t->url || (!u.empty() && t->url.rfind(u, 0) == 0)) {
                    auto it = snap.pid_mb.find(pid);
                    if (it != snap.pid_mb.end()) {
                        t->estimated_mb = it->second;
                    }
                    break;
                }
            }
            if (t->estimated_mb > 0.0) break;
        }
    }

    int64_t now = static_cast<int64_t>(std::time(nullptr));
    int live_count = 0;
    std::vector<TabPolicyInput> inputs;
    inputs.reserve(tabs_.size());
    for (const auto& t : tabs_) {
        if (t->state == TabLifecycleState::Active || t->state == TabLifecycleState::Frozen) {
            live_count++;
        }
        inputs.push_back({
            t->id,
            t->workspace_id,
            t->state,
            t->id == active_tab_id_,
            t->pinned,
            t->playing_audio,
            t->muted,
            t->has_active_download,
            false,
            t->last_active_sec,
            t->frozen_since_sec,
            t->estimated_mb
        });
    }
    if (live_count > 0) last_web_activity_sec_ = now;

    MemoryPolicySnapshot psnap;
    psnap.browser_mb = snap.total_browser_mb;
    psnap.sys_used_percent = snap.sys_used_percent;
    psnap.sys_available_mb = snap.sys_available_mb;
    psnap.sys_commit_percent = snap.sys_commit_percent;
    psnap.os_low_memory_event = snap.low_memory_event;
    psnap.now_sec = now;
    psnap.last_web_activity_sec = last_web_activity_sec_;

    PolicyDecision dec = evaluate_memory_policy(psnap, inputs, current_policy_config());
    apply_policy_decision(dec, snap);
    invalidate();
}

void ShellWindow::apply_policy_decision(const PolicyDecision& decision, const WinMemorySnapshot& snap) {
    if (decision.actions.empty()) return;

    int64_t now = static_cast<int64_t>(std::time(nullptr));
    bool pressure_reclaim = (decision.level >= PressureLevel::Moderate);
    if (pressure_reclaim && (now - last_reclaim_sec_ < 20)) {
        return;
    }

    int frozen = 0;
    int discarded = 0;
    bool stop_eng = false;
    bool trim_host = false;

    for (const auto& act : decision.actions) {
        switch (act.kind) {
            case PolicyActionKind::FreezeTab:
                if (TabHost* t = find_tab(act.tab_id); t && t->freeze([this]() { invalidate(); })) frozen++;
                break;
            case PolicyActionKind::SetLowMemoryTarget:
                if (TabHost* t = find_tab(act.tab_id)) t->set_low_memory_target(true);
                break;
            case PolicyActionKind::DiscardTab:
                if (TabHost* t = find_tab(act.tab_id); t && t->discard()) discarded++;
                break;
            case PolicyActionKind::StopEngine:
                stop_eng = true;
                break;
            case PolicyActionKind::TrimHostWorkingSet:
                trim_host = true;
                break;
        }
    }

    if (stop_eng) engine_.stop_engine();
    if (trim_host) MemorySamplerWin::trim_host_working_set();

    if (pressure_reclaim && (discarded > 0 || frozen > 0)) {
        last_reclaim_sec_ = now;
        std::string msg = "🛡 系统内存 " + std::to_string(static_cast<int>(snap.sys_used_percent)) + "% · ";
        if (discarded > 0) msg += "自动丢弃 " + std::to_string(discarded) + " 个后台标签";
        else msg += "自动冻结 " + std::to_string(frozen) + " 个后台标签";
        show_toast(msg);
    }
}

void ShellWindow::show_toast(const std::string& msg) {
    toast_text_ = msg;
    SetTimer(hwnd_, kTimerToast, 2600, nullptr);
    reposition_overlays();
}

void ShellWindow::hide_toast() {
    toast_text_.clear();
    if (toast_hwnd_) ShowWindow(toast_hwnd_, SW_HIDE);
}

void ShellWindow::show_tab_context_menu(int tab_id, POINT screen_pt) {
    TabHost* t = find_tab(tab_id);
    if (!t) return;
    HMENU menu = CreatePopupMenu();
    if (t->state == TabLifecycleState::Active && t->id != active_tab_id_) {
        AppendMenuW(menu, MF_STRING, kCmdTabFreeze, L"❄ 立即冻结 (T1 · 瞬时恢复)");
    }
    if (t->has_controller() && t->id != active_tab_id_) {
        AppendMenuW(menu, MF_STRING, kCmdTabDiscard, L"☾ 立即丢弃 (T2 · 0 MB)");
    }
    if (t->state == TabLifecycleState::Frozen || t->state == TabLifecycleState::Discarded) {
        AppendMenuW(menu, MF_STRING, kCmdTabWake, L"☀ 唤醒此标签");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTabPin,
                t->pinned ? L"📌 移出 Essentials" : L"📌 固定到 Essentials");
    AppendMenuW(menu, MF_STRING, kCmdTabDup, L"⧉ 复制标签页");
    for (const auto& ws : workspaces_) {
        if (ws.id != t->workspace_id) {
            std::wstring lbl = L"→ 移动到 " + utf8_to_wide(ws.icon + " " + ws.name);
            AppendMenuW(menu, MF_STRING, kCmdTabMoveWsBase + ws.id, lbl.c_str());
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTabClose, L"✕ 关闭标签页");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd == kCmdTabFreeze) {
        if (t->freeze([this]() { invalidate(); })) show_toast("❄ 标签已冻结（切回瞬时恢复）");
    } else if (cmd == kCmdTabDiscard) {
        if (t->discard()) {
            MemorySamplerWin::trim_host_working_set();
            show_toast("☾ 标签已丢弃，渲染进程已释放");
        }
    } else if (cmd == kCmdTabWake) {
        activate_tab(tab_id);
    } else if (cmd == kCmdTabPin) {
        t->pinned = !t->pinned;
        save_session_now();
    } else if (cmd == kCmdTabDup) {
        create_tab(t->url, true, false, t->workspace_id);
    } else if (cmd == kCmdTabClose) {
        close_tab(tab_id);
    } else if (cmd >= kCmdTabMoveWsBase && cmd < kCmdTabMoveWsBase + 10) {
        t->pinned = false;
        t->workspace_id = static_cast<int>(cmd - kCmdTabMoveWsBase);
        save_session_now();
    }
    invalidate();
}

void ShellWindow::show_bookmarks_menu(POINT screen_pt) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"★ 书签收藏");
    if (bookmarks_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"  (暂无书签，按 Ctrl+D 收藏)");
    } else {
        size_t lim = std::min<size_t>(bookmarks_.size(), 25);
        for (size_t i = 0; i < lim; ++i) {
            std::wstring lbl = utf8_to_wide("  " + shorten_label(bookmarks_[i].title, 42));
            AppendMenuW(menu, MF_STRING, kCmdBookmarkBase + static_cast<UINT>(i), lbl.c_str());
        }
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"🕒 最近访问");
    if (history_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"  (暂无历史记录)");
    } else {
        size_t lim = std::min<size_t>(history_.size(), 10);
        for (size_t i = 0; i < lim; ++i) {
            std::wstring lbl = utf8_to_wide("  " + shorten_label(history_[i].title, 42));
            AppendMenuW(menu, MF_STRING, kCmdHistoryBase + static_cast<UINT>(i), lbl.c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdClearHistory, L"🧹 清空浏览历史");
    }

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd >= kCmdBookmarkBase && cmd < kCmdBookmarkBase + bookmarks_.size()) {
        navigate_active(bookmarks_[cmd - kCmdBookmarkBase].url);
    } else if (cmd >= kCmdHistoryBase && cmd < kCmdHistoryBase + history_.size()) {
        navigate_active(history_[cmd - kCmdHistoryBase].url);
    } else if (cmd == kCmdClearHistory) {
        storage_.clear_history(history_);
        show_toast("🧹 已清空浏览历史");
    }
}

void ShellWindow::show_settings_menu(POINT screen_pt) {
    HMENU menu = CreatePopupMenu();
    auto check_flag = [](bool b) -> UINT { return MF_STRING | (b ? MF_CHECKED : MF_UNCHECKED); };

    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Extreme),
                kCmdProfExtreme, L"⚡ 极致省内存 (≤450 MB / 3页)");
    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Balanced),
                kCmdProfBalanced, L"⚡ 均衡模式 (≤800 MB / 6页)");
    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Relaxed),
                kCmdProfRelaxed, L"⚡ 流畅模式 (≤1.4 GB / 不限)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check_flag(config_.sys_oom_guard), kCmdToggleOomGuard, L"🛡 系统高内存自动保护 (RAM≥88%)");
    AppendMenuW(menu, check_flag(config_.adblock_enabled), kCmdToggleAdblock, L"🛡 广告与追踪器拦截 (Strict + 域名)");
    AppendMenuW(menu, check_flag(config_.workspace_auto_sleep), kCmdToggleWsSleep, L"☾ 切换工作区自动冻结旧标签");
    AppendMenuW(menu, check_flag(config_.dark_theme), kCmdToggleDark, L"🌙 深色模式 (Zen Obsidian)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check_flag(config_.search_engine == "duckduckgo"), kCmdSearchDdg, L"🔍 搜索: DuckDuckGo");
    AppendMenuW(menu, check_flag(config_.search_engine == "google"), kCmdSearchGoogle, L"🔍 搜索: Google");
    AppendMenuW(menu, check_flag(config_.search_engine == "bing"), kCmdSearchBing, L"🔍 搜索: Bing");
    AppendMenuW(menu, check_flag(config_.search_engine == "baidu"), kCmdSearchBaidu, L"🔍 搜索: 百度");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdDeepPurge, L"⚡ 一键深度释放内存 (Ctrl+Shift+S)");
    AppendMenuW(menu, MF_STRING, kCmdStopEngine, L"⏹ 释放全部网页并停机引擎 (T3)");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdProfExtreme:
            config_.memory_profile = MemoryProfile::Extreme;
            storage_.save_config(config_);
            show_toast("⚡ 已切换为极致省内存策略 (≤450 MB)");
            break;
        case kCmdProfBalanced:
            config_.memory_profile = MemoryProfile::Balanced;
            storage_.save_config(config_);
            show_toast("⚡ 已切换为均衡策略 (≤800 MB)");
            break;
        case kCmdProfRelaxed:
            config_.memory_profile = MemoryProfile::Relaxed;
            storage_.save_config(config_);
            show_toast("⚡ 已切换为流畅策略 (≤1.4 GB)");
            break;
        case kCmdToggleOomGuard:
            config_.sys_oom_guard = !config_.sys_oom_guard;
            storage_.save_config(config_);
            break;
        case kCmdToggleAdblock:
            config_.adblock_enabled = !config_.adblock_enabled;
            storage_.save_config(config_);
            for (auto& t : tabs_) t->set_tracking_prevention(config_.adblock_enabled);
            show_toast(config_.adblock_enabled ? "🛡 已开启严格追踪防护与广告拦截" : "🛡 已暂停广告拦截");
            break;
        case kCmdToggleWsSleep:
            config_.workspace_auto_sleep = !config_.workspace_auto_sleep;
            storage_.save_config(config_);
            break;
        case kCmdToggleDark:
            config_.dark_theme = !config_.dark_theme;
            storage_.save_config(config_);
            apply_dwm_attributes();
            break;
        case kCmdSearchDdg: config_.search_engine = "duckduckgo"; storage_.save_config(config_); break;
        case kCmdSearchGoogle: config_.search_engine = "google"; storage_.save_config(config_); break;
        case kCmdSearchBing: config_.search_engine = "bing"; storage_.save_config(config_); break;
        case kCmdSearchBaidu: config_.search_engine = "baidu"; storage_.save_config(config_); break;
        case kCmdDeepPurge: deep_purge_memory(); break;
        case kCmdStopEngine:
            for (auto& t : tabs_) t->discard();
            if (TabHost* cur = active_tab(); cur && cur->url != kNewTabUrl) {
                create_tab(kNewTabUrl, true, false, active_workspace_id_);
            }
            engine_.stop_engine();
            MemorySamplerWin::trim_host_working_set();
            show_toast("⏹ 已进入 T3 停机状态（0 WebView2 进程）");
            break;
        default: break;
    }
    invalidate();
}

bool ShellWindow::handle_shortcut(UINT vkey, bool ctrl, bool shift, bool alt) {
    if (vkey == VK_ESCAPE) {
        if (find_visible_) { toggle_find_bar(false); return true; }
        if (fullscreen_) { toggle_fullscreen(false); return true; }
        return false;
    }
    if (vkey == VK_F5) { if (TabHost* t = active_tab()) t->reload_or_stop(); return true; }
    if (vkey == VK_F11) { toggle_fullscreen(!fullscreen_); return true; }
    if (vkey == VK_F12) { if (TabHost* t = active_tab()) t->open_devtools(); return true; }

    if (alt && !ctrl) {
        if (vkey == VK_LEFT) { if (TabHost* t = active_tab()) t->go_back(); return true; }
        if (vkey == VK_RIGHT) { if (TabHost* t = active_tab()) t->go_forward(); return true; }
        if (vkey == 'D') {
            SetFocus(omnibox_edit_);
            SendMessageW(omnibox_edit_, EM_SETSEL, 0, -1);
            return true;
        }
    }
    if (!ctrl) return false;

    if (shift) {
        if (vkey == 'T') { reopen_closed_tab(); return true; }
        if (vkey == 'S') { deep_purge_memory(); return true; }
        if (vkey == 'I') { if (TabHost* t = active_tab()) t->open_devtools(); return true; }
        if (vkey == VK_TAB) { switch_relative_tab(-1); return true; }
    }
    if (alt && vkey == 'C') {
        config_.sidebar_visible = !config_.sidebar_visible;
        storage_.save_config(config_);
        relayout();
        return true;
    }

    switch (vkey) {
        case 'T': create_tab(kNewTabUrl, true, false, active_workspace_id_); return true;
        case 'W': if (active_tab_id_ >= 0) close_tab(active_tab_id_); return true;
        case 'L':
            SetFocus(omnibox_edit_);
            SendMessageW(omnibox_edit_, EM_SETSEL, 0, -1);
            return true;
        case 'B':
            config_.sidebar_visible = !config_.sidebar_visible;
            storage_.save_config(config_);
            relayout();
            return true;
        case 'F': toggle_find_bar(true); return true;
        case 'R': if (TabHost* t = active_tab()) t->reload_or_stop(); return true;
        case 'D': toggle_bookmark_current(); return true;
        case VK_TAB: switch_relative_tab(1); return true;
        case VK_OEM_PLUS: case VK_ADD: if (TabHost* t = active_tab()) t->adjust_zoom(0.1); return true;
        case VK_OEM_MINUS: case VK_SUBTRACT: if (TabHost* t = active_tab()) t->adjust_zoom(-0.1); return true;
        case '0': if (TabHost* t = active_tab()) t->adjust_zoom(0.0, true); return true;
        default: break;
    }

    if (vkey >= '1' && vkey <= '9') {
        int idx = static_cast<int>(vkey - '1');
        std::vector<int> ordered;
        for (auto& t : tabs_) if (t->pinned) ordered.push_back(t->id);
        for (auto& t : tabs_) if (!t->pinned && t->workspace_id == active_workspace_id_) ordered.push_back(t->id);
        if (idx >= 0 && idx < static_cast<int>(ordered.size())) {
            activate_tab(ordered[static_cast<size_t>(idx)]);
            return true;
        }
    }
    return false;
}

void ShellWindow::handle_left_click(float dip_x, float dip_y) {
    HitTarget hit = renderer_.hit_test(dip_x, dip_y);
    static const char* kQuickUrls[] = {
        "https://github.com",
        "https://duckduckgo.com",
        "https://zh.wikipedia.org",
        "https://news.ycombinator.com"
    };

    switch (hit.kind) {
        case HitRegionKind::BtnSidebar:
            config_.sidebar_visible = !config_.sidebar_visible;
            storage_.save_config(config_);
            relayout();
            break;
        case HitRegionKind::BtnBack:
            if (TabHost* t = active_tab()) t->go_back();
            break;
        case HitRegionKind::BtnForward:
            if (TabHost* t = active_tab()) t->go_forward();
            break;
        case HitRegionKind::BtnReload:
            if (TabHost* t = active_tab()) t->reload_or_stop();
            break;
        case HitRegionKind::BtnBookmark:
            toggle_bookmark_current();
            break;
        case HitRegionKind::BtnRamPill:
        case HitRegionKind::BtnPurge:
            deep_purge_memory();
            break;
        case HitRegionKind::BtnShield:
            config_.adblock_enabled = !config_.adblock_enabled;
            storage_.save_config(config_);
            for (auto& t : tabs_) t->set_tracking_prevention(config_.adblock_enabled);
            show_toast(config_.adblock_enabled ? "🛡 已开启广告与追踪器拦截" : "🛡 已暂停广告拦截");
            invalidate();
            break;
        case HitRegionKind::BtnBookmarksMenu: {
            POINT pt{};
            GetCursorPos(&pt);
            show_bookmarks_menu(pt);
            break;
        }
        case HitRegionKind::BtnSettings: {
            POINT pt{};
            GetCursorPos(&pt);
            show_settings_menu(pt);
            break;
        }
        case HitRegionKind::TabItem:
        case HitRegionKind::EssentialTile:
            activate_tab(hit.id);
            break;
        case HitRegionKind::TabClose:
            close_tab(hit.id);
            break;
        case HitRegionKind::TabMute:
            if (TabHost* t = find_tab(hit.id)) {
                t->toggle_mute();
                invalidate();
            }
            break;
        case HitRegionKind::BtnNewTab:
            create_tab(kNewTabUrl, true, false, active_workspace_id_);
            break;
        case HitRegionKind::WorkspaceBtn:
            switch_workspace(hit.id);
            break;
        case HitRegionKind::NtpTile:
            if (hit.id >= 0 && hit.id < 4) navigate_active(kQuickUrls[hit.id]);
            break;
        case HitRegionKind::NtpGoBtn: {
            wchar_t buf[2048]{};
            GetWindowTextW(ntp_edit_, buf, 2048);
            std::string q = wide_cstr_to_utf8(buf);
            if (!q.empty()) {
                SetWindowTextW(ntp_edit_, L"");
                navigate_active(q);
            }
            break;
        }
        default: break;
    }
}

void ShellWindow::handle_middle_click(float dip_x, float dip_y) {
    HitTarget hit = renderer_.hit_test(dip_x, dip_y);
    if (hit.kind == HitRegionKind::TabItem || hit.kind == HitRegionKind::EssentialTile) {
        close_tab(hit.id);
    }
}

void ShellWindow::handle_right_click(float dip_x, float dip_y) {
    HitTarget hit = renderer_.hit_test(dip_x, dip_y);
    if (hit.kind == HitRegionKind::TabItem || hit.kind == HitRegionKind::EssentialTile) {
        POINT pt{};
        GetCursorPos(&pt);
        show_tab_context_menu(hit.id, pt);
    }
}

RenderModel ShellWindow::build_render_model() const {
    RenderModel m;
    m.dark_theme = config_.dark_theme;
    m.accent = config_.accent;
    m.sidebar_visible = config_.sidebar_visible && !fullscreen_;
    m.adblock_enabled = config_.adblock_enabled;
    m.engine_running = engine_.is_ready();
    m.budget_mb = current_policy_config().browser_budget_mb;
    m.mem = last_mem_;
    m.sidebar_scroll_y = sidebar_scroll_y_;
    m.hover_dip = hover_dip_;

    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char cbuf[16];
    std::snprintf(cbuf, sizeof(cbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    m.clock_text = cbuf;

    for (const auto& ws : workspaces_) {
        m.workspaces.push_back({ws.id, ws.icon, ws.name, ws.id == active_workspace_id_});
    }

    for (const auto& t : tabs_) {
        if (t->state == TabLifecycleState::Active) m.active_tabs++;
        else if (t->state == TabLifecycleState::Frozen) m.frozen_tabs++;
        else if (t->state == TabLifecycleState::Discarded) m.discarded_tabs++;

        if (t->id == active_tab_id_) {
            m.is_ntp = (t->url == kNewTabUrl);
            m.can_back = t->can_go_back();
            m.can_forward = t->can_go_forward();
            m.is_loading = t->is_loading;
            m.bookmarked = storage_.is_bookmarked(bookmarks_, t->url);
        }

        if (t->pinned || t->workspace_id == active_workspace_id_) {
            m.tabs.push_back({
                t->id, t->workspace_id, t->url, t->title,
                t->pinned, t->id == active_tab_id_,
                t->playing_audio, t->muted,
                t->estimated_mb, t->state
            });
        }
    }
    return m;
}

LRESULT CALLBACK ShellWindow::toast_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<ShellWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_PAINT && self) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);

        COLORREF bg_col = self->config_.dark_theme ? RGB(25, 28, 38) : RGB(255, 255, 255);
        COLORREF fg_col = self->config_.dark_theme ? RGB(236, 238, 244) : RGB(24, 26, 32);
        COLORREF bd_col = RGB(124, 127, 245);

        HBRUSH bg = CreateSolidBrush(bg_col);
        HPEN pen = CreatePen(PS_SOLID, 2, bd_col);
        HGDIOBJ old_b = SelectObject(hdc, bg);
        HGDIOBJ old_p = SelectObject(hdc, pen);
        int rad = static_cast<int>(18.0f * (self->renderer_.dpi() / 96.0f));
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);
        SelectObject(hdc, old_b);
        SelectObject(hdc, old_p);
        DeleteObject(bg);
        DeleteObject(pen);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, fg_col);
        HGDIOBJ old_f = self->ui_font_ ? SelectObject(hdc, self->ui_font_) : nullptr;
        std::wstring wtxt = utf8_to_wide(self->toast_text_);
        DrawTextW(hdc, wtxt.c_str(), static_cast<int>(wtxt.size()), &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (old_f) SelectObject(hdc, old_f);

        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK ShellWindow::find_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<ShellWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_PAINT && self) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(self->config_.dark_theme ? RGB(27, 29, 39) : RGB(255, 255, 255));
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(124, 127, 245));
        HGDIOBJ old_b = SelectObject(hdc, bg);
        HGDIOBJ old_p = SelectObject(hdc, pen);
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 12, 12);
        SelectObject(hdc, old_b);
        SelectObject(hdc, old_p);
        DeleteObject(bg);
        DeleteObject(pen);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_CTLCOLOREDIT && self) {
        HDC hdc = reinterpret_cast<HDC>(wp);
        if (self->config_.dark_theme) {
            SetTextColor(hdc, RGB(236, 238, 244));
            SetBkColor(hdc, RGB(27, 29, 39));
            return reinterpret_cast<LRESULT>(self->edit_brush_dark_);
        }
        SetTextColor(hdc, RGB(24, 26, 32));
        SetBkColor(hdc, RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(self->edit_brush_light_);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK ShellWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ShellWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ShellWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ShellWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handle_message(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT ShellWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    float scale = renderer_.dpi() / 96.0f;

    switch (msg) {
        case WM_MOVE:
            reposition_overlays();
            if (TabHost* t = active_tab(); t && t->has_controller()) {
                t->notify_parent_position_changed();
            }
            return 0;

        case WM_SIZE:
            if (wp == SIZE_MINIMIZED) {
                if (toast_hwnd_) ShowWindow(toast_hwnd_, SW_HIDE);
                if (find_popup_hwnd_) ShowWindow(find_popup_hwnd_, SW_HIDE);
            } else {
                relayout();
            }
            return 0;

        case WM_DPICHANGED: {
            float new_dpi = static_cast<float>(HIWORD(wp));
            renderer_.set_dpi(new_dpi);
            update_fonts_and_controls();
            auto* suggested = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            relayout();
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            renderer_.render(build_render_model());
            sidebar_scroll_y_ = std::clamp(sidebar_scroll_y_, 0.0f, renderer_.max_sidebar_scroll());
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            if (config_.dark_theme) {
                SetTextColor(hdc, RGB(236, 238, 244));
                SetBkColor(hdc, RGB(27, 29, 39));
                return reinterpret_cast<LRESULT>(edit_brush_dark_);
            }
            SetTextColor(hdc, RGB(24, 26, 32));
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(edit_brush_light_);
        }

        case WM_MOUSEMOVE: {
            hover_dip_ = D2D1::Point2F(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
            if (!tracking_mouse_) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&tme);
                tracking_mouse_ = true;
            }
            invalidate();
            return 0;
        }

        case WM_MOUSELEAVE:
            tracking_mouse_ = false;
            hover_dip_ = {-1.0f, -1.0f};
            invalidate();
            return 0;

        case WM_LBUTTONDOWN:
            handle_left_click(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
            return 0;

        case WM_MBUTTONDOWN:
            handle_middle_click(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
            return 0;

        case WM_RBUTTONUP:
            handle_right_click(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
            return 0;

        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            if (config_.sidebar_visible && (pt.x / scale) < D2DRenderer::kSidebarDip) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                sidebar_scroll_y_ = std::clamp(
                    sidebar_scroll_y_ - (delta / 120.0f) * 40.0f,
                    0.0f,
                    renderer_.max_sidebar_scroll());
                invalidate();
                return 0;
            }
            break;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (handle_shortcut(static_cast<UINT>(wp), ctrl, shift, alt)) return 0;
            break;
        }

        case WM_TIMER:
            if (wp == kTimerMemory) {
                trigger_memory_sample();
            } else if (wp == kTimerClock) {
                invalidate();
            } else if (wp == kTimerToast) {
                KillTimer(hwnd_, kTimerToast);
                hide_toast();
            } else if (wp == kTimerStartupTrim) {
                KillTimer(hwnd_, kTimerStartupTrim);
                if (!engine_.is_ready()) {
                    MemorySamplerWin::trim_host_working_set();
                    trigger_memory_sample();
                }
            }
            return 0;

        case WM_ZEN_MEM_READY: {
            mem_sampling_.store(false);
            std::unique_ptr<MemSampleResult> res(reinterpret_cast<MemSampleResult*>(lp));
            if (res) on_memory_snapshot_ready(res->mem, res->procs);
            return 0;
        }

        case WM_COPYDATA: {
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == kCopyDataOpenUrl && cds->lpData && cds->cbData > 0) {
                std::string url(static_cast<const char*>(cds->lpData), cds->cbData);
                if (!url.empty() && url.back() == '\0') url.pop_back();
                if (!url.empty()) open_url_in_new_tab(url, true);
                if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
                SetForegroundWindow(hwnd_);
                return TRUE;
            }
            break;
        }

        case WM_CLOSE:
            save_session_now();
            DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd_, kTimerMemory);
            KillTimer(hwnd_, kTimerClock);
            KillTimer(hwnd_, kTimerToast);
            KillTimer(hwnd_, kTimerStartupTrim);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd_, msg, wp, lp);
}

LRESULT CALLBACK ShellWindow::edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                                 UINT_PTR id, DWORD_PTR ref_data) {
    auto* self = reinterpret_cast<ShellWindow*>(ref_data);
    if (msg == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

        if (ctrl && wp == 'A') {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if (wp == VK_RETURN) {
            wchar_t buf[2048]{};
            GetWindowTextW(hwnd, buf, 2048);
            std::string txt = wide_cstr_to_utf8(buf);
            if (id == kSubOmnibox) {
                self->navigate_active(txt);
            } else if (id == kSubNtpEdit) {
                SetWindowTextW(hwnd, L"");
                self->navigate_active(txt);
            } else if (id == kSubFindEdit) {
                if (TabHost* t = self->active_tab()) t->find_in_page(txt, shift);
            }
            return 0;
        }
        if (wp == VK_ESCAPE) {
            if (id == kSubFindEdit) self->toggle_find_bar(false);
            else if (TabHost* t = self->active_tab(); t && t->has_controller()) t->focus();
            return 0;
        }
        if (ctrl && (wp == 'T' || wp == 'W' || wp == 'B' || wp == 'L' || wp == 'F' ||
                     wp == 'R' || wp == 'D' || (shift && wp == 'S') || wp == VK_TAB)) {
            if (self->handle_shortcut(static_cast<UINT>(wp), ctrl, shift, alt)) return 0;
        }
    }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

} // namespace zenlite::win
