#include "shell_window.hpp"
#include "win_utils.hpp"
#include "../core/import_export.hpp"
#include "../core/utils.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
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
constexpr UINT_PTR kSubQuickEdit = 104;

// Tab context menu command IDs
constexpr UINT kCmdTabSplit = 1000;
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
constexpr UINT kCmdDownloadsDialog = 2027;
constexpr UINT kCmdDownloadsFolder = 2028;
constexpr UINT kCmdNewWindow = 2029;
constexpr UINT kCmdIncognitoWindow = 2028;
constexpr UINT kCmdDeepPurge = 2030;
constexpr UINT kCmdStopEngine = 2031;
constexpr UINT kCmdReloadUserScripts = 2032;
constexpr UINT kCmdOpenUserScripts = 2033;
constexpr UINT kCmdOpenDownloads = 2034;

// Bookmarks & History menu command IDs
constexpr UINT kCmdBookmarkBase = 3000;
constexpr UINT kCmdHistoryBase = 3500;
constexpr UINT kCmdImportBookmarks = 3997;
constexpr UINT kCmdExportBookmarks = 3998;
constexpr UINT kCmdClearHistory = 3999;

// Downloads menu command IDs
constexpr UINT kCmdDownloadBase = 4000;
constexpr UINT kCmdDownloadOpenDir = 4998;
constexpr UINT kCmdDownloadClear = 4999;

struct MemSampleResult {
    WinMemorySnapshot mem;
    WebViewProcessSnapshot procs;
};

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmwaDarkMode = 20;
#else
constexpr DWORD kDwmwaDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwcpRound = 2;
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr DWORD kDwmsbtMainWindowMica = 2;

} // namespace

ShellWindow::ShellWindow(HINSTANCE hinst,
                         const std::string& profile_root_override,
                         bool persist_session,
                         bool cleanup_profile_on_exit,
                         bool incognito)
    : hinst_(hinst),
      persist_session_(persist_session && !incognito),
      cleanup_profile_on_exit_(cleanup_profile_on_exit),
      incognito_(incognito),
      temp_profile_dir_(profile_root_override),
      storage_(profile_root_override),
      adblock_(storage_.config_dir()),
      engine_(storage_.data_dir()) {
    config_ = storage_.load_config();
    adblock_.set_enabled(config_.adblock_enabled);
    bookmarks_ = storage_.load_bookmarks();
    if (!incognito_) {
        history_ = storage_.load_history();
    }
    userscripts_ = load_userscripts_from_dir((fs::path(storage_.config_dir()) / "userscripts").string());
    workspaces_ = {
        {0, "工作", "◈"},
        {1, "开发", "⌘"},
        {2, "专注", "◐"}
    };

    edit_brush_dark_ = CreateSolidBrush(RGB(28, 30, 39));
    edit_brush_light_ = CreateSolidBrush(RGB(255, 255, 255));

    engine_.set_on_engine_exited([this]() {
        if (hwnd_ && IsWindow(hwnd_)) {
            show_toast("WebView2 引擎已完全释放（0 进程待机）");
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
    if (quick_hwnd_) DestroyWindow(quick_hwnd_);
    if (ui_font_) DeleteObject(ui_font_);
    if (ui_bold_font_) DeleteObject(ui_bold_font_);
    if (ui_small_font_) DeleteObject(ui_small_font_);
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
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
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

    WNDCLASSEXW qwc{};
    qwc.cbSize = sizeof(qwc);
    qwc.lpfnWndProc = &ShellWindow::quick_wnd_proc;
    qwc.hInstance = hinst_;
    qwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    qwc.lpszClassName = kQuickClass;
    RegisterClassExW(&qwc);

    // DPI-aware initial size clamped to 92% of primary monitor work area
    HDC screen_dc = GetDC(nullptr);
    int init_dpi = screen_dc ? GetDeviceCaps(screen_dc, LOGPIXELSX) : 96;
    if (screen_dc) ReleaseDC(nullptr, screen_dc);
    RECT work{0, 0, 1920, 1040};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int work_w = std::max<int>(800, work.right - work.left);
    int work_h = std::max<int>(600, work.bottom - work.top);
    int win_w = std::min<int>(static_cast<int>(work_w * 0.90), MulDiv(1240, init_dpi, 96));
    int win_h = std::min<int>(static_cast<int>(work_h * 0.90), MulDiv(780, init_dpi, 96));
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

    // Trigger WM_NCCALCSIZE for frameless Zen integrated caption bar
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    renderer_.set_dpi(dpi);
    renderer_.init(hwnd_);
    apply_dwm_attributes();

    omnibox_edit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
        0, 0, 180, 20, hwnd_, nullptr, hinst_, nullptr);
    SetWindowSubclass(omnibox_edit_, &ShellWindow::edit_subclass_proc, kSubOmnibox,
                      reinterpret_cast<DWORD_PTR>(this));

    ntp_edit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
        0, 0, 200, 24, hwnd_, nullptr, hinst_, nullptr);
    SetWindowSubclass(ntp_edit_, &ShellWindow::edit_subclass_proc, kSubNtpEdit,
                      reinterpret_cast<DWORD_PTR>(this));

    // Owned click-through layered Toast popup (always above WebView2!)
    toast_hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kToastClass, L"", WS_POPUP,
        0, 0, 360, 36, hwnd_, nullptr, hinst_, this);
    if (toast_hwnd_) SetLayeredWindowAttributes(toast_hwnd_, 0, 240, LWA_ALPHA);

    // Owned Find-in-Page popup (always above WebView2!)
    find_popup_hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW, kFindClass, L"", WS_POPUP,
        0, 0, 260, 36, hwnd_, nullptr, hinst_, this);
    if (find_popup_hwnd_) {
        find_edit_ = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
            10, 6, 240, 24, find_popup_hwnd_, nullptr, hinst_, nullptr);
        SetWindowSubclass(find_edit_, &ShellWindow::edit_subclass_proc, kSubFindEdit,
                          reinterpret_cast<DWORD_PTR>(this));
    }

    // Owned Zen Quick Switcher Command Palette (Ctrl+K — always above WebView2!)
    quick_hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW, kQuickClass, L"", WS_POPUP,
        0, 0, 560, 420, hwnd_, nullptr, hinst_, this);
    if (quick_hwnd_) {
        quick_edit_ = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
            16, 14, 520, 26, quick_hwnd_, nullptr, hinst_, nullptr);
        SetWindowSubclass(quick_edit_, &ShellWindow::edit_subclass_proc, kSubQuickEdit,
                          reinterpret_cast<DWORD_PTR>(this));
    }

    SendMessageW(omnibox_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索或输入网址..."));
    SendMessageW(ntp_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索内容，或直接输入网址..."));
    if (find_edit_) {
        SendMessageW(find_edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"页内查找 (Enter 下一个 / Esc 关闭)"));
    }
    if (quick_edit_) {
        SendMessageW(quick_edit_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"快速切换标签 / 书签 / 历史（Shift+Enter 分屏打开）..."));
    }

    update_fonts_and_controls();
    restore_or_seed_tabs(initial_url);
    relayout();

    SetTimer(hwnd_, kTimerMemory, 5000, nullptr);
    SetTimer(hwnd_, kTimerClock, 15000, nullptr);
    SetTimer(hwnd_, kTimerStartupTrim, 1800, nullptr);
    trigger_memory_sample();

    if (!EngineManager::is_runtime_installed()) {
        show_toast("未检测到 WebView2 Runtime，请安装 Evergreen WebView2 后访问网页");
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
    DWORD corner = kDwmwcpRound;
    DwmSetWindowAttribute(hwnd_, kDwmwaWindowCornerPreference, &corner, sizeof(corner));
    DWORD backdrop = kDwmsbtMainWindowMica;
    DwmSetWindowAttribute(hwnd_, kDwmwaSystemBackdropType, &backdrop, sizeof(backdrop));
    // Subtle top 1px glass margin restores native Win11 drop shadow on frameless windows
    MARGINS shadow{0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(hwnd_, &shadow);
}

void ShellWindow::update_fonts_and_controls() {
    if (ui_font_) DeleteObject(ui_font_);
    if (ui_bold_font_) DeleteObject(ui_bold_font_);
    if (ui_small_font_) DeleteObject(ui_small_font_);

    int dpi = static_cast<int>(renderer_.dpi());
    ui_font_ = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Variable Text");
    ui_bold_font_ = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Variable Text");
    ui_small_font_ = CreateFontW(-MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Variable Text");

    if (omnibox_edit_) SendMessageW(omnibox_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    if (ntp_edit_) SendMessageW(ntp_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    if (find_edit_) SendMessageW(find_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    if (quick_edit_) SendMessageW(quick_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
}

void ShellWindow::reposition_overlays() {
    if (!hwnd_ || IsIconic(hwnd_)) {
        if (toast_hwnd_) ShowWindow(toast_hwnd_, SW_HIDE);
        if (find_popup_hwnd_) ShowWindow(find_popup_hwnd_, SW_HIDE);
        if (quick_hwnd_) ShowWindow(quick_hwnd_, SW_HIDE);
        return;
    }

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    float scale = renderer_.dpi() / 96.0f;
    LayoutMetrics m = renderer_.compute_layout(w, h, config_.sidebar_visible && !fullscreen_,
                                               is_split_active(), split_ratio_);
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

    if (quick_hwnd_) {
        if (quick_visible_) {
            int qw = std::min<int>(static_cast<int>(560.0f * scale), std::max<int>(360, static_cast<int>(w) - 48));
            int row_h = static_cast<int>(44.0f * scale);
            int hdr_h = static_cast<int>(52.0f * scale);
            int rows = std::clamp(static_cast<int>(quick_items_.size()), 1, 8);
            int qh = hdr_h + rows * row_h + static_cast<int>(12.0f * scale);
            POINT pt{};
            pt.x = (static_cast<int>(w) - qw) / 2;
            pt.y = std::max<int>(static_cast<int>(46.0f * scale), static_cast<int>(h * 0.14f));
            ClientToScreen(hwnd_, &pt);
            SetWindowPos(quick_hwnd_, HWND_TOP, pt.x, pt.y, qw, qh, SWP_NOACTIVATE);
            HRGN rgn = CreateRoundRectRgn(0, 0, qw + 1, qh + 1, static_cast<int>(16.0f * scale), static_cast<int>(16.0f * scale));
            SetWindowRgn(quick_hwnd_, rgn, TRUE);
            if (quick_edit_) {
                int pad = static_cast<int>(14.0f * scale);
                MoveWindow(quick_edit_, pad, static_cast<int>(14.0f * scale),
                           qw - pad * 2, static_cast<int>(24.0f * scale), TRUE);
            }
            ShowWindow(quick_hwnd_, SW_SHOW);
            InvalidateRect(quick_hwnd_, nullptr, TRUE);
        } else {
            ShowWindow(quick_hwnd_, SW_HIDE);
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
    bool split_on = is_split_active() && !fullscreen_;
    LayoutMetrics m = renderer_.compute_layout(w, h, show_sidebar, split_on, split_ratio_);
    if (fullscreen_) {
        m.viewport_px = rc;
        m.split_left_px = rc;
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
        ShowWindow(ntp_edit_, (is_ntp && !fullscreen_ && !split_on) ? SW_SHOW : SW_HIDE);
        MoveWindow(ntp_edit_, m.ntp_edit_px.left, m.ntp_edit_px.top,
                   m.ntp_edit_px.right - m.ntp_edit_px.left,
                   m.ntp_edit_px.bottom - m.ntp_edit_px.top, TRUE);
    }

    for (auto& t : tabs_) {
        if (!t->has_controller()) continue;
        if (t->id == active_tab_id_ && !is_ntp) {
            t->set_bounds(split_on ? m.split_left_px : m.viewport_px);
            t->set_visible(true);
            t->notify_parent_position_changed();
        } else if (split_on && t->id == split_tab_id_ && t->url != kNewTabUrl) {
            t->set_bounds(m.split_right_px);
            t->set_visible(true);
            t->notify_parent_position_changed();
        } else {
            t->set_visible(false);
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
    std::string prefix = incognito_ ? "[无痕] " : "";
    std::string wtitle = prefix + (t->title.empty() ? "ZenLite" : (t->title + " — ZenLite"));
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
                int id = create_tab(st.url, false, st.pinned, safe_ws, st.title);
                if (st.active) active_id = id;
            }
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

TabHost* ShellWindow::split_tab() {
    return is_split_active() ? find_tab(split_tab_id_) : nullptr;
}

void ShellWindow::record_mru(int tab_id) {
    mru_tab_ids_.erase(std::remove(mru_tab_ids_.begin(), mru_tab_ids_.end(), tab_id), mru_tab_ids_.end());
    mru_tab_ids_.insert(mru_tab_ids_.begin(), tab_id);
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
    cbs.on_download_event = [this](const std::string& filename, const std::string& dest_path, bool completed, bool failed) {
        for (auto& d : downloads_) {
            if (d.dest_path == dest_path) {
                d.completed = completed;
                d.failed = failed;
                return;
            }
        }
        downloads_.insert(downloads_.begin(), {filename, dest_path, completed, failed});
        if (downloads_.size() > 50) downloads_.resize(50);
    };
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

void ShellWindow::wake_tab(TabHost* tab, bool make_visible, bool for_split_right) {
    if (!tab || tab->url == kNewTabUrl) return;
    last_web_activity_sec_ = static_cast<int64_t>(std::time(nullptr));

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    bool split_on = is_split_active() && !fullscreen_;
    LayoutMetrics m = renderer_.compute_layout(
        static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
        static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
        config_.sidebar_visible && !fullscreen_, split_on, split_ratio_);
    RECT bounds = fullscreen_ ? rc : (for_split_right ? m.split_right_px : (split_on ? m.split_left_px : m.viewport_px));

    if (tab->has_controller()) {
        tab->resume(make_visible);
        tab->set_bounds(bounds);
        return;
    }

    int tid = tab->id;
    auto alive = alive_;
    engine_.ensure_initialized(
        config_.memory_profile,
        [this, alive, tid, make_visible, for_split_right, bounds](HRESULT hr, ICoreWebView2Environment* env) {
            if (!alive->load()) return;
            if (FAILED(hr) || !env) {
                show_toast("无法启动 WebView2（请确认已安装 Evergreen WebView2 Runtime）");
                return;
            }
            TabHost* t = find_tab(tid);
            if (!t || t->url == kNewTabUrl) return;
            bool vis = make_visible && (tid == active_tab_id_ || (for_split_right && tid == split_tab_id_));
            t->attach_and_load(hwnd_, bounds, env, adblock_, userscripts_, config_.adblock_enabled,
                               config_.eco_mode, config_.dark_theme, incognito_, vis, make_tab_callbacks());
            invalidate();
        });
}

void ShellWindow::activate_tab(int tab_id) {
    TabHost* t = find_tab(tab_id);
    if (!t) return;

    // Clicking the right-hand split tab swaps focus without destroying split view
    if (is_split_active() && tab_id == split_tab_id_) {
        std::swap(active_tab_id_, split_tab_id_);
        record_mru(active_tab_id_);
        relayout();
        sync_edit_controls();
        if (TabHost* cur = active_tab(); cur && cur->has_controller()) cur->focus();
        return;
    }

    if (TabHost* prev = active_tab(); prev && prev->id != tab_id && prev->id != split_tab_id_ && prev->has_controller()) {
        prev->set_visible(false);
        prev->set_low_memory_target(true);
        prev->last_active_sec = static_cast<int64_t>(std::time(nullptr));
    }

    if (!t->pinned && t->workspace_id != active_workspace_id_) {
        active_workspace_id_ = t->workspace_id;
    }

    active_tab_id_ = tab_id;
    record_mru(tab_id);
    t->last_active_sec = static_cast<int64_t>(std::time(nullptr));

    if (t->url != kNewTabUrl) {
        wake_tab(t, true, false);
    } else if (is_split_active()) {
        close_split_view();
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

void ShellWindow::toggle_split_view(int target_tab_id) {
    if (target_tab_id < 0 && is_split_active()) {
        close_split_view();
        show_toast("已退出分屏视图");
        return;
    }

    int chosen = target_tab_id;
    if (chosen < 0 || chosen == active_tab_id_) {
        // Pick the most recently used other real tab in current workspace (or any workspace)
        for (int mid : mru_tab_ids_) {
            TabHost* cand = find_tab(mid);
            if (cand && cand->id != active_tab_id_ && cand->url != kNewTabUrl) {
                chosen = cand->id;
                break;
            }
        }
        if (chosen < 0 || chosen == active_tab_id_) {
            for (const auto& t : tabs_) {
                if (t->id != active_tab_id_ && t->url != kNewTabUrl) {
                    chosen = t->id;
                    break;
                }
            }
        }
    }

    if (chosen < 0 || chosen == active_tab_id_) {
        show_toast("需要至少 2 个网页标签才能开启分屏（按 Ctrl+K 选择标签并用 Shift+Enter 分屏）");
        return;
    }

    TabHost* cur = active_tab();
    if (!cur || cur->url == kNewTabUrl) {
        activate_tab(chosen);
        return;
    }

    split_tab_id_ = chosen;
    if (TabHost* st = split_tab()) {
        st->last_active_sec = static_cast<int64_t>(std::time(nullptr));
        wake_tab(st, true, /*for_split_right=*/true);
        show_toast("分屏双开：" + shorten_label(cur->title, 18) + "  |  " + shorten_label(st->title, 18));
    }
    relayout();
}

void ShellWindow::close_split_view() {
    if (TabHost* st = split_tab(); st && st->has_controller()) {
        st->set_visible(false);
        st->set_low_memory_target(true);
    }
    split_tab_id_ = -1;
    relayout();
}

void ShellWindow::close_tab(int tab_id) {
    auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const auto& p) { return p->id == tab_id; });
    if (it == tabs_.end()) return;

    if (tab_id == split_tab_id_) {
        split_tab_id_ = -1;
    }

    if ((*it)->url != kNewTabUrl) {
        closed_tabs_.push_back({(*it)->url, (*it)->title, (*it)->workspace_id});
        if (closed_tabs_.size() > 30) closed_tabs_.erase(closed_tabs_.begin());
    }

    bool was_active = (tab_id == active_tab_id_);
    int idx = static_cast<int>(it - tabs_.begin());
    (*it)->discard();
    tabs_.erase(it);
    mru_tab_ids_.erase(std::remove(mru_tab_ids_.begin(), mru_tab_ids_.end(), tab_id), mru_tab_ids_.end());
    MemorySamplerWin::trim_host_working_set();

    if (tabs_.empty()) {
        create_tab(kNewTabUrl, true, false, active_workspace_id_);
        return;
    }

    if (was_active) {
        int next_id = -1;
        if (split_tab_id_ >= 0) {
            next_id = split_tab_id_;
            split_tab_id_ = -1;
        }
        if (next_id < 0) {
            for (int i = std::min(idx, static_cast<int>(tabs_.size()) - 1); i >= 0; --i) {
                if (tabs_[static_cast<size_t>(i)]->workspace_id == active_workspace_id_ ||
                    tabs_[static_cast<size_t>(i)]->pinned) {
                    next_id = tabs_[static_cast<size_t>(i)]->id;
                    break;
                }
            }
        }
        if (next_id < 0) next_id = tabs_.front()->id;
        activate_tab(next_id);
    } else {
        relayout();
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
    if (is_split_active()) close_split_view();
    int prev_ws = active_workspace_id_;
    active_workspace_id_ = workspace_id;
    sidebar_scroll_y_ = 0.0f;

    int target_id = -1;
    // Prefer most recently used tab in the target workspace
    for (int mid : mru_tab_ids_) {
        TabHost* cand = find_tab(mid);
        if (cand && !cand->pinned && cand->workspace_id == workspace_id) {
            target_id = cand->id;
            break;
        }
    }
    if (target_id < 0) {
        for (auto& t : tabs_) {
            if (!t->pinned && t->workspace_id == workspace_id) {
                target_id = t->id;
                break;
            }
        }
    }
    if (target_id < 0) {
        create_tab(kNewTabUrl, true, false, workspace_id);
    } else {
        activate_tab(target_id);
    }

    if (config_.workspace_auto_sleep) {
        int frozen = 0;
        auto alive = alive_;
        for (auto& t : tabs_) {
            if (!t->pinned && t->workspace_id == prev_ws && t->id != active_tab_id_ &&
                t->state == TabLifecycleState::Active) {
                if (t->freeze([this, alive]() { if (alive->load()) invalidate(); })) frozen++;
            }
        }
        if (frozen > 0) {
            show_toast("切换工作区 · 自动冻结 " + std::to_string(frozen) + " 个后台标签");
        }
    }
    invalidate();
}

void ShellWindow::switch_mru_tab(bool reverse) {
    // True MRU switching (Ctrl+Tab flips straight between your two most recent Jira/doc tabs!)
    if (!reverse) {
        for (int mid : mru_tab_ids_) {
            if (mid != active_tab_id_ && find_tab(mid)) {
                activate_tab(mid);
                return;
            }
        }
    }
    std::vector<int> ids;
    for (auto& t : tabs_) {
        if (t->pinned || t->workspace_id == active_workspace_id_) ids.push_back(t->id);
    }
    if (ids.size() <= 1) return;
    auto it = std::find(ids.begin(), ids.end(), active_tab_id_);
    int cur = (it != ids.end()) ? static_cast<int>(it - ids.begin()) : 0;
    int delta = reverse ? -1 : 1;
    int next = (cur + delta + static_cast<int>(ids.size())) % static_cast<int>(ids.size());
    activate_tab(ids[static_cast<size_t>(next)]);
}

void ShellWindow::launch_new_window(bool incognito) {
    wchar_t exe_path[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) == 0) return;
    std::wstring cmd = L"\"" + std::wstring(exe_path) +
                       (incognito ? L"\" --incognito" : L"\" --new-instance");
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        show_toast(incognito ? "已打开无痕隐私窗口" : "已打开独立新窗口");
    }
}

void ShellWindow::reload_userscripts(bool notify) {
    fs::path dir = fs::path(storage_.config_dir()) / "userscripts";
    std::error_code ec;
    fs::create_directories(dir, ec);
    userscripts_ = load_userscripts_from_dir(dir.string());
    if (notify) {
        size_t n = userscripts_.size();
        show_toast(n > 0 ? ("已重载 " + std::to_string(n) + " 个 UserScript（新开标签生效）")
                         : "userscripts 目录为空（将 *.js 放入该目录）");
    }
}

void ShellWindow::open_userscripts_folder() {
    fs::path dir = fs::path(storage_.config_dir()) / "userscripts";
    std::error_code ec;
    fs::create_directories(dir, ec);
    ShellExecuteW(hwnd_, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ShellWindow::show_downloads_menu(POINT screen_pt) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"最近下载");
    if (downloads_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"  (本次会话暂无下载记录)");
    } else {
        size_t lim = std::min<size_t>(downloads_.size(), 15);
        for (size_t i = 0; i < lim; ++i) {
            std::string status = downloads_[i].failed ? " [失败]" : (downloads_[i].completed ? " [完成]" : " [下载中]");
            std::wstring lbl = utf8_to_wide("  " + shorten_label(downloads_[i].filename, 36) + status);
            UINT flags = MF_STRING | (downloads_[i].completed ? 0 : MF_GRAYED);
            AppendMenuW(menu, flags, kCmdDownloadBase + static_cast<UINT>(i), lbl.c_str());
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdDownloadOpenDir, L"打开 Downloads 下载目录");
    if (!downloads_.empty()) {
        AppendMenuW(menu, MF_STRING, kCmdDownloadClear, L"清空下载列表");
    }

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd >= kCmdDownloadBase && cmd < kCmdDownloadBase + downloads_.size()) {
        const auto& d = downloads_[cmd - kCmdDownloadBase];
        if (!d.dest_path.empty()) {
            ShellExecuteW(hwnd_, L"open", utf8_to_wide(d.dest_path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    } else if (cmd == kCmdDownloadOpenDir) {
        open_downloads_folder();
    } else if (cmd == kCmdDownloadClear) {
        downloads_.clear();
    }
}

void ShellWindow::import_bookmarks_html_dialog() {
    wchar_t file_buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"HTML Bookmarks (*.html;*.htm)\0*.html;*.htm\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"导入书签 (Chrome / Firefox / Edge HTML)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    std::ifstream in(fs::path(file_buf), std::ios::binary);
    if (!in.is_open()) {
        show_toast("无法读取书签文件");
        return;
    }
    std::string html((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto imported = import_bookmarks_netscape_html(html);
    int added = 0;
    for (const auto& b : imported) {
        if (!storage_.is_bookmarked(bookmarks_, b.url)) {
            bookmarks_.push_back(b);
            added++;
        }
    }
    if (added > 0) storage_.save_bookmarks(bookmarks_);
    show_toast("已导入 " + std::to_string(added) + " 条新书签（共解析 " + std::to_string(imported.size()) + " 条）");
    invalidate();
}

void ShellWindow::export_bookmarks_html_dialog() {
    wchar_t file_buf[MAX_PATH] = L"zenlite_bookmarks.html";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"HTML Bookmarks (*.html)\0*.html\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"html";
    ofn.lpstrTitle = L"导出书签为标准 HTML";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    std::string html = export_bookmarks_netscape_html(bookmarks_);
    std::ofstream out(fs::path(file_buf), std::ios::binary | std::ios::trunc);
    if (out.is_open()) {
        out.write(html.data(), static_cast<std::streamsize>(html.size()));
        show_toast("已导出 " + std::to_string(bookmarks_.size()) + " 条书签");
    } else {
        show_toast("导出书签写入失败");
    }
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
        wake_tab(t, true, false);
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
        show_toast("已收藏到书签");
    }
    storage_.save_bookmarks(bookmarks_);
    invalidate();
}

void ShellWindow::trim_all_working_sets() {
    MemorySamplerWin::trim_host_working_set();
    auto alive = alive_;
    engine_.query_processes([alive](WebViewProcessSnapshot proc_snap) {
        if (!alive->load() || proc_snap.all_pids.empty()) return;
        std::thread([pids = std::move(proc_snap.all_pids)]() {
            MemorySamplerWin::trim_working_sets(pids);
        }).detach();
    });
}

void ShellWindow::redraw_edit_controls() {
    auto refresh = [](HWND h) {
        if (h && IsWindow(h)) {
            InvalidateRect(h, nullptr, TRUE);
            UpdateWindow(h);
        }
    };
    refresh(omnibox_edit_);
    refresh(ntp_edit_);
    refresh(find_edit_);
    refresh(quick_edit_);
    refresh(toast_hwnd_);
    refresh(find_popup_hwnd_);
    refresh(quick_hwnd_);
}

void ShellWindow::open_downloads_folder() {
    std::wstring dir = TabHost::downloads_dir();
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ShellWindow::open_downloads_ui() {
    // Prefer WebView2's built-in lightweight Download Dialog on active/live tab (0 extra RAM)
    if (TabHost* cur = active_tab(); cur && cur->open_downloads_dialog()) {
        return;
    }
    for (auto& t : tabs_) {
        if (t->open_downloads_dialog()) return;
    }
    // Zero-WebView fallback: open system Downloads folder directly without starting WebView2
    open_downloads_folder();
    show_toast("已打开下载文件夹 (Downloads)");
}

void ShellWindow::deep_purge_memory() {
    int discarded = 0;
    for (auto& t : tabs_) {
        if (t->id == active_tab_id_ || t->id == split_tab_id_) {
            // Trigger immediate V8/Blink GC & cache drop on visible tabs without losing state
            t->set_low_memory_target(true);
            continue;
        }
        if (t->playing_audio && !t->muted) {
            t->set_low_memory_target(true);
            continue;
        }
        if (t->has_active_download) continue;
        if (t->discard()) discarded++;
    }

    stop_engine_if_idle(/*force=*/true);
    trim_all_working_sets();

    show_toast(discarded > 0
                   ? ("已休眠释放 " + std::to_string(discarded) + " 个后台标签并深度压缩进程内存")
                   : "已触发页面 GC 并深度压缩全部进程工作集");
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
    if (show && quick_visible_) toggle_quick_switcher(false);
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

// === Zen Quick Switcher Command Palette (Ctrl+K) ===

void ShellWindow::toggle_quick_switcher(bool show) {
    quick_visible_ = show;
    if (show) {
        if (find_visible_) toggle_find_bar(false);
        if (quick_edit_) SetWindowTextW(quick_edit_, L"");
        refresh_quick_switcher_results("");
        reposition_overlays();
        if (quick_edit_) SetFocus(quick_edit_);
    } else {
        reposition_overlays();
        if (TabHost* t = active_tab(); t && t->has_controller()) t->focus();
    }
}

void ShellWindow::refresh_quick_switcher_results(const std::string& query) {
    quick_items_.clear();
    quick_selected_ = 0;
    std::string qlow = to_lower_ascii(query);

    auto ws_name = [&](int wid) -> std::string {
        for (const auto& ws : workspaces_) if (ws.id == wid) return ws.name;
        return "工作";
    };

    // 1. Open tabs across ALL workspaces (MRU prioritized when query is empty)
    std::vector<TabHost*> ordered;
    for (int mid : mru_tab_ids_) {
        if (TabHost* t = find_tab(mid)) ordered.push_back(t);
    }
    for (const auto& t : tabs_) {
        if (std::find(ordered.begin(), ordered.end(), t.get()) == ordered.end()) {
            ordered.push_back(t.get());
        }
    }

    for (TabHost* t : ordered) {
        if (t->url == kNewTabUrl) continue;
        if (!qlow.empty() &&
            to_lower_ascii(t->title).find(qlow) == std::string::npos &&
            to_lower_ascii(t->url).find(qlow) == std::string::npos) {
            continue;
        }
        std::string badge = ws_name(t->workspace_id);
        if (t->id == active_tab_id_) badge += " · 当前";
        else if (t->id == split_tab_id_) badge += " · 分屏";
        else if (t->state == TabLifecycleState::Frozen) badge += " · 冻结";
        else if (t->state == TabLifecycleState::Discarded) badge += " · 0MB";
        quick_items_.push_back({QuickSwitchItem::Kind::OpenTab, t->id, t->title, t->url, t->url, badge});
        if (quick_items_.size() >= 6) break;
    }

    // 2. Bookmarks
    for (const auto& b : bookmarks_) {
        if (quick_items_.size() >= 8) break;
        if (!qlow.empty() &&
            to_lower_ascii(b.title).find(qlow) == std::string::npos &&
            to_lower_ascii(b.url).find(qlow) == std::string::npos) {
            continue;
        }
        quick_items_.push_back({QuickSwitchItem::Kind::Bookmark, -1, b.title, b.url, b.url, "书签"});
    }

    // 3. Recent History
    for (const auto& h : history_) {
        if (quick_items_.size() >= 8) break;
        if (!qlow.empty() &&
            to_lower_ascii(h.title).find(qlow) == std::string::npos &&
            to_lower_ascii(h.url).find(qlow) == std::string::npos) {
            continue;
        }
        quick_items_.push_back({QuickSwitchItem::Kind::History, -1, h.title, h.url, h.url, "历史"});
    }

    // 4. Direct search / URL open option when query is non-empty
    if (!query.empty()) {
        std::string target = resolve_input_to_url(query, config_.search_engine);
        quick_items_.push_back({QuickSwitchItem::Kind::Navigate, -1, "打开 / 搜索: " + query, target, target, "新标签"});
    }

    reposition_overlays();
    if (quick_hwnd_) InvalidateRect(quick_hwnd_, nullptr, TRUE);
}

void ShellWindow::execute_quick_switcher(int index, bool open_in_split) {
    if (index < 0 || index >= static_cast<int>(quick_items_.size())) {
        toggle_quick_switcher(false);
        return;
    }
    QuickSwitchItem item = quick_items_[static_cast<size_t>(index)];
    toggle_quick_switcher(false);

    if (item.kind == QuickSwitchItem::Kind::OpenTab && item.tab_id >= 0) {
        if (open_in_split) toggle_split_view(item.tab_id);
        else activate_tab(item.tab_id);
    } else {
        int new_id = create_tab(item.url, !open_in_split, false, active_workspace_id_, item.title);
        if (open_in_split) toggle_split_view(new_id);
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
        if (!alive->load()) return;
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
                    if (it != snap.pid_mb.end()) t->estimated_mb = it->second;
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
        bool visible_now = (t->id == active_tab_id_ || t->id == split_tab_id_);
        inputs.push_back({
            t->id, t->workspace_id, t->state, visible_now, t->pinned,
            t->playing_audio, t->muted, t->has_active_download, false,
            t->last_active_sec, t->frozen_since_sec, t->estimated_mb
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
    if (pressure_reclaim && (now - last_reclaim_sec_ < 20)) return;

    int frozen = 0;
    int discarded = 0;
    bool stop_eng = false;
    bool trim_host = false;

    auto alive = alive_;
    for (const auto& act : decision.actions) {
        switch (act.kind) {
            case PolicyActionKind::FreezeTab:
                if (TabHost* t = find_tab(act.tab_id); t && t->freeze([this, alive]() { if (alive->load()) invalidate(); })) frozen++;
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
    if (trim_host) trim_all_working_sets();

    if (pressure_reclaim && (discarded > 0 || frozen > 0)) {
        last_reclaim_sec_ = now;
        std::string msg = "系统内存 " + std::to_string(static_cast<int>(snap.sys_used_percent)) + "% · ";
        if (discarded > 0) msg += "自动释放 " + std::to_string(discarded) + " 个后台标签";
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

    if (t->url != kNewTabUrl && t->id != active_tab_id_) {
        AppendMenuW(menu, MF_STRING, kCmdTabSplit,
                    t->id == split_tab_id_ ? L"退出此标签的分屏" : L"分屏并排查看 (与当前页同屏)");
    }
    if (t->state == TabLifecycleState::Active && t->id != active_tab_id_ && t->id != split_tab_id_) {
        AppendMenuW(menu, MF_STRING, kCmdTabFreeze, L"立即冻结 (T1 · 瞬时恢复)");
    }
    if (t->has_controller() && t->id != active_tab_id_ && t->id != split_tab_id_) {
        AppendMenuW(menu, MF_STRING, kCmdTabDiscard, L"立即休眠丢弃 (T2 · 0 MB)");
    }
    if (t->state == TabLifecycleState::Frozen || t->state == TabLifecycleState::Discarded) {
        AppendMenuW(menu, MF_STRING, kCmdTabWake, L"唤醒此标签");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTabPin, t->pinned ? L"移出 Essentials" : L"固定到 Essentials");
    AppendMenuW(menu, MF_STRING, kCmdTabDup, L"复制标签页");
    for (const auto& ws : workspaces_) {
        if (ws.id != t->workspace_id) {
            std::wstring lbl = L"移动到工作区: " + utf8_to_wide(ws.name);
            AppendMenuW(menu, MF_STRING, kCmdTabMoveWsBase + ws.id, lbl.c_str());
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTabClose, L"关闭标签页");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd == kCmdTabSplit) {
        if (t->id == split_tab_id_) close_split_view();
        else toggle_split_view(tab_id);
    } else if (cmd == kCmdTabFreeze) {
        auto alive = alive_;
        if (t->freeze([this, alive]() { if (alive->load()) invalidate(); })) show_toast("标签已冻结（切回瞬时恢复）");
    } else if (cmd == kCmdTabDiscard) {
        if (t->discard()) {
            MemorySamplerWin::trim_host_working_set();
            show_toast("标签已休眠，渲染进程已释放");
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
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"书签收藏");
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
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"最近访问");
    if (history_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"  (暂无历史记录)");
    } else {
        size_t lim = std::min<size_t>(history_.size(), 10);
        for (size_t i = 0; i < lim; ++i) {
            std::wstring lbl = utf8_to_wide("  " + shorten_label(history_[i].title, 42));
            AppendMenuW(menu, MF_STRING, kCmdHistoryBase + static_cast<UINT>(i), lbl.c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdClearHistory, L"清空浏览历史");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdImportBookmarks, L"导入书签 (Chrome / Firefox HTML)...");
    AppendMenuW(menu, MF_STRING, kCmdExportBookmarks, L"导出书签 (HTML)...");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd >= kCmdBookmarkBase && cmd < kCmdBookmarkBase + bookmarks_.size()) {
        navigate_active(bookmarks_[cmd - kCmdBookmarkBase].url);
    } else if (cmd >= kCmdHistoryBase && cmd < kCmdHistoryBase + history_.size()) {
        navigate_active(history_[cmd - kCmdHistoryBase].url);
    } else if (cmd == kCmdImportBookmarks) {
        import_bookmarks_html_dialog();
    } else if (cmd == kCmdExportBookmarks) {
        export_bookmarks_html_dialog();
    } else if (cmd == kCmdClearHistory) {
        storage_.clear_history(history_);
        show_toast("已清空浏览历史");
    }
}

void ShellWindow::show_settings_menu(POINT screen_pt) {
    HMENU menu = CreatePopupMenu();
    auto check_flag = [](bool b) -> UINT { return MF_STRING | (b ? MF_CHECKED : MF_UNCHECKED); };

    AppendMenuW(menu, MF_STRING, kCmdNewWindow, L"新建独立窗口 (Ctrl+N)");
    AppendMenuW(menu, MF_STRING, kCmdIncognitoWindow, L"新建无痕隐私窗口 (Ctrl+Shift+N)");
    AppendMenuW(menu, MF_STRING, kCmdDownloadsDialog, L"下载列表 (Ctrl+J)");
    AppendMenuW(menu, MF_STRING, kCmdDownloadsFolder, L"打开下载文件夹 (Downloads)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    std::wstring us_lbl = L"重载 UserScripts (" + std::to_wstring(userscripts_.size()) + L" 个)";
    AppendMenuW(menu, MF_STRING, kCmdReloadUserScripts, us_lbl.c_str());
    AppendMenuW(menu, MF_STRING, kCmdOpenUserScripts, L"打开 UserScripts 脚本目录");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Extreme),
                kCmdProfExtreme, L"极致省内存 (<=320 MB / 2页)");
    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Balanced),
                kCmdProfBalanced, L"均衡模式 (<=500 MB / 4页)");
    AppendMenuW(menu, check_flag(config_.memory_profile == MemoryProfile::Relaxed),
                kCmdProfRelaxed, L"流畅模式 (<=950 MB / 6页)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check_flag(config_.sys_oom_guard), kCmdToggleOomGuard, L"系统高内存自动保护 (RAM>=90%)");
    AppendMenuW(menu, check_flag(config_.adblock_enabled), kCmdToggleAdblock, L"广告与追踪器拦截 (Strict + 域名)");
    AppendMenuW(menu, check_flag(config_.workspace_auto_sleep), kCmdToggleWsSleep, L"切换工作区自动冻结旧标签");
    AppendMenuW(menu, check_flag(config_.dark_theme), kCmdToggleDark, L"深色模式 (Zen Obsidian)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check_flag(config_.search_engine == "duckduckgo"), kCmdSearchDdg, L"搜索: DuckDuckGo");
    AppendMenuW(menu, check_flag(config_.search_engine == "google"), kCmdSearchGoogle, L"搜索: Google");
    AppendMenuW(menu, check_flag(config_.search_engine == "bing"), kCmdSearchBing, L"搜索: Bing");
    AppendMenuW(menu, check_flag(config_.search_engine == "baidu"), kCmdSearchBaidu, L"搜索: 百度");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdDeepPurge, L"一键深度释放内存 (Ctrl+Shift+S)");
    AppendMenuW(menu, MF_STRING, kCmdStopEngine, L"释放全部网页并停机引擎 (T3)");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdNewWindow: launch_new_window(false); break;
        case kCmdIncognitoWindow: launch_new_window(true); break;
        case kCmdDownloadsDialog: open_downloads_ui(); break;
        case kCmdDownloadsFolder: open_downloads_folder(); break;
        case kCmdReloadUserScripts: reload_userscripts(true); break;
        case kCmdOpenUserScripts: open_userscripts_folder(); break;
        case kCmdProfExtreme:
            config_.memory_profile = MemoryProfile::Extreme;
            storage_.save_config(config_);
            show_toast("已切换为极致省内存策略 (<=320 MB / 最多 2 活页)");
            trigger_memory_sample();
            break;
        case kCmdProfBalanced:
            config_.memory_profile = MemoryProfile::Balanced;
            storage_.save_config(config_);
            show_toast("已切换为均衡策略 (<=500 MB / 最多 4 活页)");
            trigger_memory_sample();
            break;
        case kCmdProfRelaxed:
            config_.memory_profile = MemoryProfile::Relaxed;
            storage_.save_config(config_);
            show_toast("已切换为流畅策略 (<=950 MB / 最多 6 活页)");
            break;
        case kCmdToggleOomGuard:
            config_.sys_oom_guard = !config_.sys_oom_guard;
            storage_.save_config(config_);
            break;
        case kCmdToggleAdblock:
            config_.adblock_enabled = !config_.adblock_enabled;
            storage_.save_config(config_);
            adblock_.set_enabled(config_.adblock_enabled);
            for (auto& t : tabs_) t->set_tracking_prevention(config_.adblock_enabled);
            show_toast(config_.adblock_enabled ? "已开启严格追踪防护与广告拦截" : "已暂停广告拦截");
            break;
        case kCmdToggleWsSleep:
            config_.workspace_auto_sleep = !config_.workspace_auto_sleep;
            storage_.save_config(config_);
            break;
        case kCmdToggleDark:
            config_.dark_theme = !config_.dark_theme;
            storage_.save_config(config_);
            apply_dwm_attributes();
            redraw_edit_controls();
            break;
        case kCmdSearchDdg: config_.search_engine = "duckduckgo"; storage_.save_config(config_); break;
        case kCmdSearchGoogle: config_.search_engine = "google"; storage_.save_config(config_); break;
        case kCmdSearchBing: config_.search_engine = "bing"; storage_.save_config(config_); break;
        case kCmdSearchBaidu: config_.search_engine = "baidu"; storage_.save_config(config_); break;
        case kCmdDeepPurge: deep_purge_memory(); break;
        case kCmdStopEngine:
            close_split_view();
            for (auto& t : tabs_) t->discard();
            if (TabHost* cur = active_tab(); cur && cur->url != kNewTabUrl) {
                create_tab(kNewTabUrl, true, false, active_workspace_id_);
            }
            engine_.stop_engine();
            MemorySamplerWin::trim_host_working_set();
            show_toast("已进入 T3 停机状态（0 WebView2 进程）");
            break;
        default: break;
    }
    invalidate();
}

bool ShellWindow::handle_shortcut(UINT vkey, bool ctrl, bool shift, bool alt) {
    if (vkey == VK_ESCAPE) {
        if (quick_visible_) { toggle_quick_switcher(false); return true; }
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
        if (vkey == 'Q') { toggle_quick_switcher(!quick_visible_); return true; }
        if (vkey == 'D') {
            SetFocus(omnibox_edit_);
            SendMessageW(omnibox_edit_, EM_SETSEL, 0, -1);
            return true;
        }
        // Alt+1 / Alt+2 / Alt+3: Instant Zen Workspace switch!
        if (vkey >= '1' && vkey <= '3') {
            switch_workspace(static_cast<int>(vkey - '1'));
            return true;
        }
    }
    if (!ctrl) return false;

    if (alt) {
        if (vkey == 'S') { toggle_split_view(); return true; }
        if (vkey == 'C') {
            config_.sidebar_visible = !config_.sidebar_visible;
            storage_.save_config(config_);
            relayout();
            return true;
        }
    }

    if (shift) {
        if (vkey == 'N') { launch_new_window(true); return true; }
        if (vkey == 'T') { reopen_closed_tab(); return true; }
        if (vkey == 'S') { deep_purge_memory(); return true; }
        if (vkey == 'I') { if (TabHost* t = active_tab()) t->open_devtools(); return true; }
        if (vkey == VK_TAB) { switch_mru_tab(true); return true; }
    }

    switch (vkey) {
        case 'K': toggle_quick_switcher(!quick_visible_); return true;
        case 'J': open_downloads_ui(); return true;
        case 'N': launch_new_window(false); return true;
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
        case VK_TAB: switch_mru_tab(false); return true;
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
        case HitRegionKind::WinMinimize:
            ShowWindow(hwnd_, SW_MINIMIZE);
            break;
        case HitRegionKind::WinMaximize:
            ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
            break;
        case HitRegionKind::WinClose:
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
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
        case HitRegionKind::BtnSplitView:
            toggle_split_view();
            break;
        case HitRegionKind::BtnQuickSwitch:
            toggle_quick_switcher(!quick_visible_);
            break;
        case HitRegionKind::BtnClearUrl:
            if (omnibox_edit_) {
                SetWindowTextW(omnibox_edit_, L"");
                SetFocus(omnibox_edit_);
            }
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
            adblock_.set_enabled(config_.adblock_enabled);
            for (auto& t : tabs_) t->set_tracking_prevention(config_.adblock_enabled);
            show_toast(config_.adblock_enabled ? "已开启广告与追踪器拦截" : "已暂停广告拦截");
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
        case HitRegionKind::SplitDivider:
            dragging_splitter_ = true;
            SetCapture(hwnd_);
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
    m.maximized = hwnd_ && (IsZoomed(hwnd_) != FALSE);
    m.split_active = is_split_active() && !fullscreen_;
    m.split_ratio = split_ratio_;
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
            m.active_title = (incognito_ ? "[无痕] " : "") + t->title;
        }
        if (t->id == split_tab_id_) {
            m.split_title = t->title;
        }

        if (t->pinned || t->workspace_id == active_workspace_id_) {
            m.tabs.push_back({
                t->id, t->workspace_id, t->url, t->title,
                t->pinned, t->id == active_tab_id_,
                is_split_active() && (t->id == split_tab_id_),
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

        COLORREF bg_col = self->config_.dark_theme ? RGB(26, 28, 37) : RGB(255, 255, 255);
        COLORREF fg_col = self->config_.dark_theme ? RGB(236, 238, 244) : RGB(24, 26, 32);
        COLORREF bd_col = RGB(139, 142, 248);

        HBRUSH bg = CreateSolidBrush(bg_col);
        HPEN pen = CreatePen(PS_SOLID, 1, bd_col);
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
        HBRUSH bg = CreateSolidBrush(self->config_.dark_theme ? RGB(28, 30, 39) : RGB(255, 255, 255));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(139, 142, 248));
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
            SetBkColor(hdc, RGB(28, 30, 39));
            return reinterpret_cast<LRESULT>(self->edit_brush_dark_);
        }
        SetTextColor(hdc, RGB(24, 26, 32));
        SetBkColor(hdc, RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(self->edit_brush_light_);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK ShellWindow::quick_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<ShellWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    float scale = self->renderer_.dpi() / 96.0f;
    int hdr_h = static_cast<int>(52.0f * scale);
    int row_h = static_cast<int>(44.0f * scale);

    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);

        bool dark = self->config_.dark_theme;
        HBRUSH bg = CreateSolidBrush(dark ? RGB(24, 26, 34) : RGB(252, 252, 255));
        HPEN bd = CreatePen(PS_SOLID, 1, dark ? RGB(66, 70, 92) : RGB(210, 214, 224));
        HGDIOBJ ob = SelectObject(hdc, bg);
        HGDIOBJ op = SelectObject(hdc, bd);
        int rad = static_cast<int>(16.0f * scale);
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(bg);
        DeleteObject(bd);

        // Divider under search box
        HPEN div = CreatePen(PS_SOLID, 1, dark ? RGB(44, 47, 60) : RGB(228, 231, 238));
        HGDIOBJ od = SelectObject(hdc, div);
        MoveToEx(hdc, static_cast<int>(12 * scale), hdr_h - 2, nullptr);
        LineTo(hdc, rc.right - static_cast<int>(12 * scale), hdr_h - 2);
        SelectObject(hdc, od);
        DeleteObject(div);

        SetBkMode(hdc, TRANSPARENT);
        int max_show = std::min<int>(static_cast<int>(self->quick_items_.size()), 8);
        for (int i = 0; i < max_show; ++i) {
            const auto& it = self->quick_items_[static_cast<size_t>(i)];
            RECT rrc{static_cast<int>(10 * scale), hdr_h + i * row_h + 2,
                     rc.right - static_cast<int>(10 * scale), hdr_h + (i + 1) * row_h - 2};
            if (i == self->quick_selected_) {
                HBRUSH sel = CreateSolidBrush(dark ? RGB(44, 48, 68) : RGB(232, 236, 252));
                HPEN np = CreatePen(PS_NULL, 0, 0);
                HGDIOBJ osb = SelectObject(hdc, sel);
                HGDIOBJ osp = SelectObject(hdc, np);
                RoundRect(hdc, rrc.left, rrc.top, rrc.right, rrc.bottom, static_cast<int>(10 * scale), static_cast<int>(10 * scale));
                SelectObject(hdc, osb);
                SelectObject(hdc, osp);
                DeleteObject(sel);
                DeleteObject(np);
            }

            // Right-side badge (Workspace / State / Bookmark)
            int badge_w = static_cast<int>(100 * scale);
            RECT brc{rrc.right - badge_w - static_cast<int>(8 * scale), rrc.top,
                     rrc.right - static_cast<int>(8 * scale), rrc.bottom};
            SelectObject(hdc, self->ui_small_font_);
            SetTextColor(hdc, dark ? RGB(144, 152, 178) : RGB(100, 108, 128));
            std::wstring wb = utf8_to_wide(it.badge);
            DrawTextW(hdc, wb.c_str(), static_cast<int>(wb.size()), &brc,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            // Title & URL subtitle
            RECT trc{rrc.left + static_cast<int>(12 * scale), rrc.top + static_cast<int>(4 * scale),
                     brc.left - static_cast<int>(8 * scale), rrc.top + static_cast<int>(22 * scale)};
            SelectObject(hdc, self->ui_bold_font_);
            SetTextColor(hdc, dark ? RGB(236, 238, 245) : RGB(22, 24, 30));
            std::wstring wt = utf8_to_wide(it.title);
            DrawTextW(hdc, wt.c_str(), static_cast<int>(wt.size()), &trc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            RECT urc{rrc.left + static_cast<int>(12 * scale), rrc.top + static_cast<int>(22 * scale),
                     brc.left - static_cast<int>(8 * scale), rrc.bottom - static_cast<int>(3 * scale)};
            SelectObject(hdc, self->ui_small_font_);
            SetTextColor(hdc, dark ? RGB(126, 134, 154) : RGB(110, 118, 134));
            std::wstring wu = utf8_to_wide(it.subtitle);
            DrawTextW(hdc, wu.c_str(), static_cast<int>(wu.size()), &urc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    if (msg == WM_CTLCOLOREDIT) {
        HDC hdc = reinterpret_cast<HDC>(wp);
        if (self->config_.dark_theme) {
            SetTextColor(hdc, RGB(236, 238, 244));
            SetBkColor(hdc, RGB(28, 30, 39));
            return reinterpret_cast<LRESULT>(self->edit_brush_dark_);
        }
        SetTextColor(hdc, RGB(24, 26, 32));
        SetBkColor(hdc, RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(self->edit_brush_light_);
    }

    if (msg == WM_COMMAND && HIWORD(wp) == EN_CHANGE && reinterpret_cast<HWND>(lp) == self->quick_edit_) {
        wchar_t buf[512]{};
        GetWindowTextW(self->quick_edit_, buf, 512);
        self->refresh_quick_switcher_results(wide_cstr_to_utf8(buf));
        return 0;
    }

    if (msg == WM_LBUTTONDOWN) {
        int y = GET_Y_LPARAM(lp);
        if (y >= hdr_h) {
            int idx = (y - hdr_h) / row_h;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            self->execute_quick_switcher(idx, shift);
        }
        return 0;
    }

    if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) {
        self->toggle_quick_switcher(false);
        return 0;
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
        case WM_NCCALCSIZE: {
            if (wp == TRUE && !fullscreen_) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                if (IsZoomed(hwnd_)) {
                    UINT dpi = GetDpiForWindow(hwnd_);
                    int pad = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    params->rgrc[0].left += pad;
                    params->rgrc[0].top += pad;
                    params->rgrc[0].right -= pad;
                    params->rgrc[0].bottom -= pad;
                }
                return 0;
            }
            break;
        }

        case WM_NCHITTEST: {
            if (fullscreen_) return HTCLIENT;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT wr{};
            GetWindowRect(hwnd_, &wr);
            int border_px = static_cast<int>(6.0f * scale);

            if (!IsZoomed(hwnd_)) {
                bool l = pt.x < wr.left + border_px;
                bool r = pt.x >= wr.right - border_px;
                bool t = pt.y < wr.top + border_px;
                bool b = pt.y >= wr.bottom - border_px;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (b && l) return HTBOTTOMLEFT;
                if (b && r) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (b) return HTBOTTOM;
            }

            POINT cpt = pt;
            ScreenToClient(hwnd_, &cpt);
            float dx = cpt.x / scale;
            float dy = cpt.y / scale;
            if (dy < D2DRenderer::kCaptionDip) {
                HitTarget hit = renderer_.hit_test(dx, dy);
                if (hit.kind == HitRegionKind::None) {
                    return HTCAPTION;
                }
            }
            return HTCLIENT;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lp) == HTCLIENT) {
                HitTarget hit = renderer_.hit_test(hover_dip_.x, hover_dip_.y);
                if (dragging_splitter_ || hit.kind == HitRegionKind::SplitDivider) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        }

        case WM_MOVE:
            reposition_overlays();
            for (auto& t : tabs_) {
                if (t->has_controller() && (t->id == active_tab_id_ || t->id == split_tab_id_)) {
                    t->notify_parent_position_changed();
                }
            }
            return 0;

        case WM_SIZE:
            if (wp == SIZE_MINIMIZED) {
                was_minimized_ = true;
                if (toast_hwnd_) ShowWindow(toast_hwnd_, SW_HIDE);
                if (find_popup_hwnd_) ShowWindow(find_popup_hwnd_, SW_HIDE);
                if (quick_hwnd_) ShowWindow(quick_hwnd_, SW_HIDE);
                // Memory-first minimize reclaim: lower active target, freeze idle bg tabs, trim all working sets
                auto alive = alive_;
                for (auto& t : tabs_) {
                    if (t->id == active_tab_id_ || t->id == split_tab_id_) {
                        t->set_low_memory_target(true);
                    } else if (t->state == TabLifecycleState::Active && !t->has_active_download) {
                        t->freeze([this, alive]() { if (alive->load()) invalidate(); });
                    }
                }
                trim_all_working_sets();
            } else {
                if (was_minimized_) {
                    was_minimized_ = false;
                    if (TabHost* cur = active_tab()) cur->set_low_memory_target(false);
                    if (TabHost* sp = split_tab()) sp->set_low_memory_target(false);
                }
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
                SetBkColor(hdc, RGB(28, 30, 39));
                return reinterpret_cast<LRESULT>(edit_brush_dark_);
            }
            SetTextColor(hdc, RGB(24, 26, 32));
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(edit_brush_light_);
        }

        case WM_MOUSEMOVE: {
            float dx = GET_X_LPARAM(lp) / scale;
            float dy = GET_Y_LPARAM(lp) / scale;
            hover_dip_ = D2D1::Point2F(dx, dy);

            if (dragging_splitter_ && is_split_active()) {
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                float w = (rc.right - rc.left) / scale;
                float vp_l = config_.sidebar_visible ? (D2DRenderer::kSidebarDip + 4.0f) : 8.0f;
                float vp_r = std::max(vp_l + 200.0f, w - 8.0f);
                split_ratio_ = std::clamp((dx - vp_l) / (vp_r - vp_l), 0.25f, 0.75f);
                relayout();
                return 0;
            }

            if (!tracking_mouse_) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&tme);
                tracking_mouse_ = true;
            }
            invalidate();
            return 0;
        }

        case WM_LBUTTONUP:
            if (dragging_splitter_) {
                dragging_splitter_ = false;
                ReleaseCapture();
                return 0;
            }
            break;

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

    // Chrome / Zen Browser style single-click select-all in URL bar!
    if (id == kSubOmnibox) {
        if (msg == WM_SETFOCUS) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) != 0) {
                self->omnibox_select_on_mouseup_ = true;
            }
        } else if (msg == WM_LBUTTONUP) {
            LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
            if (self->omnibox_select_on_mouseup_) {
                self->omnibox_select_on_mouseup_ = false;
                DWORD sel_start = 0, sel_end = 0;
                SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
                if (sel_start == sel_end) {
                    SendMessageW(hwnd, EM_SETSEL, 0, -1);
                }
            }
            return res;
        }
    }

    if (msg == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

        // Ctrl+Backspace / Ctrl+Delete inside URL bar immediately clears the entire URL!
        if (id == kSubOmnibox && ctrl && (wp == VK_BACK || wp == VK_DELETE)) {
            SetWindowTextW(hwnd, L"");
            return 0;
        }

        if (id == kSubQuickEdit) {
            if (wp == VK_DOWN) {
                if (!self->quick_items_.empty()) {
                    int lim = std::min<int>(static_cast<int>(self->quick_items_.size()), 8);
                    self->quick_selected_ = (self->quick_selected_ + 1) % lim;
                    InvalidateRect(self->quick_hwnd_, nullptr, TRUE);
                }
                return 0;
            }
            if (wp == VK_UP) {
                if (!self->quick_items_.empty()) {
                    int lim = std::min<int>(static_cast<int>(self->quick_items_.size()), 8);
                    self->quick_selected_ = (self->quick_selected_ - 1 + lim) % lim;
                    InvalidateRect(self->quick_hwnd_, nullptr, TRUE);
                }
                return 0;
            }
            if (wp == VK_RETURN) {
                self->execute_quick_switcher(self->quick_selected_, shift);
                return 0;
            }
            if (wp == VK_ESCAPE) {
                self->toggle_quick_switcher(false);
                return 0;
            }
        }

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
        if (ctrl && (wp == 'K' || wp == 'J' || wp == 'N' || wp == 'T' || wp == 'W' || wp == 'B' ||
                     wp == 'L' || wp == 'F' || wp == 'R' || wp == 'D' ||
                     (shift && wp == 'S') || (alt && wp == 'S') || wp == VK_TAB)) {
            if (self->handle_shortcut(static_cast<UINT>(wp), ctrl, shift, alt)) return 0;
        }
    }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

} // namespace zenlite::win
