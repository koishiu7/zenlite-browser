#include "d2d_renderer.hpp"
#include "win_utils.hpp"
#include "../core/utils.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace zenlite::win {

namespace {

D2D1_COLOR_F rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

D2D1_COLOR_F accent_color(const std::string& name, float a = 1.0f) {
    if (name == "coral") return rgba(242, 114, 108, a);
    if (name == "emerald") return rgba(52, 211, 153, a);
    if (name == "sky") return rgba(56, 189, 248, a);
    return rgba(139, 142, 248, a); // Soft Zen Indigo
}

// Deterministic refined badge palette per domain so Jira / GitHub / Docs are instantly scannable
D2D1_COLOR_F domain_badge_color(const std::string& url, float a = 0.24f) {
    if (url.find("atlassian") != std::string::npos || url.find("jira") != std::string::npos) {
        return rgba(38, 132, 255, a); // Atlassian Blue
    }
    if (url.find("github") != std::string::npos) return rgba(148, 163, 184, a);
    if (url.find("ycombinator") != std::string::npos) return rgba(255, 102, 0, a);
    if (url.find("wikipedia") != std::string::npos) return rgba(203, 213, 225, a);
    if (url.find("duckduckgo") != std::string::npos) return rgba(222, 88, 51, a);
    if (url.find("google") != std::string::npos) return rgba(66, 133, 244, a);

    // Hash hostname into curated muted tones
    size_t h = 2166136261u;
    for (char c : url) {
        if (c == '/' && h != 2166136261u) break;
        h ^= static_cast<unsigned char>(c);
        h *= 16777619u;
    }
    static const uint8_t kPal[][3] = {
        {99, 102, 241}, {14, 165, 233}, {16, 185, 129},
        {245, 158, 11}, {236, 72, 153}, {168, 85, 247}
    };
    const auto& p = kPal[h % 6];
    return rgba(p[0], p[1], p[2], a);
}

} // namespace

bool D2DRenderer::init(HWND hwnd) {
    hwnd_ = hwnd;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }

    auto make_fmt = [&](float size, DWRITE_FONT_WEIGHT w, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        dwrite_->CreateTextFormat(L"Segoe UI Variable Text", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", out.GetAddressOf());
        if (!out) {
            dwrite_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", out.GetAddressOf());
        }
        if (out) {
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
            dwrite_->CreateEllipsisTrimmingSign(out.Get(), ellipsis.GetAddressOf());
            out->SetTrimming(&trim, ellipsis.Get());
        }
    };

    make_fmt(12.8f, DWRITE_FONT_WEIGHT_NORMAL, font_ui_);
    make_fmt(12.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_bold_);
    make_fmt(10.8f, DWRITE_FONT_WEIGHT_MEDIUM, font_small_);
    make_fmt(9.8f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_tiny_);
    make_fmt(58.0f, DWRITE_FONT_WEIGHT_LIGHT, font_clock_);

    return ensure_render_target();
}

bool D2DRenderer::ensure_render_target() {
    if (rt_) return true;
    if (!factory_ || !hwnd_) return false;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        std::max<UINT>(1, static_cast<UINT>(rc.right - rc.left)),
        std::max<UINT>(1, static_cast<UINT>(rc.bottom - rc.top)));

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = dpi_;
    props.dpiY = dpi_;
    HRESULT hr = factory_->CreateHwndRenderTarget(
        props,
        D2D1::HwndRenderTargetProperties(hwnd_, sz),
        rt_.GetAddressOf());
    if (FAILED(hr)) return false;

    rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush_.GetAddressOf());
    return true;
}

void D2DRenderer::resize(UINT width_px, UINT height_px, float dpi) {
    dpi_ = dpi;
    if (!rt_) return;
    rt_->SetDpi(dpi_, dpi_);
    rt_->Resize(D2D1::SizeU(std::max<UINT>(1, width_px), std::max<UINT>(1, height_px)));
}

LayoutMetrics D2DRenderer::compute_layout(UINT width_px, UINT height_px, bool sidebar_visible,
                                          bool split_active, float split_ratio) const {
    LayoutMetrics m{};
    float scale = dpi_ / 96.0f;
    auto to_px = [scale](float dip) { return static_cast<LONG>(std::lround(dip * scale)); };

    float w = width_px / scale;
    float h = height_px / scale;

    // Zen Single-Sidebar Omnibox lives cleanly inside the left sidebar (y = 42..74)
    // Leaves room on right for 1-click Clear (x) + Bookmark star buttons
    if (sidebar_visible) {
        m.omnibox_edit_px = {to_px(30.0f), to_px(48.0f), to_px(kSidebarDip - 56.0f), to_px(68.0f)};
    } else {
        float ol = 148.0f;
        float or_ = std::max(ol + 140.0f, w - 260.0f);
        m.omnibox_edit_px = {to_px(ol + 18.0f), to_px(8.0f), to_px(or_ - 52.0f), to_px(28.0f)};
    }

    float vp_l = sidebar_visible ? (kSidebarDip + 4.0f) : 8.0f;
    float vp_t = kCaptionDip;
    float vp_r = std::max(vp_l + 120.0f, w - 8.0f);
    float vp_b = std::max(vp_t + 120.0f, h - 8.0f);
    m.viewport_px = {to_px(vp_l + 1.0f), to_px(vp_t + 1.0f), to_px(vp_r - 1.0f), to_px(vp_b - 1.0f)};

    if (split_active) {
        float usable_w = std::max(200.0f, (vp_r - vp_l) - kSplitGapDip);
        float r = std::clamp(split_ratio, 0.25f, 0.75f);
        float mid = vp_l + usable_w * r;
        m.split_left_px = {to_px(vp_l + 1.0f), to_px(vp_t + 1.0f), to_px(mid - 1.0f), to_px(vp_b - 1.0f)};
        m.split_divider_dip = D2D1::RectF(mid, vp_t, mid + kSplitGapDip, vp_b);
        m.split_right_px = {to_px(mid + kSplitGapDip + 1.0f), to_px(vp_t + 1.0f),
                            to_px(vp_r - 1.0f), to_px(vp_b - 1.0f)};
    } else {
        m.split_left_px = m.viewport_px;
        m.split_right_px = {};
        m.split_divider_dip = {};
    }

    // Centered Native NTP Search Box
    float cx = (vp_l + vp_r) * 0.5f;
    float cy = (vp_t + vp_b) * 0.45f;
    float sw = std::min(500.0f, (vp_r - vp_l) - 80.0f);
    m.ntp_edit_px = {to_px(cx - sw * 0.5f + 18.0f), to_px(cy - 10.0f),
                     to_px(cx + sw * 0.5f - 78.0f), to_px(cy + 12.0f)};
    return m;
}

bool D2DRenderer::point_in_rect(D2D1_POINT_2F pt, const D2D1_RECT_F& rc) const {
    return pt.x >= rc.left && pt.x <= rc.right && pt.y >= rc.top && pt.y <= rc.bottom;
}

void D2DRenderer::fill_round(const D2D1_RECT_F& rc, float r, const D2D1_COLOR_F& color) {
    brush_->SetColor(color);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, r, r), brush_.Get());
}

void D2DRenderer::stroke_round(const D2D1_RECT_F& rc, float r, const D2D1_COLOR_F& color, float width) {
    brush_->SetColor(color);
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(rc, r, r), brush_.Get(), width);
}

void D2DRenderer::draw_text(const std::string& utf8, const Microsoft::WRL::ComPtr<IDWriteTextFormat>& fmt,
                            const D2D1_RECT_F& rc, const D2D1_COLOR_F& color,
                            DWRITE_TEXT_ALIGNMENT halign, DWRITE_PARAGRAPH_ALIGNMENT valign) {
    if (!fmt || utf8.empty()) return;
    std::wstring w = utf8_to_wide(utf8);
    fmt->SetTextAlignment(halign);
    fmt->SetParagraphAlignment(valign);
    brush_->SetColor(color);
    rt_->DrawTextW(w.c_str(), static_cast<UINT32>(w.size()), fmt.Get(), rc, brush_.Get(),
                   D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// 100% Crisp Direct2D geometric vector icons (no blurry or mismatched emoji!)
void D2DRenderer::draw_vector_icon(HitRegionKind kind, const D2D1_RECT_F& rc,
                                   const D2D1_COLOR_F& color, bool active_state) {
    float cx = (rc.left + rc.right) * 0.5f;
    float cy = (rc.top + rc.bottom) * 0.5f;
    brush_->SetColor(color);
    constexpr float sw = 1.45f;

    switch (kind) {
        case HitRegionKind::BtnSidebar: {
            D2D1_RECT_F box = D2D1::RectF(cx - 6.5f, cy - 5.2f, cx + 6.5f, cy + 5.2f);
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(box, 2.0f, 2.0f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 2.0f, box.top), D2D1::Point2F(cx - 2.0f, box.bottom), brush_.Get(), sw);
            if (active_state) {
                rt_->FillRectangle(D2D1::RectF(box.left + 1.2f, box.top + 1.2f, cx - 2.2f, box.bottom - 1.2f), brush_.Get());
            }
            break;
        }
        case HitRegionKind::BtnBack: {
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy - 4.5f), D2D1::Point2F(cx - 2.5f, cy), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy), D2D1::Point2F(cx + 2.5f, cy + 4.5f), brush_.Get(), sw);
            break;
        }
        case HitRegionKind::BtnForward: {
            rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy - 4.5f), D2D1::Point2F(cx + 2.5f, cy), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy), D2D1::Point2F(cx - 2.5f, cy + 4.5f), brush_.Get(), sw);
            break;
        }
        case HitRegionKind::BtnReload: {
            if (active_state) {
                // Stop 'X'
                rt_->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy + 4.0f), brush_.Get(), sw);
                rt_->DrawLine(D2D1::Point2F(cx + 4.0f, cy - 4.0f), D2D1::Point2F(cx - 4.0f, cy + 4.0f), brush_.Get(), sw);
            } else {
                rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 4.6f, 4.6f), brush_.Get(), sw);
                // Small arrowhead at top-right
                rt_->DrawLine(D2D1::Point2F(cx + 2.2f, cy - 5.2f), D2D1::Point2F(cx + 5.2f, cy - 2.0f), brush_.Get(), sw);
            }
            break;
        }
        case HitRegionKind::BtnSplitView: {
            D2D1_RECT_F box = D2D1::RectF(cx - 6.5f, cy - 5.2f, cx + 6.5f, cy + 5.2f);
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(box, 2.0f, 2.0f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx, box.top), D2D1::Point2F(cx, box.bottom), brush_.Get(), sw);
            if (active_state) {
                D2D1_COLOR_F fillc = color;
                fillc.a *= 0.30f;
                brush_->SetColor(fillc);
                rt_->FillRectangle(D2D1::RectF(box.left + 1.0f, box.top + 1.0f, box.right - 1.0f, box.bottom - 1.0f), brush_.Get());
            }
            break;
        }
        case HitRegionKind::BtnQuickSwitch: {
            // Magnifying glass icon
            rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 1.5f, cy - 1.5f), 4.2f, 4.2f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 1.8f, cy + 1.8f), D2D1::Point2F(cx + 5.5f, cy + 5.5f), brush_.Get(), sw);
            break;
        }
        case HitRegionKind::BtnShield: {
            // Minimalist shield outline
            D2D1_RECT_F box = D2D1::RectF(cx - 4.8f, cy - 5.4f, cx + 4.8f, cy + 1.8f);
            rt_->DrawLine(D2D1::Point2F(box.left, box.top), D2D1::Point2F(box.right, box.top), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(box.left, box.top), D2D1::Point2F(box.left, box.bottom), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(box.right, box.top), D2D1::Point2F(box.right, box.bottom), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(box.left, box.bottom), D2D1::Point2F(cx, cy + 5.8f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(box.right, box.bottom), D2D1::Point2F(cx, cy + 5.8f), brush_.Get(), sw);
            if (active_state) {
                rt_->DrawLine(D2D1::Point2F(cx - 2.0f, cy - 0.5f), D2D1::Point2F(cx - 0.3f, cy + 1.6f), brush_.Get(), sw);
                rt_->DrawLine(D2D1::Point2F(cx - 0.3f, cy + 1.6f), D2D1::Point2F(cx + 2.6f, cy - 2.4f), brush_.Get(), sw);
            }
            break;
        }
        case HitRegionKind::BtnBookmarksMenu: {
            // Bookmark ribbon icon
            rt_->DrawLine(D2D1::Point2F(cx - 4.2f, cy - 5.5f), D2D1::Point2F(cx + 4.2f, cy - 5.5f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 4.2f, cy - 5.5f), D2D1::Point2F(cx - 4.2f, cy + 5.5f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 4.2f, cy - 5.5f), D2D1::Point2F(cx + 4.2f, cy + 5.5f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 4.2f, cy + 5.5f), D2D1::Point2F(cx, cy + 2.2f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 4.2f, cy + 5.5f), D2D1::Point2F(cx, cy + 2.2f), brush_.Get(), sw);
            break;
        }
        case HitRegionKind::BtnSettings: {
            // 3 minimalist horizontal dots (...)
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 4.5f, cy), 1.3f, 1.3f), brush_.Get());
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 1.3f, 1.3f), brush_.Get());
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 4.5f, cy), 1.3f, 1.3f), brush_.Get());
            break;
        }
        case HitRegionKind::WinMinimize: {
            rt_->DrawLine(D2D1::Point2F(cx - 5.0f, cy), D2D1::Point2F(cx + 5.0f, cy), brush_.Get(), 1.2f);
            break;
        }
        case HitRegionKind::WinMaximize: {
            if (active_state) {
                // Restore overlapping squares
                rt_->DrawRectangle(D2D1::RectF(cx - 4.5f, cy - 2.5f, cx + 2.5f, cy + 4.5f), brush_.Get(), 1.1f);
                rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy - 4.5f), brush_.Get(), 1.1f);
                rt_->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 2.5f), brush_.Get(), 1.1f);
            } else {
                rt_->DrawRectangle(D2D1::RectF(cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f), brush_.Get(), 1.1f);
            }
            break;
        }
        case HitRegionKind::WinClose: {
            rt_->DrawLine(D2D1::Point2F(cx - 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 4.5f), brush_.Get(), 1.25f);
            rt_->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx - 4.5f, cy + 4.5f), brush_.Get(), 1.25f);
            break;
        }
        default: break;
    }
}

void D2DRenderer::render(const RenderModel& model) {
    if (!ensure_render_target()) return;

    hit_targets_.clear();
    D2D1_SIZE_F sz = rt_->GetSize();
    float w = sz.width;
    float h = sz.height;

    const bool dark = model.dark_theme;
    // Refined Zen Browser obsidian palette (low-contrast calm chrome, never garish)
    const D2D1_COLOR_F shell_bg = dark ? rgba(19, 20, 26) : rgba(236, 238, 243);
    const D2D1_COLOR_F surface = dark ? rgba(255, 255, 255, 0.055f) : rgba(0, 0, 0, 0.045f);
    const D2D1_COLOR_F surface_hover = dark ? rgba(255, 255, 255, 0.095f) : rgba(0, 0, 0, 0.08f);
    const D2D1_COLOR_F surface_active = dark ? rgba(255, 255, 255, 0.12f) : rgba(255, 255, 255, 0.92f);
    const D2D1_COLOR_F omnibox_bg = dark ? rgba(28, 30, 39) : rgba(255, 255, 255);
    const D2D1_COLOR_F border = dark ? rgba(255, 255, 255, 0.075f) : rgba(0, 0, 0, 0.09f);
    const D2D1_COLOR_F hairline = dark ? rgba(255, 255, 255, 0.06f) : rgba(0, 0, 0, 0.07f);
    const D2D1_COLOR_F text_pri = dark ? rgba(235, 237, 244) : rgba(24, 26, 32);
    const D2D1_COLOR_F text_sec = dark ? rgba(154, 161, 178) : rgba(88, 95, 110);
    const D2D1_COLOR_F text_muted = dark ? rgba(104, 111, 128) : rgba(136, 144, 160);
    const D2D1_COLOR_F acc = accent_color(model.accent, 1.0f);
    const D2D1_COLOR_F acc_soft = accent_color(model.accent, 0.16f);

    rt_->BeginDraw();
    rt_->Clear(shell_bg);

    // Subtle Zen top-left ambient tint behind sidebar
    if (dark && model.sidebar_visible) {
        fill_round(D2D1::RectF(-40.0f, -40.0f, kSidebarDip + 20.0f, 180.0f), 80.0f,
                   accent_color(model.accent, 0.045f));
    }

    auto draw_vbtn = [&](float x, float y, float bw, float bh, HitRegionKind kind,
                         bool enabled = true, bool active = false, bool danger_hover = false) {
        D2D1_RECT_F rc = D2D1::RectF(x, y, x + bw, y + bh);
        hit_targets_.push_back({kind, -1, rc});
        bool hov = enabled && point_in_rect(model.hover_dip, rc);
        if (hov && danger_hover) fill_round(rc, 0.0f, rgba(220, 38, 38, 0.88f));
        else if (active && !danger_hover && kind != HitRegionKind::WinMaximize && kind != HitRegionKind::BtnReload)
            fill_round(rc, 7.0f, acc_soft);
        else if (hov) fill_round(rc, danger_hover ? 0.0f : 7.0f, surface_hover);

        D2D1_COLOR_F fg = (hov && danger_hover) ? rgba(255, 255, 255)
                          : (active && kind != HitRegionKind::WinMaximize && kind != HitRegionKind::BtnReload)
                                ? acc
                                : (hov ? text_pri : text_sec);
        if (!enabled) fg.a = 0.28f;
        draw_vector_icon(kind, rc, fg, active);
    };

    // === 1. Integrated Frameless Caption Strip (Top 36 dip) ===
    // Right-aligned native-style window controls (Min / Max / Close)
    draw_vbtn(w - 138.0f, 0.0f, 46.0f, kCaptionDip, HitRegionKind::WinMinimize, true, false);
    draw_vbtn(w - 92.0f, 0.0f, 46.0f, kCaptionDip, HitRegionKind::WinMaximize, true, model.maximized);
    draw_vbtn(w - 46.0f, 0.0f, 46.0f, kCaptionDip, HitRegionKind::WinClose, true, false, true);

    // Compact RAM status pill in caption bar right next to window controls
    D2D1_RECT_F cap_ram = D2D1::RectF(w - 224.0f, 6.0f, w - 148.0f, 30.0f);
    hit_targets_.push_back({HitRegionKind::BtnRamPill, -1, cap_ram});
    bool ram_hov = point_in_rect(model.hover_dip, cap_ram);
    fill_round(cap_ram, 12.0f, ram_hov ? acc_soft : surface);
    draw_text(format_memory_mb_core(model.mem.total_browser_mb), font_tiny_, cap_ram,
              ram_hov ? acc : text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);

    // When sidebar is collapsed (Zen Compact Mode), show slim nav + omnibox in caption strip!
    if (!model.sidebar_visible) {
        draw_vbtn(10.0f, 4.0f, 28.0f, 28.0f, HitRegionKind::BtnSidebar, true, false);
        draw_vbtn(42.0f, 4.0f, 28.0f, 28.0f, HitRegionKind::BtnBack, model.can_back);
        draw_vbtn(72.0f, 4.0f, 28.0f, 28.0f, HitRegionKind::BtnForward, model.can_forward);
        draw_vbtn(102.0f, 4.0f, 28.0f, 28.0f, HitRegionKind::BtnReload, !model.is_ntp, model.is_loading);

        float ol = 148.0f;
        float or_ = std::max(ol + 140.0f, w - 260.0f);
        D2D1_RECT_F orc = D2D1::RectF(ol, 5.0f, or_, 31.0f);
        fill_round(orc, 13.0f, omnibox_bg);
        stroke_round(orc, 13.0f, border, 1.0f);

        // 1-click Clear URL 'x' button in compact mode
        D2D1_RECT_F crc = D2D1::RectF(orc.right - 46.0f, orc.top + 3.0f, orc.right - 26.0f, orc.bottom - 3.0f);
        hit_targets_.push_back({HitRegionKind::BtnClearUrl, -1, crc});
        bool chov = point_in_rect(model.hover_dip, crc);
        if (chov) fill_round(crc, 6.0f, surface_hover);
        {
            float cx = (crc.left + crc.right) * 0.5f;
            float cy = (crc.top + crc.bottom) * 0.5f;
            brush_->SetColor(chov ? text_pri : text_muted);
            rt_->DrawLine(D2D1::Point2F(cx - 3.2f, cy - 3.2f), D2D1::Point2F(cx + 3.2f, cy + 3.2f), brush_.Get(), 1.25f);
            rt_->DrawLine(D2D1::Point2F(cx + 3.2f, cy - 3.2f), D2D1::Point2F(cx - 3.2f, cy + 3.2f), brush_.Get(), 1.25f);
        }

        D2D1_RECT_F src = D2D1::RectF(orc.right - 25.0f, orc.top + 3.0f, orc.right - 4.0f, orc.bottom - 3.0f);
        hit_targets_.push_back({HitRegionKind::BtnBookmark, -1, src});
        if (point_in_rect(model.hover_dip, src)) fill_round(src, 6.0f, surface_hover);
        draw_text(model.bookmarked ? "★" : "☆", font_small_, src,
                  model.bookmarked ? rgba(251, 191, 36) : text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        // Subtle active tab title in the top caption area above the webpage (draggable titlebar!)
        std::string cap_title = model.active_title;
        if (model.split_active && !model.split_title.empty()) {
            cap_title = shorten_label(model.active_title, 28) + "   |   " + shorten_label(model.split_title, 28);
        }
        draw_text(cap_title, font_small_,
                  D2D1::RectF(kSidebarDip + 14.0f, 0.0f, w - 236.0f, kCaptionDip),
                  text_muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // === 2. Authentic Zen Single-Sidebar (Full height from y=0 to h) ===
    if (model.sidebar_visible) {
        // Row 1 (y = 5..33): Compact Zen toolbar right inside sidebar top!
        draw_vbtn(10.0f, 5.0f, 28.0f, 28.0f, HitRegionKind::BtnSidebar, true, true);
        draw_vbtn(40.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnBack, model.can_back);
        draw_vbtn(68.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnForward, model.can_forward);
        draw_vbtn(96.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnReload, !model.is_ntp, model.is_loading);

        draw_vbtn(kSidebarDip - 114.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnSplitView, true, model.split_active);
        draw_vbtn(kSidebarDip - 86.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnShield, true, model.adblock_enabled);
        draw_vbtn(kSidebarDip - 58.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnBookmarksMenu, true, false);
        draw_vbtn(kSidebarDip - 32.0f, 5.0f, 26.0f, 28.0f, HitRegionKind::BtnSettings, true, false);

        // Row 2 (y = 42..74): Zen Sidebar URL Pill (wraps native omnibox EDIT)
        D2D1_RECT_F url_rc = D2D1::RectF(10.0f, 42.0f, kSidebarDip - 10.0f, 74.0f);
        fill_round(url_rc, 10.0f, omnibox_bg);
        stroke_round(url_rc, 10.0f, border, 1.0f);

        // Minimalist security dot (emerald for https, muted for ntp)
        brush_->SetColor(model.is_ntp ? text_muted : rgba(52, 211, 153));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(20.0f, 58.0f), 3.0f, 3.0f), brush_.Get());

        // 1-click Clear URL 'x' button inside URL pill
        D2D1_RECT_F clr_rc = D2D1::RectF(url_rc.right - 46.0f, url_rc.top + 4.0f, url_rc.right - 25.0f, url_rc.bottom - 4.0f);
        hit_targets_.push_back({HitRegionKind::BtnClearUrl, -1, clr_rc});
        bool clr_hov = point_in_rect(model.hover_dip, clr_rc);
        if (clr_hov) fill_round(clr_rc, 6.0f, surface_hover);
        {
            float cx = (clr_rc.left + clr_rc.right) * 0.5f;
            float cy = (clr_rc.top + clr_rc.bottom) * 0.5f;
            brush_->SetColor(clr_hov ? text_pri : text_muted);
            rt_->DrawLine(D2D1::Point2F(cx - 3.3f, cy - 3.3f), D2D1::Point2F(cx + 3.3f, cy + 3.3f), brush_.Get(), 1.3f);
            rt_->DrawLine(D2D1::Point2F(cx + 3.3f, cy - 3.3f), D2D1::Point2F(cx - 3.3f, cy + 3.3f), brush_.Get(), 1.3f);
        }

        // Bookmark star inside URL pill
        D2D1_RECT_F star_rc = D2D1::RectF(url_rc.right - 24.0f, url_rc.top + 4.0f, url_rc.right - 3.0f, url_rc.bottom - 4.0f);
        hit_targets_.push_back({HitRegionKind::BtnBookmark, -1, star_rc});
        if (point_in_rect(model.hover_dip, star_rc)) fill_round(star_rc, 6.0f, surface_hover);
        draw_text(model.bookmarked ? "★" : "☆", font_small_, star_rc,
                  model.bookmarked ? rgba(251, 191, 36) : text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);

        float y = 84.0f;

        // Partition pinned Essentials vs workspace tabs
        std::vector<const TabRenderItem*> pinned;
        std::vector<const TabRenderItem*> normal;
        for (const auto& t : model.tabs) {
            if (t.pinned) pinned.push_back(&t);
            else normal.push_back(&t);
        }

        // Row 3: Zen Essentials (Clean 3-col squircle tiles with domain monogram badges)
        if (!pinned.empty()) {
            float tile_w = (kSidebarDip - 20.0f - 12.0f) / 3.0f;
            for (size_t i = 0; i < pinned.size(); ++i) {
                int col = static_cast<int>(i % 3);
                int row = static_cast<int>(i / 3);
                float tx = 10.0f + col * (tile_w + 6.0f);
                float ty = y + row * 44.0f;
                D2D1_RECT_F trc = D2D1::RectF(tx, ty, tx + tile_w, ty + 38.0f);
                hit_targets_.push_back({HitRegionKind::EssentialTile, pinned[i]->id, trc});

                bool hov = point_in_rect(model.hover_dip, trc);
                fill_round(trc, 10.0f, pinned[i]->active ? surface_active : (hov ? surface_hover : surface));
                if (pinned[i]->active) stroke_round(trc, 10.0f, border, 1.0f);

                // Domain monogram badge centered inside tile
                float bsz = 22.0f;
                float bx = (trc.left + trc.right - bsz) * 0.5f;
                float by = (trc.top + trc.bottom - bsz) * 0.5f;
                D2D1_RECT_F brc = D2D1::RectF(bx, by, bx + bsz, by + bsz);
                fill_round(brc, 6.0f, domain_badge_color(pinned[i]->url,
                                                         pinned[i]->state == TabLifecycleState::Discarded ? 0.14f : 0.30f));
                D2D1_COLOR_F tfg = text_pri;
                if (pinned[i]->state == TabLifecycleState::Discarded) tfg.a = 0.55f;
                draw_text(extract_host_monogram(pinned[i]->url, pinned[i]->title), font_bold_, brc,
                          tfg, DWRITE_TEXT_ALIGNMENT_CENTER);

                // Tiny status dot at top-right corner of tile
                if (pinned[i]->state == TabLifecycleState::Frozen) {
                    brush_->SetColor(rgba(56, 189, 248, 0.85f));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(trc.right - 7.0f, trc.top + 7.0f), 2.3f, 2.3f), brush_.Get());
                } else if (pinned[i]->state == TabLifecycleState::Active) {
                    brush_->SetColor(rgba(52, 211, 153, 0.85f));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(trc.right - 7.0f, trc.top + 7.0f), 2.3f, 2.3f), brush_.Get());
                }
            }
            int rows = static_cast<int>((pinned.size() + 2) / 3);
            y += rows * 44.0f + 4.0f;

            // Subtle Zen hairline divider
            brush_->SetColor(hairline);
            rt_->DrawLine(D2D1::Point2F(14.0f, y), D2D1::Point2F(kSidebarDip - 14.0f, y), brush_.Get(), 1.0f);
            y += 10.0f;
        }

        // Row 4: Scrollable Zen Vertical Tabs
        float list_bottom = std::max(y + 40.0f, h - 128.0f);
        float list_view_h = std::max(1.0f, list_bottom - y);
        float content_h = static_cast<float>(normal.size()) * 36.0f;
        max_sidebar_scroll_ = std::max(0.0f, content_h - list_view_h);
        float clamped_scroll = std::clamp(model.sidebar_scroll_y, 0.0f, max_sidebar_scroll_);

        rt_->PushAxisAlignedClip(D2D1::RectF(0.0f, y, kSidebarDip, list_bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        float ty = y - clamped_scroll;
        for (const TabRenderItem* t : normal) {
            D2D1_RECT_F rrc = D2D1::RectF(10.0f, ty, kSidebarDip - 12.0f, ty + 32.0f);
            bool hov = point_in_rect(model.hover_dip, rrc);
            if (rrc.bottom >= y && rrc.top <= list_bottom) {
                hit_targets_.push_back({HitRegionKind::TabItem, t->id, rrc});
                if (t->active) {
                    fill_round(rrc, 8.0f, surface_active);
                    stroke_round(rrc, 8.0f, border, 1.0f);
                } else if (t->in_split) {
                    fill_round(rrc, 8.0f, acc_soft);
                } else if (hov) {
                    fill_round(rrc, 8.0f, surface_hover);
                }

                // Colored domain monogram avatar (18x18 squircle)
                D2D1_RECT_F av = D2D1::RectF(rrc.left + 7.0f, rrc.top + 7.0f, rrc.left + 25.0f, rrc.top + 25.0f);
                bool sleeping = (t->state == TabLifecycleState::Discarded);
                bool frozen = (t->state == TabLifecycleState::Frozen);
                fill_round(av, 5.5f, domain_badge_color(t->url, sleeping ? 0.14f : 0.34f));
                D2D1_COLOR_F av_fg = text_pri;
                if (sleeping) av_fg.a = 0.50f;
                draw_text(extract_host_monogram(t->url, t->title), font_tiny_, av, av_fg, DWRITE_TEXT_ALIGNMENT_CENTER);

                // Subtle frozen/split dot on avatar corner
                if (frozen) {
                    brush_->SetColor(rgba(56, 189, 248, 0.90f));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(av.right, av.bottom), 2.3f, 2.3f), brush_.Get());
                } else if (t->in_split) {
                    brush_->SetColor(acc);
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(av.right, av.bottom), 2.5f, 2.5f), brush_.Get());
                }

                float right_limit = rrc.right - 8.0f;

                // Clean hover-only close 'x' (keeps sidebar calm like real Zen Browser!)
                if (hov || t->active) {
                    D2D1_RECT_F crc = D2D1::RectF(rrc.right - 24.0f, rrc.top + 6.0f, rrc.right - 4.0f, rrc.bottom - 6.0f);
                    hit_targets_.push_back({HitRegionKind::TabClose, t->id, crc});
                    bool chov = point_in_rect(model.hover_dip, crc);
                    if (chov) fill_round(crc, 5.0f, surface_hover);
                    D2D1_COLOR_F xcol = chov ? text_pri : text_muted;
                    float xcx = (crc.left + crc.right) * 0.5f;
                    float xcy = (crc.top + crc.bottom) * 0.5f;
                    brush_->SetColor(xcol);
                    rt_->DrawLine(D2D1::Point2F(xcx - 3.2f, xcy - 3.2f), D2D1::Point2F(xcx + 3.2f, xcy + 3.2f), brush_.Get(), 1.2f);
                    rt_->DrawLine(D2D1::Point2F(xcx + 3.2f, xcy - 3.2f), D2D1::Point2F(xcx - 3.2f, xcy + 3.2f), brush_.Get(), 1.2f);
                    right_limit = crc.left - 3.0f;
                }

                if (t->playing_audio) {
                    D2D1_RECT_F mrc = D2D1::RectF(right_limit - 18.0f, rrc.top + 6.0f, right_limit, rrc.bottom - 6.0f);
                    hit_targets_.push_back({HitRegionKind::TabMute, t->id, mrc});
                    draw_text(t->muted ? "×" : "♪", font_small_, mrc, acc, DWRITE_TEXT_ALIGNMENT_CENTER);
                    right_limit = mrc.left - 3.0f;
                } else if (t->estimated_mb >= 1.0 && hov) {
                    std::string mb_txt = format_memory_mb_core(t->estimated_mb);
                    D2D1_RECT_F brc = D2D1::RectF(right_limit - 40.0f, rrc.top, right_limit, rrc.bottom);
                    draw_text(mb_txt, font_tiny_, brc, text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
                    right_limit = brc.left - 3.0f;
                }

                D2D1_COLOR_F tfg = t->active ? text_pri : (sleeping ? text_muted : text_sec);
                draw_text(t->title.empty() ? "新标签页" : t->title, font_ui_,
                          D2D1::RectF(av.right + 8.0f, rrc.top, right_limit, rrc.bottom), tfg);
            }
            ty += 36.0f;
        }

        if (max_sidebar_scroll_ > 0.5f) {
            float thumb_h = std::max(24.0f, list_view_h * (list_view_h / content_h));
            float scroll_ratio = clamped_scroll / max_sidebar_scroll_;
            float thumb_y = y + scroll_ratio * (list_view_h - thumb_h);
            fill_round(D2D1::RectF(kSidebarDip - 5.0f, thumb_y, kSidebarDip - 2.0f, thumb_y + thumb_h),
                       1.5f, rgba(160, 170, 195, 0.30f));
        }
        rt_->PopAxisAlignedClip();

        // Row 5: Borderless Zen "+ 新建标签页" + Quick Switcher "Ctrl+K" pill
        D2D1_RECT_F new_rc = D2D1::RectF(10.0f, h - 122.0f, kSidebarDip - 64.0f, h - 92.0f);
        hit_targets_.push_back({HitRegionKind::BtnNewTab, -1, new_rc});
        bool nhov = point_in_rect(model.hover_dip, new_rc);
        if (nhov) fill_round(new_rc, 8.0f, surface_hover);
        draw_text("+   新建标签页", font_ui_,
                  D2D1::RectF(new_rc.left + 8.0f, new_rc.top, new_rc.right, new_rc.bottom),
                  nhov ? text_pri : text_sec);

        D2D1_RECT_F qs_rc = D2D1::RectF(kSidebarDip - 58.0f, h - 120.0f, kSidebarDip - 10.0f, h - 94.0f);
        hit_targets_.push_back({HitRegionKind::BtnQuickSwitch, -1, qs_rc});
        bool qhov = point_in_rect(model.hover_dip, qs_rc);
        fill_round(qs_rc, 7.0f, qhov ? acc_soft : surface);
        draw_text("Ctrl+K", font_tiny_, qs_rc, qhov ? acc : text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);

        // Row 6: Minimalist Memory Strip (compact, calm, unobtrusive)
        brush_->SetColor(hairline);
        rt_->DrawLine(D2D1::Point2F(14.0f, h - 86.0f), D2D1::Point2F(kSidebarDip - 14.0f, h - 86.0f), brush_.Get(), 1.0f);

        std::ostringstream mem_info;
        mem_info << format_memory_mb_core(model.mem.total_browser_mb)
                 << " · 系统 " << static_cast<int>(model.mem.sys_used_percent) << "%";
        draw_text(mem_info.str(), font_small_,
                  D2D1::RectF(12.0f, h - 80.0f, kSidebarDip - 62.0f, h - 60.0f), text_sec);

        D2D1_RECT_F purge_rc = D2D1::RectF(kSidebarDip - 56.0f, h - 79.0f, kSidebarDip - 10.0f, h - 59.0f);
        hit_targets_.push_back({HitRegionKind::BtnPurge, -1, purge_rc});
        bool phov = point_in_rect(model.hover_dip, purge_rc);
        fill_round(purge_rc, 6.0f, phov ? acc_soft : surface);
        draw_text("释放", font_tiny_, purge_rc, phov ? acc : text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);

        // Slim 3px memory progress line
        D2D1_RECT_F track = D2D1::RectF(12.0f, h - 52.0f, kSidebarDip - 12.0f, h - 49.0f);
        fill_round(track, 1.5f, surface);
        double frac = std::clamp(model.mem.total_browser_mb / std::max(100.0, model.budget_mb * 1.2), 0.03, 1.0);
        D2D1_RECT_F fill_bar = D2D1::RectF(track.left, track.top,
                                           track.left + static_cast<float>((track.right - track.left) * frac),
                                           track.bottom);
        D2D1_COLOR_F bar_c = rgba(52, 211, 153);
        if (model.mem.sys_used_percent >= 90.0 || model.mem.total_browser_mb > model.budget_mb) {
            bar_c = rgba(248, 113, 113);
        } else if (model.mem.sys_used_percent >= 84.0 || model.mem.total_browser_mb > model.budget_mb * 0.75) {
            bar_c = rgba(251, 191, 36);
        }
        fill_round(fill_bar, 1.5f, bar_c);

        // Row 7: Minimalist Zen Workspace Switcher
        D2D1_RECT_F ws_bar = D2D1::RectF(10.0f, h - 40.0f, kSidebarDip - 10.0f, h - 10.0f);
        fill_round(ws_bar, 8.0f, surface);
        if (!model.workspaces.empty()) {
            float bw = (ws_bar.right - ws_bar.left - 6.0f) / static_cast<float>(model.workspaces.size());
            for (size_t i = 0; i < model.workspaces.size(); ++i) {
                const auto& ws = model.workspaces[i];
                D2D1_RECT_F brc = D2D1::RectF(ws_bar.left + 3.0f + i * bw, ws_bar.top + 3.0f,
                                              ws_bar.left + 3.0f + (i + 1) * bw - 2.0f, ws_bar.bottom - 3.0f);
                hit_targets_.push_back({HitRegionKind::WorkspaceBtn, ws.id, brc});
                bool whov = point_in_rect(model.hover_dip, brc);
                if (ws.active) fill_round(brc, 6.0f, surface_active);
                else if (whov) fill_round(brc, 6.0f, surface_hover);
                draw_text(ws.name, font_small_, brc,
                          ws.active ? text_pri : (whov ? text_pri : text_muted),
                          DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
    }

    // === 3. Main Viewport Frame (Single or Zen Split View) ===
    float vp_l = model.sidebar_visible ? (kSidebarDip + 4.0f) : 8.0f;
    float vp_t = kCaptionDip;
    float vp_r = std::max(vp_l + 120.0f, w - 8.0f);
    float vp_b = std::max(vp_t + 120.0f, h - 8.0f);

    if (model.is_loading) {
        D2D1_RECT_F lrc = D2D1::RectF(vp_l + 8.0f, vp_t - 2.5f, vp_l + (vp_r - vp_l) * 0.58f, vp_t);
        fill_round(lrc, 1.5f, acc);
    }

    if (model.split_active) {
        float usable_w = std::max(200.0f, (vp_r - vp_l) - kSplitGapDip);
        float mid = vp_l + usable_w * std::clamp(model.split_ratio, 0.25f, 0.75f);
        D2D1_RECT_F l_rc = D2D1::RectF(vp_l, vp_t, mid, vp_b);
        D2D1_RECT_F r_rc = D2D1::RectF(mid + kSplitGapDip, vp_t, vp_r, vp_b);
        D2D1_RECT_F div_rc = D2D1::RectF(mid, vp_t, mid + kSplitGapDip, vp_b);

        fill_round(l_rc, 10.0f, dark ? rgba(14, 16, 22) : rgba(245, 247, 251));
        stroke_round(l_rc, 10.0f, border, 1.0f);
        fill_round(r_rc, 10.0f, dark ? rgba(14, 16, 22) : rgba(245, 247, 251));
        stroke_round(r_rc, 10.0f, border, 1.0f);

        hit_targets_.push_back({HitRegionKind::SplitDivider, -1, div_rc});
        bool dhov = point_in_rect(model.hover_dip, div_rc);
        float dcy = (vp_t + vp_b) * 0.5f;
        fill_round(D2D1::RectF(mid + 2.5f, dcy - 24.0f, mid + kSplitGapDip - 2.5f, dcy + 24.0f),
                   2.0f, dhov ? acc : border);
    } else {
        D2D1_RECT_F vp_rc = D2D1::RectF(vp_l, vp_t, vp_r, vp_b);
        fill_round(vp_rc, 10.0f, dark ? rgba(14, 16, 22) : rgba(245, 247, 251));
        stroke_round(vp_rc, 10.0f, border, 1.0f);
    }

    // === 4. Native Zero-WebView2 New Tab Page ===
    if (model.is_ntp && !model.split_active) {
        float cx = (vp_l + vp_r) * 0.5f;
        float cy = (vp_t + vp_b) * 0.45f;
        float sw = std::min(500.0f, (vp_r - vp_l) - 80.0f);

        draw_text(model.clock_text.empty() ? "--:--" : model.clock_text, font_clock_,
                  D2D1::RectF(cx - 200.0f, cy - 135.0f, cx + 200.0f, cy - 58.0f),
                  text_pri, DWRITE_TEXT_ALIGNMENT_CENTER);
        draw_text("ZenLite · Ctrl+K 极速切换标签 · Ctrl+Alt+S 分屏双开", font_ui_,
                  D2D1::RectF(cx - 260.0f, cy - 52.0f, cx + 260.0f, cy - 28.0f),
                  text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);

        D2D1_RECT_F s_rc = D2D1::RectF(cx - sw * 0.5f, cy - 21.0f, cx + sw * 0.5f, cy + 23.0f);
        fill_round(s_rc, 22.0f, omnibox_bg);
        stroke_round(s_rc, 22.0f, border, 1.0f);

        D2D1_RECT_F go_rc = D2D1::RectF(s_rc.right - 70.0f, s_rc.top + 6.0f, s_rc.right - 6.0f, s_rc.bottom - 6.0f);
        hit_targets_.push_back({HitRegionKind::NtpGoBtn, -1, go_rc});
        fill_round(go_rc, 16.0f, acc);
        draw_text("前往", font_bold_, go_rc, rgba(255, 255, 255), DWRITE_TEXT_ALIGNMENT_CENTER);

        struct Quick { const char* mono; const char* name; const char* url; };
        const Quick sites[] = {
            {"G", "GitHub", "https://github.com"},
            {"D", "DuckDuckGo", "https://duckduckgo.com"},
            {"W", "Wikipedia", "https://zh.wikipedia.org"},
            {"Y", "Hacker News", "https://news.ycombinator.com"}
        };
        float tile_w = 112.0f;
        float gap = 12.0f;
        float total_w = 4 * tile_w + 3 * gap;
        float sx = cx - total_w * 0.5f;
        for (int i = 0; i < 4; ++i) {
            D2D1_RECT_F trc = D2D1::RectF(sx + i * (tile_w + gap), cy + 44.0f,
                                          sx + i * (tile_w + gap) + tile_w, cy + 114.0f);
            hit_targets_.push_back({HitRegionKind::NtpTile, i, trc});
            bool hov = point_in_rect(model.hover_dip, trc);
            fill_round(trc, 12.0f, hov ? surface_hover : surface);
            stroke_round(trc, 12.0f, border, 1.0f);

            D2D1_RECT_F ico = D2D1::RectF(trc.left + 38.0f, trc.top + 13.0f, trc.right - 38.0f, trc.top + 41.0f);
            fill_round(ico, 8.0f, domain_badge_color(sites[i].url, 0.30f));
            draw_text(sites[i].mono, font_bold_, ico, text_pri, DWRITE_TEXT_ALIGNMENT_CENTER);
            draw_text(sites[i].name, font_small_,
                      D2D1::RectF(trc.left + 6.0f, trc.top + 48.0f, trc.right - 6.0f, trc.bottom - 6.0f),
                      text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        std::ostringstream hint;
        hint << (model.engine_running ? "WebView2 按需运行中" : "0 WebView2 进程待机中")
             << "  ·  当前 " << format_memory_mb_core(model.mem.total_browser_mb)
             << "  ·  系统内存 " << static_cast<int>(model.mem.sys_used_percent)
             << "%  ·  Ctrl+Shift+S 释放";
        D2D1_RECT_F hrc = D2D1::RectF(cx - 260.0f, cy + 136.0f, cx + 260.0f, cy + 162.0f);
        fill_round(hrc, 13.0f, surface);
        draw_text(hint.str(), font_small_, hrc, text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        rt_.Reset();
        brush_.Reset();
    }
}

HitTarget D2DRenderer::hit_test(float dip_x, float dip_y) const {
    D2D1_POINT_2F pt = D2D1::Point2F(dip_x, dip_y);
    for (auto it = hit_targets_.rbegin(); it != hit_targets_.rend(); ++it) {
        if (point_in_rect(pt, it->rect)) return *it;
    }
    return {};
}

} // namespace zenlite::win
