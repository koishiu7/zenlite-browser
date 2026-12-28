#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl.h>

#include "../core/tab_model.hpp"
#include "memory_sampler_win.hpp"

#include <string>
#include <vector>

namespace zenlite::win {

enum class HitRegionKind {
    None = 0,
    BtnSidebar,
    BtnBack,
    BtnForward,
    BtnReload,
    BtnBookmark,
    BtnRamPill,
    BtnShield,
    BtnBookmarksMenu,
    BtnSettings,
    TabItem,
    TabClose,
    TabMute,
    EssentialTile,
    BtnNewTab,
    BtnPurge,
    WorkspaceBtn,
    NtpTile,
    NtpGoBtn
};

struct HitTarget {
    HitRegionKind kind = HitRegionKind::None;
    int id = -1;
    D2D1_RECT_F rect{};
};

struct TabRenderItem {
    int id = 0;
    int workspace_id = 0;
    std::string url;
    std::string title;
    bool pinned = false;
    bool active = false;
    bool playing_audio = false;
    bool muted = false;
    double estimated_mb = 0.0;
    TabLifecycleState state = TabLifecycleState::Ntp;
};

struct WorkspaceRenderItem {
    int id = 0;
    std::string icon;
    std::string name;
    bool active = false;
};

struct RenderModel {
    bool dark_theme = true;
    std::string accent = "indigo";
    bool sidebar_visible = true;
    bool is_ntp = true;
    bool can_back = false;
    bool can_forward = false;
    bool is_loading = false;
    bool bookmarked = false;
    bool adblock_enabled = true;
    bool engine_running = false;
    double budget_mb = 800.0;
    std::string clock_text;
    std::string toast_text;
    WinMemorySnapshot mem;

    int active_tabs = 0;
    int frozen_tabs = 0;
    int discarded_tabs = 0;

    std::vector<TabRenderItem> tabs;
    std::vector<WorkspaceRenderItem> workspaces;
    float sidebar_scroll_y = 0.0f;
    D2D1_POINT_2F hover_dip{-1.0f, -1.0f};
};

struct LayoutMetrics {
    RECT omnibox_edit_px{};
    RECT ntp_edit_px{};
    RECT viewport_px{};
};

class D2DRenderer {
public:
    D2DRenderer() = default;
    ~D2DRenderer() = default;

    bool init(HWND hwnd);
    void resize(UINT width_px, UINT height_px, float dpi);
    void set_dpi(float dpi) { dpi_ = dpi; }
    float dpi() const { return dpi_; }

    // Computes pixel rects for child Win32 EDIT controls and WebView2 viewport
    LayoutMetrics compute_layout(UINT width_px, UINT height_px, bool sidebar_visible) const;

    // Renders the entire browser chrome + Native New Tab Page (when model.is_ntp == true)
    void render(const RenderModel& model);

    HitTarget hit_test(float dip_x, float dip_y) const;
    float max_sidebar_scroll() const { return max_sidebar_scroll_; }

    static constexpr float kTopBarDip = 46.0f;
    static constexpr float kSidebarDip = 252.0f;

private:
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> font_ui_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> font_bold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> font_small_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> font_clock_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;

    mutable std::vector<HitTarget> hit_targets_;
    mutable float max_sidebar_scroll_ = 0.0f;

    bool ensure_render_target();
    void draw_text(const std::string& utf8, const Microsoft::WRL::ComPtr<IDWriteTextFormat>& fmt, const D2D1_RECT_F& rc,
                   const D2D1_COLOR_F& color,
                   DWRITE_TEXT_ALIGNMENT halign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    void fill_round(const D2D1_RECT_F& rc, float r, const D2D1_COLOR_F& color);
    void stroke_round(const D2D1_RECT_F& rc, float r, const D2D1_COLOR_F& color, float width = 1.0f);
    bool point_in_rect(D2D1_POINT_2F pt, const D2D1_RECT_F& rc) const;
};

} // namespace zenlite::win
