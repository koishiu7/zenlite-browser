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
    return rgba(124, 127, 245, a); // Zen indigo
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

    make_fmt(13.0f, DWRITE_FONT_WEIGHT_NORMAL, font_ui_);
    make_fmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_bold_);
    make_fmt(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_small_);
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

LayoutMetrics D2DRenderer::compute_layout(UINT width_px, UINT height_px, bool sidebar_visible) const {
    LayoutMetrics m{};
    float scale = dpi_ / 96.0f;
    auto to_px = [scale](float dip) { return static_cast<LONG>(std::lround(dip * scale)); };

    float w = width_px / scale;
    float h = height_px / scale;

    // Top bar omnibox sits between nav buttons (x=158) and right controls (w - 266)
    float omni_l = 158.0f;
    float omni_r = std::max(omni_l + 140.0f, w - 266.0f);
    m.omnibox_edit_px = {to_px(omni_l + 24.0f), to_px(13.0f), to_px(omni_r - 30.0f), to_px(33.0f)};

    float vp_l = sidebar_visible ? (kSidebarDip + 6.0f) : 8.0f;
    float vp_t = kTopBarDip + 2.0f;
    float vp_r = std::max(vp_l + 100.0f, w - 8.0f);
    float vp_b = std::max(vp_t + 100.0f, h - 8.0f);
    m.viewport_px = {to_px(vp_l + 1.0f), to_px(vp_t + 1.0f), to_px(vp_r - 1.0f), to_px(vp_b - 1.0f)};

    // Centered NTP search input box
    float cx = (vp_l + vp_r) * 0.5f;
    float cy = (vp_t + vp_b) * 0.46f;
    float sw = std::min(520.0f, (vp_r - vp_l) - 80.0f);
    m.ntp_edit_px = {to_px(cx - sw * 0.5f + 18.0f), to_px(cy - 10.0f),
                     to_px(cx + sw * 0.5f - 82.0f), to_px(cy + 12.0f)};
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

void D2DRenderer::draw_text(const std::string& utf8, const Microsoft::WRL::ComPtr<IDWriteTextFormat>& fmt, const D2D1_RECT_F& rc,
                            const D2D1_COLOR_F& color,
                            DWRITE_TEXT_ALIGNMENT halign, DWRITE_PARAGRAPH_ALIGNMENT valign) {
    if (!fmt || utf8.empty()) return;
    std::wstring w = utf8_to_wide(utf8);
    fmt->SetTextAlignment(halign);
    fmt->SetParagraphAlignment(valign);
    brush_->SetColor(color);
    rt_->DrawTextW(w.c_str(), static_cast<UINT32>(w.size()), fmt.Get(), rc, brush_.Get(),
                   D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void D2DRenderer::render(const RenderModel& model) {
    if (!ensure_render_target()) return;

    hit_targets_.clear();
    D2D1_SIZE_F sz = rt_->GetSize();
    float w = sz.width;
    float h = sz.height;

    const bool dark = model.dark_theme;
    const D2D1_COLOR_F shell_bg = dark ? rgba(16, 17, 22) : rgba(233, 236, 242);
    const D2D1_COLOR_F sidebar_bg = dark ? rgba(20, 22, 29) : rgba(238, 240, 245);
    const D2D1_COLOR_F surface = dark ? rgba(255, 255, 255, 0.055f) : rgba(0, 0, 0, 0.045f);
    const D2D1_COLOR_F surface_hover = dark ? rgba(255, 255, 255, 0.10f) : rgba(0, 0, 0, 0.085f);
    const D2D1_COLOR_F omnibox_bg = dark ? rgba(27, 29, 39) : rgba(255, 255, 255);
    const D2D1_COLOR_F card_bg = dark ? rgba(24, 26, 36) : rgba(255, 255, 255);
    const D2D1_COLOR_F border = dark ? rgba(255, 255, 255, 0.08f) : rgba(0, 0, 0, 0.10f);
    const D2D1_COLOR_F text_pri = dark ? rgba(236, 238, 244) : rgba(24, 26, 32);
    const D2D1_COLOR_F text_sec = dark ? rgba(152, 160, 179) : rgba(86, 93, 109);
    const D2D1_COLOR_F text_muted = dark ? rgba(103, 111, 130) : rgba(135, 144, 162);
    const D2D1_COLOR_F acc = accent_color(model.accent, 1.0f);
    const D2D1_COLOR_F acc_soft = accent_color(model.accent, 0.18f);
    const D2D1_COLOR_F acc_border = accent_color(model.accent, 0.50f);

    rt_->BeginDraw();
    rt_->Clear(shell_bg);

    // === 1. Top Bar ===
    auto draw_icon_btn = [&](float x, HitRegionKind kind, const std::string& glyph,
                             bool enabled = true, bool highlight = false) {
        D2D1_RECT_F rc = D2D1::RectF(x, 8.0f, x + 30.0f, 38.0f);
        hit_targets_.push_back({kind, -1, rc});
        bool hov = enabled && point_in_rect(model.hover_dip, rc);
        if (highlight) fill_round(rc, 8.0f, acc_soft);
        else if (hov) fill_round(rc, 8.0f, surface_hover);
        D2D1_COLOR_F fg = highlight ? acc : (hov ? text_pri : text_sec);
        if (!enabled) fg.a = 0.30f;
        draw_text(glyph, font_bold_, rc, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    };

    draw_icon_btn(10.0f, HitRegionKind::BtnSidebar, "☰", true, model.sidebar_visible);
    draw_icon_btn(46.0f, HitRegionKind::BtnBack, "◀", model.can_back);
    draw_icon_btn(80.0f, HitRegionKind::BtnForward, "▶", model.can_forward);
    draw_icon_btn(114.0f, HitRegionKind::BtnReload, model.is_loading ? "✕" : "⟳", !model.is_ntp);

    // Pill Omnibox
    float omni_l = 158.0f;
    float omni_r = std::max(omni_l + 140.0f, w - 266.0f);
    D2D1_RECT_F omni_rc = D2D1::RectF(omni_l, 7.0f, omni_r, 39.0f);
    fill_round(omni_rc, 16.0f, omnibox_bg);
    stroke_round(omni_rc, 16.0f, border, 1.0f);
    draw_text(model.is_ntp ? "🔍" : "🔒", font_small_,
              D2D1::RectF(omni_l + 6.0f, 8.0f, omni_l + 24.0f, 38.0f),
              model.is_ntp ? text_muted : rgba(52, 211, 153), DWRITE_TEXT_ALIGNMENT_CENTER);

    D2D1_RECT_F star_rc = D2D1::RectF(omni_r - 30.0f, 9.0f, omni_r - 4.0f, 37.0f);
    hit_targets_.push_back({HitRegionKind::BtnBookmark, -1, star_rc});
    if (point_in_rect(model.hover_dip, star_rc)) fill_round(star_rc, 8.0f, surface_hover);
    draw_text(model.bookmarked ? "★" : "☆", font_bold_, star_rc,
              model.bookmarked ? rgba(251, 191, 36) : text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);

    // Right controls: RAM Pill, Shield, Bookmarks/History Menu, Settings
    D2D1_RECT_F ram_rc = D2D1::RectF(w - 256.0f, 8.0f, w - 130.0f, 38.0f);
    hit_targets_.push_back({HitRegionKind::BtnRamPill, -1, ram_rc});
    bool ram_hov = point_in_rect(model.hover_dip, ram_rc);
    fill_round(ram_rc, 15.0f, ram_hov ? acc_soft : surface);
    stroke_round(ram_rc, 15.0f, ram_hov ? acc_border : border, 1.0f);
    std::string ram_lbl = "⚡ " + format_memory_mb_core(model.mem.total_browser_mb);
    draw_text(ram_lbl, font_small_, ram_rc, ram_hov ? acc : text_pri, DWRITE_TEXT_ALIGNMENT_CENTER);

    draw_icon_btn(w - 120.0f, HitRegionKind::BtnShield, "🛡", true, model.adblock_enabled);
    draw_icon_btn(w - 82.0f, HitRegionKind::BtnBookmarksMenu, "★", true, false);
    draw_icon_btn(w - 44.0f, HitRegionKind::BtnSettings, "≡", true, false);

    // Sleek loading progress bar along top edge of viewport when page is loading
    if (model.is_loading) {
        float vp_left = model.sidebar_visible ? (kSidebarDip + 8.0f) : 10.0f;
        float vp_right = std::max(vp_left + 80.0f, w - 10.0f);
        D2D1_RECT_F lrc = D2D1::RectF(vp_left, kTopBarDip - 2.5f, vp_left + (vp_right - vp_left) * 0.65f, kTopBarDip);
        fill_round(lrc, 1.5f, acc);
    }

    // === 2. Left Zen Sidebar ===
    if (model.sidebar_visible) {
        D2D1_RECT_F sb_rc = D2D1::RectF(0.0f, kTopBarDip, kSidebarDip, h);
        brush_->SetColor(sidebar_bg);
        rt_->FillRectangle(sb_rc, brush_.Get());
        brush_->SetColor(border);
        rt_->DrawLine(D2D1::Point2F(kSidebarDip, kTopBarDip), D2D1::Point2F(kSidebarDip, h), brush_.Get(), 1.0f);

        float y = kTopBarDip + 6.0f;

        // Pinned Essentials Grid (3 cols)
        std::vector<const TabRenderItem*> pinned;
        std::vector<const TabRenderItem*> normal;
        for (const auto& t : model.tabs) {
            if (t.pinned) pinned.push_back(&t);
            else normal.push_back(&t);
        }

        if (!pinned.empty()) {
            draw_text("ESSENTIALS", font_small_, D2D1::RectF(14.0f, y, kSidebarDip - 10.0f, y + 18.0f), text_muted);
            y += 20.0f;
            float tile_w = (kSidebarDip - 20.0f - 12.0f) / 3.0f;
            for (size_t i = 0; i < pinned.size(); ++i) {
                int col = static_cast<int>(i % 3);
                int row = static_cast<int>(i / 3);
                float tx = 10.0f + col * (tile_w + 6.0f);
                float ty = y + row * 44.0f;
                D2D1_RECT_F trc = D2D1::RectF(tx, ty, tx + tile_w, ty + 38.0f);
                hit_targets_.push_back({HitRegionKind::EssentialTile, pinned[i]->id, trc});

                bool hov = point_in_rect(model.hover_dip, trc);
                fill_round(trc, 10.0f, pinned[i]->active ? acc_soft : (hov ? surface_hover : surface));
                stroke_round(trc, 10.0f, pinned[i]->active ? acc_border : border, 1.0f);

                std::string glyph = extract_host_monogram(pinned[i]->url, pinned[i]->title);
                if (pinned[i]->state == TabLifecycleState::Frozen) glyph += " ❄";
                else if (pinned[i]->state == TabLifecycleState::Discarded) glyph += " ☾";
                D2D1_COLOR_F fg = (pinned[i]->state == TabLifecycleState::Discarded) ? text_sec : text_pri;
                draw_text(glyph, font_bold_, trc, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            int rows = static_cast<int>((pinned.size() + 2) / 3);
            y += rows * 44.0f + 4.0f;
        }

        draw_text("TABS", font_small_, D2D1::RectF(14.0f, y, kSidebarDip - 10.0f, y + 18.0f), text_muted);
        y += 20.0f;

        // Reserve bottom 172 dip: pinned "+ 新建标签页" (36) + Memory HUD (78) + Workspaces (30) + gaps
        float list_bottom = std::max(y + 40.0f, h - 172.0f);
        float list_view_h = std::max(1.0f, list_bottom - y);
        float content_h = static_cast<float>(normal.size()) * 37.0f;
        max_sidebar_scroll_ = std::max(0.0f, content_h - list_view_h);
        float clamped_scroll = std::clamp(model.sidebar_scroll_y, 0.0f, max_sidebar_scroll_);

        rt_->PushAxisAlignedClip(D2D1::RectF(0.0f, y, kSidebarDip, list_bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        float ty = y - clamped_scroll;
        for (const TabRenderItem* t : normal) {
            D2D1_RECT_F rrc = D2D1::RectF(10.0f, ty, kSidebarDip - 14.0f, ty + 34.0f);
            bool hov = point_in_rect(model.hover_dip, rrc);
            if (rrc.bottom >= y && rrc.top <= list_bottom) {
                hit_targets_.push_back({HitRegionKind::TabItem, t->id, rrc});
                if (t->active) {
                    fill_round(rrc, 9.0f, acc_soft);
                    stroke_round(rrc, 9.0f, acc_border, 1.0f);
                } else if (hov) {
                    fill_round(rrc, 9.0f, surface);
                }

                // State indicator pill
                std::string dot = "●";
                D2D1_COLOR_F dot_c = acc;
                if (t->state == TabLifecycleState::Ntp) { dot = "✦"; dot_c = text_sec; }
                else if (t->state == TabLifecycleState::Frozen) { dot = "❄"; dot_c = rgba(56, 189, 248); }
                else if (t->state == TabLifecycleState::Discarded) { dot = "☾"; dot_c = text_muted; }
                draw_text(dot, font_small_, D2D1::RectF(rrc.left + 6.0f, rrc.top, rrc.left + 24.0f, rrc.bottom),
                          dot_c, DWRITE_TEXT_ALIGNMENT_CENTER);

                // Close button
                D2D1_RECT_F crc = D2D1::RectF(rrc.right - 24.0f, rrc.top + 6.0f, rrc.right - 4.0f, rrc.bottom - 6.0f);
                hit_targets_.push_back({HitRegionKind::TabClose, t->id, crc});
                bool chov = point_in_rect(model.hover_dip, crc);
                if (chov) fill_round(crc, 6.0f, rgba(239, 68, 68, 0.22f));
                draw_text("✕", font_small_, crc, chov ? rgba(248, 113, 113) : text_muted,
                          DWRITE_TEXT_ALIGNMENT_CENTER);

                float right_limit = crc.left - 4.0f;
                if (t->playing_audio) {
                    D2D1_RECT_F mrc = D2D1::RectF(right_limit - 20.0f, rrc.top + 6.0f, right_limit, rrc.bottom - 6.0f);
                    hit_targets_.push_back({HitRegionKind::TabMute, t->id, mrc});
                    draw_text(t->muted ? "🔇" : "🔊", font_small_, mrc, text_pri, DWRITE_TEXT_ALIGNMENT_CENTER);
                    right_limit = mrc.left - 4.0f;
                } else if (t->estimated_mb >= 1.0 && (hov || t->active)) {
                    std::string mb_txt = format_memory_mb_core(t->estimated_mb);
                    D2D1_RECT_F brc = D2D1::RectF(right_limit - 46.0f, rrc.top, right_limit, rrc.bottom);
                    draw_text(mb_txt, font_small_, brc, text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
                    right_limit = brc.left - 4.0f;
                }

                D2D1_COLOR_F tfg = (t->state == TabLifecycleState::Discarded) ? text_sec : text_pri;
                draw_text(t->title.empty() ? "新标签页" : t->title, font_ui_,
                          D2D1::RectF(rrc.left + 26.0f, rrc.top, right_limit, rrc.bottom), tfg);
            }
            ty += 37.0f;
        }

        // Subtle scrollbar thumb when tab list overflows
        if (max_sidebar_scroll_ > 0.5f) {
            float thumb_h = std::max(24.0f, list_view_h * (list_view_h / content_h));
            float scroll_ratio = clamped_scroll / max_sidebar_scroll_;
            float thumb_y = y + scroll_ratio * (list_view_h - thumb_h);
            fill_round(D2D1::RectF(kSidebarDip - 6.0f, thumb_y, kSidebarDip - 2.0f, thumb_y + thumb_h),
                       2.0f, rgba(160, 170, 195, 0.35f));
        }
        rt_->PopAxisAlignedClip();

        // Pinned "+ 新建标签页" button (always visible above Memory HUD!)
        D2D1_RECT_F new_rc = D2D1::RectF(10.0f, h - 166.0f, kSidebarDip - 10.0f, h - 134.0f);
        hit_targets_.push_back({HitRegionKind::BtnNewTab, -1, new_rc});
        bool nhov = point_in_rect(model.hover_dip, new_rc);
        if (nhov) fill_round(new_rc, 9.0f, surface);
        stroke_round(new_rc, 9.0f, nhov ? acc_border : border, 1.0f);
        draw_text("+  新建标签页", font_ui_, new_rc, nhov ? text_pri : text_sec,
                  DWRITE_TEXT_ALIGNMENT_CENTER);

        // Memory HUD Card
        D2D1_RECT_F mem_rc = D2D1::RectF(10.0f, h - 126.0f, kSidebarDip - 10.0f, h - 48.0f);
        fill_round(mem_rc, 11.0f, card_bg);
        stroke_round(mem_rc, 11.0f, border, 1.0f);

        draw_text("⚡ " + format_memory_mb_core(model.mem.total_browser_mb), font_bold_,
                  D2D1::RectF(mem_rc.left + 10.0f, mem_rc.top + 8.0f, mem_rc.right - 74.0f, mem_rc.top + 30.0f),
                  text_pri);

        D2D1_RECT_F purge_rc = D2D1::RectF(mem_rc.right - 70.0f, mem_rc.top + 8.0f, mem_rc.right - 8.0f, mem_rc.top + 30.0f);
        hit_targets_.push_back({HitRegionKind::BtnPurge, -1, purge_rc});
        bool phov = point_in_rect(model.hover_dip, purge_rc);
        fill_round(purge_rc, 7.0f, phov ? acc : acc_soft);
        stroke_round(purge_rc, 7.0f, acc_border, 1.0f);
        draw_text("深度释放", font_small_, purge_rc, phov ? rgba(255, 255, 255) : acc,
                  DWRITE_TEXT_ALIGNMENT_CENTER);

        // Progress bar
        D2D1_RECT_F track = D2D1::RectF(mem_rc.left + 10.0f, mem_rc.top + 38.0f, mem_rc.right - 10.0f, mem_rc.top + 43.0f);
        fill_round(track, 2.5f, surface);
        double frac = std::clamp(model.mem.total_browser_mb / std::max(100.0, model.budget_mb * 1.2), 0.03, 1.0);
        D2D1_RECT_F fill_bar = D2D1::RectF(track.left, track.top,
                                           track.left + static_cast<float>((track.right - track.left) * frac),
                                           track.bottom);
        D2D1_COLOR_F bar_c = rgba(52, 211, 153);
        if (model.mem.sys_used_percent >= 88.0 || model.mem.total_browser_mb > model.budget_mb) {
            bar_c = rgba(248, 113, 113);
        } else if (model.mem.sys_used_percent >= 80.0 || model.mem.total_browser_mb > model.budget_mb * 0.75) {
            bar_c = rgba(251, 191, 36);
        }
        fill_round(fill_bar, 2.5f, bar_c);

        std::ostringstream sub;
        sub << model.active_tabs << "活 " << model.frozen_tabs << "冻 " << model.discarded_tabs << "休 · 系统"
            << static_cast<int>(model.mem.sys_used_percent) << "%";
        draw_text(sub.str(), font_small_,
                  D2D1::RectF(mem_rc.left + 10.0f, mem_rc.top + 49.0f, mem_rc.right - 10.0f, mem_rc.bottom - 6.0f),
                  text_sec);

        // Workspace Switcher Bar
        D2D1_RECT_F ws_bar = D2D1::RectF(10.0f, h - 40.0f, kSidebarDip - 10.0f, h - 10.0f);
        fill_round(ws_bar, 9.0f, surface);
        stroke_round(ws_bar, 9.0f, border, 1.0f);
        if (!model.workspaces.empty()) {
            float bw = (ws_bar.right - ws_bar.left - 8.0f) / static_cast<float>(model.workspaces.size());
            for (size_t i = 0; i < model.workspaces.size(); ++i) {
                const auto& ws = model.workspaces[i];
                D2D1_RECT_F brc = D2D1::RectF(ws_bar.left + 4.0f + i * bw, ws_bar.top + 3.0f,
                                              ws_bar.left + 4.0f + (i + 1) * bw - 2.0f, ws_bar.bottom - 3.0f);
                hit_targets_.push_back({HitRegionKind::WorkspaceBtn, ws.id, brc});
                bool whov = point_in_rect(model.hover_dip, brc);
                if (ws.active) fill_round(brc, 6.0f, acc_soft);
                else if (whov) fill_round(brc, 6.0f, surface_hover);
                draw_text(ws.icon + " " + ws.name, font_small_, brc,
                          ws.active ? acc : (whov ? text_pri : text_sec), DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
    }

    // === 3. Main Viewport Frame ===
    float vp_l = model.sidebar_visible ? (kSidebarDip + 6.0f) : 8.0f;
    float vp_t = kTopBarDip + 2.0f;
    float vp_r = std::max(vp_l + 100.0f, w - 8.0f);
    float vp_b = std::max(vp_t + 100.0f, h - 8.0f);
    D2D1_RECT_F vp_rc = D2D1::RectF(vp_l, vp_t, vp_r, vp_b);
    fill_round(vp_rc, 12.0f, dark ? rgba(14, 16, 23) : rgba(245, 247, 251));
    stroke_round(vp_rc, 12.0f, border, 1.0f);

    // === 4. Native Zero-WebView2 New Tab Page ===
    if (model.is_ntp) {
        float cx = (vp_l + vp_r) * 0.5f;
        float cy = (vp_t + vp_b) * 0.46f;
        float sw = std::min(520.0f, (vp_r - vp_l) - 80.0f);

        draw_text(model.clock_text.empty() ? "--:--" : model.clock_text, font_clock_,
                  D2D1::RectF(cx - 200.0f, cy - 135.0f, cx + 200.0f, cy - 58.0f),
                  text_pri, DWRITE_TEXT_ALIGNMENT_CENTER);
        draw_text("ZenLite-Win · 原生零 WebView2 新标签页 · 四级休眠引擎", font_ui_,
                  D2D1::RectF(cx - 260.0f, cy - 52.0f, cx + 260.0f, cy - 28.0f),
                  text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);

        // Search pill around native EDIT control
        D2D1_RECT_F s_rc = D2D1::RectF(cx - sw * 0.5f, cy - 21.0f, cx + sw * 0.5f, cy + 23.0f);
        fill_round(s_rc, 22.0f, omnibox_bg);
        stroke_round(s_rc, 22.0f, acc_border, 1.2f);

        D2D1_RECT_F go_rc = D2D1::RectF(s_rc.right - 74.0f, s_rc.top + 6.0f, s_rc.right - 6.0f, s_rc.bottom - 6.0f);
        hit_targets_.push_back({HitRegionKind::NtpGoBtn, -1, go_rc});
        fill_round(go_rc, 16.0f, acc);
        draw_text("前往", font_bold_, go_rc, rgba(255, 255, 255), DWRITE_TEXT_ALIGNMENT_CENTER);

        // Quick-access glass tiles
        struct Quick { const char* mono; const char* name; };
        const Quick sites[] = {{"GH", "GitHub"}, {"DD", "DuckDuckGo"}, {"W", "Wikipedia"}, {"Y", "Hacker News"}};
        float tile_w = 112.0f;
        float gap = 12.0f;
        float total_w = 4 * tile_w + 3 * gap;
        float sx = cx - total_w * 0.5f;
        for (int i = 0; i < 4; ++i) {
            D2D1_RECT_F trc = D2D1::RectF(sx + i * (tile_w + gap), cy + 44.0f,
                                          sx + i * (tile_w + gap) + tile_w, cy + 114.0f);
            hit_targets_.push_back({HitRegionKind::NtpTile, i, trc});
            bool hov = point_in_rect(model.hover_dip, trc);
            fill_round(trc, 14.0f, hov ? surface_hover : surface);
            stroke_round(trc, 14.0f, hov ? acc_border : border, 1.0f);

            D2D1_RECT_F ico = D2D1::RectF(trc.left + 36.0f, trc.top + 12.0f, trc.right - 36.0f, trc.top + 40.0f);
            fill_round(ico, 9.0f, acc_soft);
            draw_text(sites[i].mono, font_bold_, ico, acc, DWRITE_TEXT_ALIGNMENT_CENTER);
            draw_text(sites[i].name, font_small_,
                      D2D1::RectF(trc.left + 6.0f, trc.top + 46.0f, trc.right - 6.0f, trc.bottom - 6.0f),
                      text_sec, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        // Engine & Memory status hint pill
        std::ostringstream hint;
        hint << "⚡ " << (model.engine_running ? "WebView2 按需运行中" : "0 WebView2 进程待机中")
             << " · 当前 " << format_memory_mb_core(model.mem.total_browser_mb)
             << " · 系统内存 " << static_cast<int>(model.mem.sys_used_percent)
             << "% · Ctrl+Shift+S 一键释放";
        D2D1_RECT_F hrc = D2D1::RectF(cx - 270.0f, cy + 136.0f, cx + 270.0f, cy + 164.0f);
        fill_round(hrc, 14.0f, surface);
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
    // Reverse order so child buttons (e.g. TabClose inside TabItem) match first
    for (auto it = hit_targets_.rbegin(); it != hit_targets_.rend(); ++it) {
        if (point_in_rect(pt, it->rect)) return *it;
    }
    return {};
}

} // namespace zenlite::win
