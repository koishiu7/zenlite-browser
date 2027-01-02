#pragma once

#include <string>

namespace zenlite {

inline std::string build_theme_css(bool dark, const std::string& accent_name) {
    // Accent palette inspired by Zen Browser & Chrome Material You
    std::string accent = "#7c7ff5";
    std::string accent_soft = "rgba(124, 127, 245, 0.18)";
    std::string accent_border = "rgba(124, 127, 245, 0.48)";
    std::string accent_glow = "rgba(124, 127, 245, 0.10)";

    if (accent_name == "coral") {
        accent = "#f2726c";
        accent_soft = "rgba(242, 114, 108, 0.18)";
        accent_border = "rgba(242, 114, 108, 0.50)";
        accent_glow = "rgba(242, 114, 108, 0.10)";
    } else if (accent_name == "emerald") {
        accent = "#34d399";
        accent_soft = "rgba(52, 211, 153, 0.16)";
        accent_border = "rgba(52, 211, 153, 0.45)";
        accent_glow = "rgba(52, 211, 153, 0.09)";
    } else if (accent_name == "sky") {
        accent = "#38bdf8";
        accent_soft = "rgba(56, 189, 248, 0.16)";
        accent_border = "rgba(56, 189, 248, 0.45)";
        accent_glow = "rgba(56, 189, 248, 0.09)";
    }

    const std::string shell_bg = dark ? "#101116" : "#e9ecf2";
    const std::string sidebar_bg = dark ? "#14161d" : "#eef0f5";
    const std::string surface = dark ? "rgba(255, 255, 255, 0.05)" : "rgba(0, 0, 0, 0.04)";
    const std::string surface_hover = dark ? "rgba(255, 255, 255, 0.09)" : "rgba(0, 0, 0, 0.075)";
    const std::string omnibox_bg = dark ? "#1b1d27" : "#ffffff";
    const std::string text_primary = dark ? "#eceef4" : "#181a20";
    const std::string text_secondary = dark ? "#98a0b3" : "#565d6d";
    const std::string text_muted = dark ? "#676f82" : "#8790a2";
    const std::string border_subtle = dark ? "rgba(255, 255, 255, 0.075)" : "rgba(0, 0, 0, 0.09)";
    const std::string card_bg = dark ? "#181a24" : "#ffffff";
    const std::string popover_bg = dark ? "#191c26" : "#ffffff";

    std::string css = R"CSS(
window.zen-window {
    background-color: )CSS" + shell_bg + R"CSS(;
    color: )CSS" + text_primary + R"CSS(;
}

headerbar.zen-header {
    background-color: )CSS" + shell_bg + R"CSS(;
    background-image: none;
    box-shadow: none;
    border: none;
    min-height: 44px;
    padding: 4px 10px 4px 10px;
}

.zen-topbar {
    background-color: )CSS" + shell_bg + R"CSS(;
    padding: 6px 10px 6px 10px;
}

.zen-sidebar {
    background-color: )CSS" + sidebar_bg + R"CSS(;
    background-image: linear-gradient(180deg, )CSS" + accent_glow + R"CSS( 0%, transparent 32%);
    padding: 8px 8px 8px 10px;
    border-right: 1px solid )CSS" + border_subtle + R"CSS(;
}

/* Zen signature framed rounded viewport */
.zen-viewport-frame {
    background-color: )CSS" + (dark ? "#0b0c10" : "#ffffff") + R"CSS(;
    border-radius: 12px;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    margin: 2px 8px 8px 6px;
    box-shadow: 0 4px 20px rgba(0, 0, 0, )CSS" + (dark ? "0.35" : "0.08") + R"CSS();
}

/* Chrome-inspired pill omnibox */
.zen-omnibox-wrap {
    background-color: )CSS" + omnibox_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 999px;
    padding: 0 8px 0 10px;
    min-height: 34px;
    transition: border-color 140ms ease, background-color 140ms ease;
}

.zen-omnibox-wrap:focus-within {
    border-color: )CSS" + accent_border + R"CSS(;
    box-shadow: 0 0 0 2px )CSS" + accent_soft + R"CSS(;
}

.zen-omnibox-entry {
    background: transparent;
    border: none;
    box-shadow: none;
    color: )CSS" + text_primary + R"CSS(;
    font-size: 13px;
    padding: 4px 4px;
    min-height: 26px;
}

.zen-omnibox-entry:focus {
    outline: none;
    box-shadow: none;
}

.zen-omnibox-compact {
    border-radius: 10px;
    min-height: 32px;
    padding: 0 6px 0 8px;
}

.zen-security-icon {
    color: )CSS" + text_secondary + R"CSS(;
    font-size: 12px;
    padding-right: 4px;
}

.zen-security-secure {
    color: #34d399;
}

/* Slim loading progress line */
progressbar.zen-progress trough {
    min-height: 2px;
    background-color: transparent;
    border-radius: 2px;
}

progressbar.zen-progress progress {
    min-height: 2px;
    background-color: )CSS" + accent + R"CSS(;
    border-radius: 2px;
}

/* Toolbar icon buttons */
button.zen-icon-btn {
    background: transparent;
    border: none;
    box-shadow: none;
    border-radius: 8px;
    min-width: 30px;
    min-height: 30px;
    padding: 4px;
    color: )CSS" + text_secondary + R"CSS(;
    transition: background-color 120ms ease, color 120ms ease;
}

button.zen-icon-btn:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
    color: )CSS" + text_primary + R"CSS(;
}

button.zen-icon-btn:disabled {
    opacity: 0.32;
}

button.zen-icon-btn.active-toggle {
    background-color: )CSS" + accent_soft + R"CSS(;
    color: )CSS" + accent + R"CSS(;
}

button.zen-icon-btn.shield-on {
    color: #34d399;
}

button.zen-icon-btn.eco-on {
    background-color: rgba(52, 211, 153, 0.16);
    color: #34d399;
}

/* Section labels */
.zen-section-label {
    color: )CSS" + text_muted + R"CSS(;
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 0.8px;
    padding: 6px 6px 4px 6px;
}

/* Zen Essentials (pinned quick grid) */
button.zen-essential-tile {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 10px;
    min-height: 40px;
    padding: 6px;
    color: )CSS" + text_primary + R"CSS(;
    font-size: 12px;
    font-weight: 600;
    transition: background-color 120ms ease, border-color 120ms ease;
}

button.zen-essential-tile:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
}

button.zen-essential-tile.active-tab {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

button.zen-essential-tile.sleeping-tab {
    opacity: 0.58;
}

/* Zen Vertical Tab Pills */
.zen-tab-item {
    background-color: transparent;
    border: 1px solid transparent;
    border-radius: 9px;
    padding: 5px 6px 5px 8px;
    margin: 1px 0;
    min-height: 34px;
    transition: background-color 110ms ease, border-color 110ms ease;
}

.zen-tab-item:hover {
    background-color: )CSS" + surface + R"CSS(;
}

.zen-tab-item.active-tab {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

.zen-tab-item.sleeping-tab {
    opacity: 0.62;
}

.zen-tab-item.sleeping-tab:hover {
    opacity: 0.90;
}

.zen-tab-title {
    color: )CSS" + text_primary + R"CSS(;
    font-size: 12.5px;
    font-weight: 500;
}

.zen-tab-item.sleeping-tab .zen-tab-title {
    color: )CSS" + text_secondary + R"CSS(;
    font-style: italic;
}

.zen-tab-badge {
    font-size: 10px;
    color: )CSS" + accent + R"CSS(;
    padding: 1px 5px;
    border-radius: 999px;
    background-color: )CSS" + accent_soft + R"CSS(;
}

.zen-tab-sleep-badge {
    font-size: 10px;
    color: )CSS" + text_muted + R"CSS(;
    padding: 0 3px;
}

button.zen-tab-close {
    background: transparent;
    border: none;
    box-shadow: none;
    border-radius: 6px;
    min-width: 20px;
    min-height: 20px;
    padding: 0;
    color: )CSS" + text_muted + R"CSS(;
    font-size: 11px;
}

button.zen-tab-close:hover {
    background-color: rgba(239, 68, 68, 0.20);
    color: #f87171;
}

button.zen-newtab-btn {
    background-color: transparent;
    border: 1px dashed )CSS" + border_subtle + R"CSS(;
    border-radius: 9px;
    min-height: 33px;
    padding: 4px 10px;
    margin-top: 4px;
    color: )CSS" + text_secondary + R"CSS(;
    font-size: 12.5px;
    font-weight: 500;
}

button.zen-newtab-btn:hover {
    background-color: )CSS" + surface + R"CSS(;
    color: )CSS" + text_primary + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

/* Memory HUD Card (Bottom of Sidebar) */
.zen-mem-card {
    background-color: )CSS" + card_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 11px;
    padding: 8px 10px;
    margin-top: 6px;
}

.zen-mem-value {
    font-size: 13px;
    font-weight: 700;
    color: )CSS" + text_primary + R"CSS(;
}

.zen-mem-sub {
    font-size: 10.5px;
    color: )CSS" + text_secondary + R"CSS(;
}

progressbar.zen-mem-bar trough {
    min-height: 4px;
    border-radius: 999px;
    background-color: )CSS" + surface + R"CSS(;
}

progressbar.zen-mem-bar progress {
    min-height: 4px;
    border-radius: 999px;
    background-color: #34d399;
}

progressbar.zen-mem-bar.mem-warn progress {
    background-color: #fbbf24;
}

progressbar.zen-mem-bar.mem-high progress {
    background-color: #f87171;
}

button.zen-purge-btn {
    background-color: )CSS" + accent_soft + R"CSS(;
    border: 1px solid )CSS" + accent_border + R"CSS(;
    border-radius: 8px;
    color: )CSS" + accent + R"CSS(;
    font-size: 11px;
    font-weight: 600;
    padding: 3px 8px;
    min-height: 24px;
}

button.zen-purge-btn:hover {
    background-color: )CSS" + accent + R"CSS(;
    color: #ffffff;
}

/* Zen Workspace Switcher */
.zen-workspaces {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 10px;
    padding: 3px;
    margin-top: 6px;
}

button.zen-ws-btn {
    background: transparent;
    border: none;
    box-shadow: none;
    border-radius: 7px;
    padding: 4px 6px;
    min-height: 26px;
    font-size: 11.5px;
    font-weight: 600;
    color: )CSS" + text_secondary + R"CSS(;
}

button.zen-ws-btn:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
    color: )CSS" + text_primary + R"CSS(;
}

button.zen-ws-btn.active-ws {
    background-color: )CSS" + accent_soft + R"CSS(;
    color: )CSS" + accent + R"CSS(;
}

/* Floating Find Bar & Toast */
.zen-findbar {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 12px;
    padding: 6px 10px;
    margin: 12px;
    box-shadow: 0 8px 24px rgba(0, 0, 0, 0.35);
}

.zen-toast {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + accent_border + R"CSS(;
    border-radius: 999px;
    padding: 6px 14px;
    margin: 14px;
    color: )CSS" + text_primary + R"CSS(;
    font-size: 12px;
    font-weight: 500;
    box-shadow: 0 6px 20px rgba(0, 0, 0, 0.35);
}

/* Popover menus */
popover.zen-popover > contents {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 14px;
    padding: 10px;
    color: )CSS" + text_primary + R"CSS(;
}

.zen-pop-title {
    font-size: 13px;
    font-weight: 700;
    color: )CSS" + text_primary + R"CSS(;
    margin-bottom: 4px;
}

.zen-pop-desc {
    font-size: 11px;
    color: )CSS" + text_secondary + R"CSS(;
}

button.zen-chip {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 8px;
    padding: 4px 9px;
    font-size: 11.5px;
    color: )CSS" + text_secondary + R"CSS(;
}

button.zen-chip:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
    color: )CSS" + text_primary + R"CSS(;
}

button.zen-chip.selected {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
    color: )CSS" + accent + R"CSS(;
    font-weight: 600;
}

/* Autocomplete Suggestions */
.zen-suggest-row {
    background: transparent;
    border: none;
    border-radius: 8px;
    padding: 6px 10px;
}

.zen-suggest-row:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
}

/* Status pill in top bar */
.zen-ram-pill {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 999px;
    padding: 3px 10px;
    font-size: 11.5px;
    font-weight: 600;
    color: )CSS" + text_secondary + R"CSS(;
}

.zen-ram-pill:hover {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
    color: )CSS" + accent + R"CSS(;
}

/* Native GTK4 Zero-WebKit New Tab Page (0 MB WebProcess!) */
.zen-ntp-bg {
    background-color: )CSS" + (dark ? "#0e1017" : "#f5f7fb") + R"CSS(;
    background-image: linear-gradient(180deg, )CSS" + accent_glow + R"CSS( 0%, transparent 48%);
    padding: 32px;
}

.zen-ntp-clock {
    font-size: 62px;
    font-weight: 300;
    color: )CSS" + text_primary + R"CSS(;
    letter-spacing: -1px;
}

.zen-ntp-sub {
    font-size: 13px;
    color: )CSS" + text_secondary + R"CSS(;
    margin-bottom: 14px;
}

.zen-ntp-search-wrap {
    background-color: )CSS" + omnibox_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 999px;
    padding: 6px 8px 6px 18px;
    min-height: 44px;
    box-shadow: 0 10px 28px rgba(0, 0, 0, )CSS" + (dark ? "0.30" : "0.08") + R"CSS();
}

.zen-ntp-search-wrap:focus-within {
    border-color: )CSS" + accent_border + R"CSS(;
    box-shadow: 0 0 0 3px )CSS" + accent_soft + R"CSS(;
}

.zen-ntp-go-btn {
    background-color: )CSS" + accent + R"CSS(;
    color: #ffffff;
    border: none;
    border-radius: 999px;
    padding: 6px 18px;
    font-size: 13px;
    font-weight: 600;
}

.zen-ntp-go-btn:hover {
    opacity: 0.90;
}

button.zen-ntp-tile {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 14px;
    padding: 14px 12px;
    min-width: 112px;
    color: )CSS" + text_primary + R"CSS(;
    transition: background-color 140ms ease, border-color 140ms ease;
}

button.zen-ntp-tile:hover {
    background-color: )CSS" + surface_hover + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

.zen-ntp-tile-ico {
    background-color: )CSS" + accent_soft + R"CSS(;
    color: )CSS" + accent + R"CSS(;
    border-radius: 10px;
    padding: 6px 10px;
    font-weight: 700;
    font-size: 14px;
}

.zen-ntp-tile-name {
    font-size: 12px;
    color: )CSS" + text_secondary + R"CSS(;
    margin-top: 4px;
}

.zen-ntp-hint {
    font-size: 11.5px;
    color: )CSS" + text_muted + R"CSS(;
    padding: 4px 10px;
    border-radius: 999px;
    background-color: )CSS" + surface + R"CSS(;
}

/* Chrome-style Floating Password Save/Update Card */
.zen-pwd-card {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + accent_border + R"CSS(;
    border-radius: 14px;
    padding: 14px 16px;
    margin: 14px;
    box-shadow: 0 12px 32px rgba(0, 0, 0, 0.42);
}

button.zen-btn-primary {
    background-color: )CSS" + accent + R"CSS(;
    color: #ffffff;
    border: none;
    border-radius: 8px;
    padding: 6px 14px;
    font-size: 12px;
    font-weight: 600;
}

button.zen-btn-primary:hover {
    opacity: 0.90;
}

.zen-pwd-row {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 10px;
    padding: 8px 10px;
}

.zen-pwd-origin {
    font-size: 12px;
    font-weight: 700;
    color: )CSS" + text_primary + R"CSS(;
}

.zen-pwd-user {
    font-size: 11px;
    color: )CSS" + text_secondary + R"CSS(;
}

button.zen-icon-btn.pwd-has-creds {
    color: )CSS" + accent + R"CSS(;
    background-color: )CSS" + accent_soft + R"CSS(;
}

/* Split View & Quick Switcher (v0.4.x Zen parity) */
.zen-tab-item.split-tab {
    background-color: )CSS" + accent_glow + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

paned.zen-split-paned > separator {
    min-width: 5px;
    background-color: )CSS" + shell_bg + R"CSS(;
    border-left: 1px solid )CSS" + border_subtle + R"CSS(;
    border-right: 1px solid )CSS" + border_subtle + R"CSS(;
}

paned.zen-split-paned > separator:hover {
    background-color: )CSS" + accent_soft + R"CSS(;
}

button.zen-quick-pill {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 8px;
    min-height: 33px;
    padding: 4px 8px;
    margin-top: 4px;
    color: )CSS" + text_muted + R"CSS(;
    font-size: 11px;
    font-weight: 600;
}

button.zen-quick-pill:hover {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
    color: )CSS" + accent + R"CSS(;
}

.zen-quick-card {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + accent_border + R"CSS(;
    border-radius: 16px;
    padding: 12px 14px;
    margin-top: 42px;
    box-shadow: 0 16px 42px rgba(0, 0, 0, 0.48);
}

.zen-quick-entry {
    background-color: )CSS" + omnibox_bg + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 10px;
    color: )CSS" + text_primary + R"CSS(;
    font-size: 14px;
    padding: 6px 10px;
    min-height: 34px;
}

.zen-quick-entry:focus {
    border-color: )CSS" + accent_border + R"CSS(;
    box-shadow: 0 0 0 2px )CSS" + accent_soft + R"CSS(;
}

button.zen-quick-row {
    background: transparent;
    border: 1px solid transparent;
    border-radius: 9px;
    padding: 6px 10px;
}

button.zen-quick-row:hover {
    background-color: )CSS" + surface + R"CSS(;
}

button.zen-quick-row.selected {
    background-color: )CSS" + accent_soft + R"CSS(;
    border-color: )CSS" + accent_border + R"CSS(;
}

.zen-quick-title {
    font-size: 13px;
    font-weight: 600;
    color: )CSS" + text_primary + R"CSS(;
}

.zen-quick-sub {
    font-size: 11px;
    color: )CSS" + text_muted + R"CSS(;
}

.zen-quick-badge {
    font-size: 10.5px;
    font-weight: 600;
    color: )CSS" + accent + R"CSS(;
    background-color: )CSS" + accent_soft + R"CSS(;
    border-radius: 999px;
    padding: 2px 8px;
}

/* Incognito badge, Permission Prompt & Downloads Popover (v0.6) */
.zen-incognito-badge {
    background-color: rgba(168, 85, 247, 0.22);
    border: 1px solid rgba(168, 85, 247, 0.55);
    color: #c084fc;
    border-radius: 999px;
    padding: 2px 10px;
    font-size: 11px;
    font-weight: 700;
}

.zen-perm-card {
    background-color: )CSS" + popover_bg + R"CSS(;
    border: 1px solid )CSS" + accent_border + R"CSS(;
    border-radius: 14px;
    padding: 12px 14px;
    margin: 14px;
    box-shadow: 0 12px 32px rgba(0, 0, 0, 0.44);
}

.zen-dl-row {
    background-color: )CSS" + surface + R"CSS(;
    border: 1px solid )CSS" + border_subtle + R"CSS(;
    border-radius: 10px;
    padding: 7px 9px;
}

.zen-dl-status {
    font-size: 10.5px;
    color: )CSS" + text_secondary + R"CSS(;
}
)CSS";

    return css;
}

} // namespace zenlite
