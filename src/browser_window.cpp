#include "browser_window.hpp"
#include "adblock_rules.hpp"
#include "import_export.hpp"
#include "password_script.hpp"
#include "theme_css.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <openssl/crypto.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace zenlite {

namespace {

constexpr const char* kPwdWorld = "zenlite_pwd_world";
constexpr const char* kEcoWorld = "zenlite_eco_world";

struct AsyncCallbackGuard {
    std::shared_ptr<bool> alive;
    BrowserWindow* self;
};

} // namespace

BrowserWindow::BrowserWindow(GtkApplication* app, const std::string& initial_url, bool incognito)
    : cancellable_(g_cancellable_new()),
      app_(app),
      incognito_(incognito),
      vault_(storage_.data_dir()) {
    config_ = storage_.load_config();
    bookmarks_ = storage_.load_bookmarks();
    if (!incognito_) {
        history_ = storage_.load_history();
    }
    userscripts_ = load_userscripts_from_dir(storage_.config_dir() + "/userscripts");

    workspaces_ = {
        {0, "工作", "◈"},
        {1, "开发", "⌘"},
        {2, "专注", "◐"}
    };

    // NOTE: WebKit is NOT initialized here! It initializes lazily on first real web URL,
    // keeping startup RAM ultra-low (~40-60 MB PSS instead of ~200 MB!).
    build_ui();
    apply_theme_css();
    apply_layout_mode();
    setup_shortcuts();

    restore_or_seed_tabs(initial_url);

    rebuild_workspace_bar();
    rebuild_sidebar_tabs();
    sync_toolbar_to_active_tab();
    update_ntp_clock();
    update_memory_hud();

    mem_timer_id_ = g_timeout_add(2500, &BrowserWindow::on_mem_timer, this);
    idle_sleep_timer_id_ = g_timeout_add_seconds(20, &BrowserWindow::on_idle_sleep_timer, this);
    clock_timer_id_ = g_timeout_add_seconds(15, &BrowserWindow::on_clock_timer, this);
}

BrowserWindow::~BrowserWindow() {
    *alive_ = false;
    if (cancellable_) {
        g_cancellable_cancel(cancellable_);
        g_object_unref(cancellable_);
        cancellable_ = nullptr;
    }

    save_session_now();

    if (mem_timer_id_) g_source_remove(mem_timer_id_);
    if (idle_sleep_timer_id_) g_source_remove(idle_sleep_timer_id_);
    if (clock_timer_id_) g_source_remove(clock_timer_id_);
    if (toast_timer_id_) g_source_remove(toast_timer_id_);
    if (purge_refresh_timer_id_) g_source_remove(purge_refresh_timer_id_);
    if (clipboard_clear_timer_id_) g_source_remove(clipboard_clear_timer_id_);
    if (sidebar_rebuild_idle_id_) g_source_remove(sidebar_rebuild_idle_id_);

    if (!pending_pwd_.password.empty()) {
        OPENSSL_cleanse(pending_pwd_.password.data(), pending_pwd_.password.size());
        pending_pwd_.password.clear();
    }
    resolve_pending_permission(false);

    for (auto& t : tabs_) {
        if (t->favicon) g_object_unref(t->favicon);
        if (t->session_state) g_bytes_unref(t->session_state);
    }
    if (adblock_filter_) webkit_user_content_filter_unref(adblock_filter_);
    if (custom_adblock_filter_) webkit_user_content_filter_unref(custom_adblock_filter_);
    if (eco_filter_) webkit_user_content_filter_unref(eco_filter_);
    if (filter_store_) g_object_unref(filter_store_);
    if (content_manager_) g_object_unref(content_manager_);
    if (settings_) g_object_unref(settings_);
    if (network_session_) g_object_unref(network_session_);
    if (web_context_) g_object_unref(web_context_);
    if (css_provider_) g_object_unref(css_provider_);
}

void BrowserWindow::present() {
    gtk_window_present(GTK_WINDOW(window_));
}

void BrowserWindow::open_url_in_new_tab(const std::string& url, bool switch_to) {
    create_tab(zenlite::resolve_input_to_url(url, config_.search_engine), switch_to, false, active_workspace_id_);
}

void BrowserWindow::ensure_webkit_initialized() {
    if (webkit_initialized_) return;
    webkit_initialized_ = true;

    // 1. Tight memory pressure settings for NetworkProcess (48 MB ceiling!)
    WebKitMemoryPressureSettings* net_mps = webkit_memory_pressure_settings_new();
    webkit_memory_pressure_settings_set_memory_limit(net_mps, 48);
    webkit_memory_pressure_settings_set_conservative_threshold(net_mps, 0.38);
    webkit_memory_pressure_settings_set_strict_threshold(net_mps, 0.65);
    webkit_memory_pressure_settings_set_poll_interval(net_mps, 8.0);
    webkit_network_session_set_memory_pressure_settings(net_mps);
    webkit_memory_pressure_settings_free(net_mps);

    // 2. Tight memory pressure settings for WebProcess
    WebKitMemoryPressureSettings* web_mps = webkit_memory_pressure_settings_new();
    guint mem_limit_mb = 128;
    double poll_sec = 5.0;
    if (config_.memory_profile == MemoryProfile::Balanced) {
        mem_limit_mb = 280;
        poll_sec = 10.0;
    } else if (config_.memory_profile == MemoryProfile::Relaxed) {
        mem_limit_mb = 560;
        poll_sec = 20.0;
    }
    webkit_memory_pressure_settings_set_memory_limit(web_mps, mem_limit_mb);
    webkit_memory_pressure_settings_set_conservative_threshold(web_mps, 0.35);
    webkit_memory_pressure_settings_set_strict_threshold(web_mps, 0.60);
    webkit_memory_pressure_settings_set_poll_interval(web_mps, poll_sec);

    web_context_ = WEBKIT_WEB_CONTEXT(g_object_new(
        WEBKIT_TYPE_WEB_CONTEXT,
        "memory-pressure-settings", web_mps,
        nullptr));
    webkit_memory_pressure_settings_free(web_mps);

    webkit_web_context_set_cache_model(web_context_, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

    // 3. Persistent NetworkSession (or Ephemeral zero-disk session in Incognito!)
    if (incognito_) {
        network_session_ = webkit_network_session_new_ephemeral();
        webkit_network_session_set_itp_enabled(network_session_, TRUE);
    } else {
        std::string web_data = storage_.data_dir() + "/webdata";
        std::string web_cache = storage_.cache_dir() + "/webcache";
        std::error_code ec;
        fs::create_directories(web_data, ec);
        fs::create_directories(web_cache, ec);

        network_session_ = webkit_network_session_new(web_data.c_str(), web_cache.c_str());
        webkit_network_session_set_itp_enabled(network_session_, TRUE);
        webkit_network_session_set_persistent_credential_storage_enabled(network_session_, TRUE);

        WebKitCookieManager* cm = webkit_network_session_get_cookie_manager(network_session_);
        std::string cookie_path = storage_.data_dir() + "/cookies.sqlite";
        webkit_cookie_manager_set_persistent_storage(cm, cookie_path.c_str(),
                                                     WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    }

    g_signal_connect(network_session_, "download-started",
                     G_CALLBACK(&BrowserWindow::on_download_started), this);

    // 4. Shared memory-optimized WebKitSettings
    settings_ = webkit_settings_new();
    apply_webkit_settings();

    // 5. Shared UserContentManager + Isolated Password Bridge + Eco Script + UserScripts + AdBlock
    content_manager_ = webkit_user_content_manager_new();

    if (!incognito_) {
        g_signal_connect(content_manager_, "script-message-received::zenlitePwd",
                         G_CALLBACK(&BrowserWindow::on_pwd_script_message), this);
        webkit_user_content_manager_register_script_message_handler(content_manager_, "zenlitePwd", kPwdWorld);
    }

    install_all_user_scripts();
    init_content_filters();
}

void BrowserWindow::install_all_user_scripts() {
    if (!content_manager_) return;
    webkit_user_content_manager_remove_all_scripts(content_manager_);

    if (!incognito_) {
        WebKitUserScript* pwd_script = webkit_user_script_new_for_world(
            kPasswordManagerScript,
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            kPwdWorld,
            nullptr,
            nullptr);
        webkit_user_content_manager_add_script(content_manager_, pwd_script);
        webkit_user_script_unref(pwd_script);
    }

    WebKitUserScript* eco_script = webkit_user_script_new_for_world(
        kMemorySaverScript,
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        kEcoWorld,
        nullptr,
        nullptr);
    webkit_user_content_manager_add_script(content_manager_, eco_script);
    webkit_user_script_unref(eco_script);

    // Lightweight UserScripts from ~/.config/zenlite/userscripts/*.js
    for (const auto& us : userscripts_) {
        std::string wrapped = wrap_userscript_for_webview(us, /*emit_ready_guard=*/false);
        WebKitUserScript* script = webkit_user_script_new(
            wrapped.c_str(),
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            us.run_at_start ? WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START
                            : WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            nullptr,
            nullptr);
        webkit_user_content_manager_add_script(content_manager_, script);
        webkit_user_script_unref(script);
    }
}

int BrowserWindow::reload_userscripts(bool notify) {
    std::string dir = storage_.config_dir() + "/userscripts";
    std::error_code ec;
    fs::create_directories(dir, ec);
    userscripts_ = load_userscripts_from_dir(dir);
    if (content_manager_) {
        install_all_user_scripts();
    }
    int n = static_cast<int>(userscripts_.size());
    if (notify) {
        show_toast(n > 0 ? ("🧩 已重载 " + std::to_string(n) + " 个 UserScript（刷新页面生效）")
                         : "🧩 userscripts 目录为空（将 *.js 放入 ~/.config/zenlite/userscripts）");
    }
    return n;
}

void BrowserWindow::open_userscripts_folder() {
    std::string dir = storage_.config_dir() + "/userscripts";
    std::error_code ec;
    fs::create_directories(dir, ec);
    char* argv[] = {const_cast<char*>("xdg-open"), const_cast<char*>(dir.c_str()), nullptr};
    g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr);
    show_toast("📂 已打开 UserScripts 目录: " + dir);
}

void BrowserWindow::open_downloads_folder() {
    const char* home = std::getenv("HOME");
    fs::path dl_dir = (home ? fs::path(home) : fs::path("/tmp")) / "Downloads";
    std::error_code ec;
    fs::create_directories(dl_dir, ec);
    std::string s = dl_dir.string();
    char* argv[] = {const_cast<char*>("xdg-open"), const_cast<char*>(s.c_str()), nullptr};
    g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr);
}

void BrowserWindow::init_content_filters() {
    std::string filter_dir = storage_.cache_dir() + "/filters";
    std::error_code ec;
    fs::create_directories(filter_dir, ec);
    filter_store_ = webkit_user_content_filter_store_new(filter_dir.c_str());

    GBytes* ad_bytes = g_bytes_new_static(kAdblockRulesJson, std::strlen(kAdblockRulesJson));
    webkit_user_content_filter_store_save(
        filter_store_, "zenlite-adblock-v3", ad_bytes, cancellable_,
        &BrowserWindow::on_adblock_filter_saved, new AsyncCallbackGuard{alive_, this});
    g_bytes_unref(ad_bytes);

    GBytes* eco_bytes = g_bytes_new_static(kEcoRulesJson, std::strlen(kEcoRulesJson));
    webkit_user_content_filter_store_save(
        filter_store_, "zenlite-eco-v2", eco_bytes, cancellable_,
        &BrowserWindow::on_eco_filter_saved, new AsyncCallbackGuard{alive_, this});
    g_bytes_unref(eco_bytes);

    // Optional user-supplied WebKit Content Blocker JSON rules at ~/.config/zenlite/adblock_custom.json
    std::string custom_path = storage_.config_dir() + "/adblock_custom.json";
    std::ifstream cf(custom_path);
    if (cf.is_open()) {
        std::string json((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
        if (!json.empty()) {
            GBytes* custom_bytes = g_bytes_new(json.data(), json.size());
            webkit_user_content_filter_store_save(
                filter_store_, "zenlite-custom-v1", custom_bytes, cancellable_,
                &BrowserWindow::on_custom_adblock_filter_saved, new AsyncCallbackGuard{alive_, this});
            g_bytes_unref(custom_bytes);
        }
    }
}

void BrowserWindow::on_adblock_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data) {
    std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(user_data));
    GError* err = nullptr;
    WebKitUserContentFilter* filter =
        webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(source), res, &err);
    if (err) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_warning("ZenLite adblock filter compile failed: %s", err->message);
        }
        g_error_free(err);
        return;
    }
    if (!*guard->alive) {
        webkit_user_content_filter_unref(filter);
        return;
    }
    auto* self = guard->self;
    self->adblock_filter_ = filter;
    if (self->config_.adblock_enabled && self->content_manager_) {
        webkit_user_content_manager_add_filter(self->content_manager_, filter);
    }
}

void BrowserWindow::on_custom_adblock_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data) {
    std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(user_data));
    GError* err = nullptr;
    WebKitUserContentFilter* filter =
        webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(source), res, &err);
    if (err) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_warning("ZenLite custom adblock filter compile failed: %s", err->message);
        }
        g_error_free(err);
        return;
    }
    if (!*guard->alive) {
        webkit_user_content_filter_unref(filter);
        return;
    }
    auto* self = guard->self;
    self->custom_adblock_filter_ = filter;
    if (self->config_.adblock_enabled && self->content_manager_) {
        webkit_user_content_manager_add_filter(self->content_manager_, filter);
    }
}

void BrowserWindow::on_eco_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data) {
    std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(user_data));
    GError* err = nullptr;
    WebKitUserContentFilter* filter =
        webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(source), res, &err);
    if (err) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_warning("ZenLite eco filter compile failed: %s", err->message);
        }
        g_error_free(err);
        return;
    }
    if (!*guard->alive) {
        webkit_user_content_filter_unref(filter);
        return;
    }
    auto* self = guard->self;
    self->eco_filter_ = filter;
    if (self->config_.eco_mode && self->content_manager_) {
        webkit_user_content_manager_add_filter(self->content_manager_, filter);
    }
}

void BrowserWindow::apply_memory_profile() {
    if (config_.memory_profile == MemoryProfile::Extreme) {
        config_.max_awake_tabs = 3;
        config_.idle_sleep_seconds = 120;
        config_.pss_limit_mb = 280;
    } else if (config_.memory_profile == MemoryProfile::Balanced) {
        config_.max_awake_tabs = 5;
        config_.idle_sleep_seconds = 300;
        config_.pss_limit_mb = 520;
    } else {
        config_.max_awake_tabs = 0;
        config_.idle_sleep_seconds = 600;
        config_.pss_limit_mb = 900;
    }
    storage_.save_config(config_);
    enforce_awake_tab_budget();
    update_memory_hud();
}

void BrowserWindow::apply_webkit_settings() {
    if (!settings_) return;
    webkit_settings_set_enable_page_cache(settings_, FALSE);
    webkit_settings_set_media_playback_requires_user_gesture(settings_, TRUE);
    webkit_settings_set_hardware_acceleration_policy(
        settings_,
        config_.eco_mode ? WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER
                         : WEBKIT_HARDWARE_ACCELERATION_POLICY_ALWAYS);
    webkit_settings_set_enable_developer_extras(settings_, TRUE);
    webkit_settings_set_enable_back_forward_navigation_gestures(settings_, TRUE);

    webkit_settings_set_enable_webgl(settings_, !config_.eco_mode);
    webkit_settings_set_enable_smooth_scrolling(settings_, !config_.eco_mode);
    webkit_settings_set_auto_load_images(settings_, !config_.block_images);

    if (content_manager_ && eco_filter_) {
        if (config_.eco_mode) {
            webkit_user_content_manager_add_filter(content_manager_, eco_filter_);
        } else {
            webkit_user_content_manager_remove_filter(content_manager_, eco_filter_);
        }
    }
    if (content_manager_ && adblock_filter_) {
        if (config_.adblock_enabled) {
            webkit_user_content_manager_add_filter(content_manager_, adblock_filter_);
        } else {
            webkit_user_content_manager_remove_filter(content_manager_, adblock_filter_);
        }
    }
    if (content_manager_ && custom_adblock_filter_) {
        if (config_.adblock_enabled) {
            webkit_user_content_manager_add_filter(content_manager_, custom_adblock_filter_);
        } else {
            webkit_user_content_manager_remove_filter(content_manager_, custom_adblock_filter_);
        }
    }
}

void BrowserWindow::apply_theme_css() {
    if (!css_provider_) {
        css_provider_ = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(
            gdk_display_get_default(),
            GTK_STYLE_PROVIDER(css_provider_),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }

    std::string css = build_theme_css(config_.dark_theme, config_.accent);
    gtk_css_provider_load_from_string(css_provider_, css.c_str());

    GdkRGBA bg = config_.dark_theme ? GdkRGBA{0.055f, 0.063f, 0.090f, 1.0f}
                                    : GdkRGBA{0.96f, 0.97f, 0.985f, 1.0f};
    for (auto& t : tabs_) {
        if (t->webview) {
            webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(t->webview), &bg);
        }
    }
}

void BrowserWindow::build_native_newtab_view() {
    ntp_view_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(ntp_view_, "zen-ntp-bg");
    gtk_widget_set_hexpand(ntp_view_, TRUE);
    gtk_widget_set_vexpand(ntp_view_, TRUE);

    GtkWidget* center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_vexpand(center, TRUE);
    gtk_widget_set_size_request(center, 620, -1);

    ntp_clock_label_ = gtk_label_new("--:--");
    gtk_widget_add_css_class(ntp_clock_label_, "zen-ntp-clock");
    gtk_box_append(GTK_BOX(center), ntp_clock_label_);

    GtkWidget* sub = gtk_label_new(
        incognito_
            ? "🕵 无痕模式 · 零磁盘 Cookie/历史/会话 · 关闭即销毁"
            : "ZenLite · 零 WebKit 新标签页 · Ctrl+K 极速切换 · Ctrl+Alt+S 分屏双开");
    gtk_widget_add_css_class(sub, "zen-ntp-sub");
    gtk_box_append(GTK_BOX(center), sub);

    // Search Pill
    GtkWidget* search_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(search_wrap, "zen-ntp-search-wrap");
    gtk_widget_set_size_request(search_wrap, 560, -1);

    ntp_search_entry_ = gtk_entry_new();
    gtk_widget_add_css_class(ntp_search_entry_, "zen-omnibox-entry");
    gtk_widget_set_hexpand(ntp_search_entry_, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(ntp_search_entry_), "搜索内容，或直接输入网址...");

    GtkWidget* go_btn = gtk_button_new_with_label("前往");
    gtk_widget_add_css_class(go_btn, "zen-ntp-go-btn");

    auto submit_ntp = +[](BrowserWindow* self) {
        const char* txt = gtk_editable_get_text(GTK_EDITABLE(self->ntp_search_entry_));
        if (txt && txt[0] != '\0') {
            std::string q = txt;
            gtk_editable_set_text(GTK_EDITABLE(self->ntp_search_entry_), "");
            self->navigate_active(q);
        }
    };
    g_signal_connect_swapped(ntp_search_entry_, "activate", G_CALLBACK(submit_ntp), this);
    g_signal_connect_swapped(go_btn, "clicked", G_CALLBACK(submit_ntp), this);

    gtk_box_append(GTK_BOX(search_wrap), ntp_search_entry_);
    gtk_box_append(GTK_BOX(search_wrap), go_btn);
    gtk_box_append(GTK_BOX(center), search_wrap);

    // Quick access glass tiles
    GtkWidget* tiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_halign(tiles, GTK_ALIGN_CENTER);
    struct QuickSite { const char* mono; const char* name; const char* url; };
    const QuickSite sites[] = {
        {"GH", "GitHub", "https://github.com"},
        {"DD", "DuckDuckGo", "https://duckduckgo.com"},
        {"W",  "Wikipedia", "https://zh.wikipedia.org"},
        {"Y",  "Hacker News", "https://news.ycombinator.com"}
    };
    for (const auto& s : sites) {
        GtkWidget* btn = gtk_button_new();
        gtk_widget_add_css_class(btn, "zen-ntp-tile");
        GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_halign(inner, GTK_ALIGN_CENTER);

        GtkWidget* ico = gtk_label_new(s.mono);
        gtk_widget_add_css_class(ico, "zen-ntp-tile-ico");
        GtkWidget* nm = gtk_label_new(s.name);
        gtk_widget_add_css_class(nm, "zen-ntp-tile-name");
        gtk_box_append(GTK_BOX(inner), ico);
        gtk_box_append(GTK_BOX(inner), nm);
        gtk_button_set_child(GTK_BUTTON(btn), inner);

        auto* u = new std::string(s.url);
        g_object_set_data_full(G_OBJECT(btn), "ntp-url", u, +[](gpointer p) {
            delete static_cast<std::string*>(p);
        });
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            auto* url_ptr = static_cast<std::string*>(g_object_get_data(G_OBJECT(b), "ntp-url"));
            if (url_ptr) static_cast<BrowserWindow*>(ud)->navigate_active(*url_ptr);
        }), this);
        gtk_box_append(GTK_BOX(tiles), btn);
    }
    gtk_box_append(GTK_BOX(center), tiles);

    ntp_mem_hint_ = gtk_label_new("⚡ 零 WebKit 进程待机中 · Ctrl+Shift+S 一键释放内存 · 🔑 自动加密密码管理");
    gtk_widget_add_css_class(ntp_mem_hint_, "zen-ntp-hint");
    gtk_box_append(GTK_BOX(center), ntp_mem_hint_);

    gtk_box_append(GTK_BOX(ntp_view_), center);
    gtk_stack_add_named(GTK_STACK(web_stack_), ntp_view_, "ntp");
}

void BrowserWindow::build_password_prompt_card() {
    pwd_prompt_card_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(pwd_prompt_card_, "zen-pwd-card");
    gtk_widget_set_halign(pwd_prompt_card_, GTK_ALIGN_END);
    gtk_widget_set_valign(pwd_prompt_card_, GTK_ALIGN_START);
    gtk_widget_set_size_request(pwd_prompt_card_, 310, -1);
    gtk_widget_set_visible(pwd_prompt_card_, FALSE);

    GtkWidget* top_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pwd_prompt_title_ = gtk_label_new("🔑 保存密码到加密保险库？");
    gtk_widget_add_css_class(pwd_prompt_title_, "zen-pop-title");
    gtk_widget_set_halign(pwd_prompt_title_, GTK_ALIGN_START);
    gtk_widget_set_hexpand(pwd_prompt_title_, TRUE);

    GtkWidget* close_btn = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(close_btn, "zen-icon-btn");
    g_signal_connect_swapped(close_btn, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->hide_password_prompt();
    }), this);
    gtk_box_append(GTK_BOX(top_row), pwd_prompt_title_);
    gtk_box_append(GTK_BOX(top_row), close_btn);

    pwd_prompt_origin_ = gtk_label_new("");
    gtk_widget_add_css_class(pwd_prompt_origin_, "zen-pop-desc");
    gtk_widget_set_halign(pwd_prompt_origin_, GTK_ALIGN_START);

    pwd_prompt_user_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(pwd_prompt_user_entry_), "用户名 / 邮箱");

    pwd_prompt_pass_entry_ = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(pwd_prompt_pass_entry_), TRUE);

    GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pwd_prompt_save_btn_ = gtk_button_new_with_label("保存密码");
    gtk_widget_add_css_class(pwd_prompt_save_btn_, "zen-btn-primary");
    gtk_widget_set_hexpand(pwd_prompt_save_btn_, TRUE);

    GtkWidget* btn_ignore = gtk_button_new_with_label("暂不");
    gtk_widget_add_css_class(btn_ignore, "zen-chip");

    GtkWidget* btn_never = gtk_button_new_with_label("永不保存");
    gtk_widget_add_css_class(btn_never, "zen-chip");

    g_signal_connect_swapped(pwd_prompt_save_btn_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        const char* u = gtk_editable_get_text(GTK_EDITABLE(self->pwd_prompt_user_entry_));
        const char* p = gtk_editable_get_text(GTK_EDITABLE(self->pwd_prompt_pass_entry_));
        std::string user = u ? u : "";
        std::string pass = p ? p : "";
        if (!self->pending_pwd_.origin.empty() && !pass.empty()) {
            bool ok = self->vault_.save_or_update(self->pending_pwd_.origin, user, pass);
            if (ok) {
                self->show_toast(self->pending_pwd_.is_update ? "🔑 密码已加密更新" : "🔑 密码已 AES-256 加密保存");
                self->sync_toolbar_to_active_tab();
            } else {
                self->show_toast("❌ 密码写入失败，请检查磁盘空间或权限");
            }
        }
        if (!pass.empty()) OPENSSL_cleanse(pass.data(), pass.size());
        self->hide_password_prompt();
    }), this);

    g_signal_connect_swapped(btn_ignore, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->hide_password_prompt();
    }), this);

    g_signal_connect_swapped(btn_never, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        if (!self->pending_pwd_.origin.empty()) {
            if (self->vault_.add_never_save(self->pending_pwd_.origin)) {
                self->show_toast("已将该站点加入「永不保存」名单");
            } else {
                self->show_toast("❌ 写入「永不保存」名单失败");
            }
        }
        self->hide_password_prompt();
    }), this);

    gtk_box_append(GTK_BOX(actions), pwd_prompt_save_btn_);
    gtk_box_append(GTK_BOX(actions), btn_ignore);
    gtk_box_append(GTK_BOX(actions), btn_never);

    gtk_box_append(GTK_BOX(pwd_prompt_card_), top_row);
    gtk_box_append(GTK_BOX(pwd_prompt_card_), pwd_prompt_origin_);
    gtk_box_append(GTK_BOX(pwd_prompt_card_), pwd_prompt_user_entry_);
    gtk_box_append(GTK_BOX(pwd_prompt_card_), pwd_prompt_pass_entry_);
    gtk_box_append(GTK_BOX(pwd_prompt_card_), actions);

    gtk_overlay_add_overlay(GTK_OVERLAY(viewport_overlay_), pwd_prompt_card_);
}

void BrowserWindow::build_permission_prompt_card() {
    perm_card_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(perm_card_, "zen-perm-card");
    gtk_widget_set_halign(perm_card_, GTK_ALIGN_START);
    gtk_widget_set_valign(perm_card_, GTK_ALIGN_START);
    gtk_widget_set_size_request(perm_card_, 320, -1);
    gtk_widget_set_visible(perm_card_, FALSE);

    perm_title_ = gtk_label_new("🔐 站点权限请求");
    gtk_widget_add_css_class(perm_title_, "zen-pop-title");
    gtk_widget_set_halign(perm_title_, GTK_ALIGN_START);

    perm_desc_ = gtk_label_new("");
    gtk_widget_add_css_class(perm_desc_, "zen-pop-desc");
    gtk_label_set_wrap(GTK_LABEL(perm_desc_), TRUE);
    gtk_widget_set_halign(perm_desc_, GTK_ALIGN_START);

    GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_allow = gtk_button_new_with_label("允许");
    gtk_widget_add_css_class(btn_allow, "zen-btn-primary");
    gtk_widget_set_hexpand(btn_allow, TRUE);

    GtkWidget* btn_deny = gtk_button_new_with_label("拒绝");
    gtk_widget_add_css_class(btn_deny, "zen-chip");
    gtk_widget_set_hexpand(btn_deny, TRUE);

    g_signal_connect_swapped(btn_allow, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->resolve_pending_permission(true);
    }), this);
    g_signal_connect_swapped(btn_deny, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->resolve_pending_permission(false);
    }), this);

    gtk_box_append(GTK_BOX(actions), btn_allow);
    gtk_box_append(GTK_BOX(actions), btn_deny);
    gtk_box_append(GTK_BOX(perm_card_), perm_title_);
    gtk_box_append(GTK_BOX(perm_card_), perm_desc_);
    gtk_box_append(GTK_BOX(perm_card_), actions);

    gtk_overlay_add_overlay(GTK_OVERLAY(viewport_overlay_), perm_card_);
}

gboolean BrowserWindow::handle_permission_request(WebKitWebView* view, WebKitPermissionRequest* req) {
    if (!req) return FALSE;

    // Deny any previous unanswered request cleanly before displaying the new one
    resolve_pending_permission(false);

    std::string perm_name = "敏感设备权限";
    if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(req)) {
        auto* um = WEBKIT_USER_MEDIA_PERMISSION_REQUEST(req);
        bool aud = webkit_user_media_permission_is_for_audio_device(um);
        bool vid = webkit_user_media_permission_is_for_video_device(um);
        bool disp = webkit_user_media_permission_is_for_display_device(um);
        if (disp) perm_name = "🖥 共享屏幕画面";
        else if (aud && vid) perm_name = "🎤 麦克风 与 📷 摄像头";
        else if (aud) perm_name = "🎤 麦克风";
        else if (vid) perm_name = "📷 摄像头";
    } else if (WEBKIT_IS_NOTIFICATION_PERMISSION_REQUEST(req)) {
        perm_name = "🔔 发送桌面通知";
    } else if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(req)) {
        perm_name = "📍 获取地理位置";
    } else if (WEBKIT_IS_CLIPBOARD_PERMISSION_REQUEST(req)) {
        perm_name = "📋 读取剪贴板内容";
    } else if (WEBKIT_IS_MEDIA_KEY_SYSTEM_PERMISSION_REQUEST(req)) {
        perm_name = "🎬 播放受保护媒体 (DRM)";
    }

    const char* uri = view ? webkit_web_view_get_uri(view) : nullptr;
    std::string origin = PasswordVault::normalize_origin(uri ? uri : "");
    if (origin.empty()) origin = uri ? uri : "当前页面";

    pending_perm_request_ = WEBKIT_PERMISSION_REQUEST(g_object_ref(req));
    gtk_label_set_text(GTK_LABEL(perm_title_), ("🔐 请求权限：" + perm_name).c_str());
    gtk_label_set_text(GTK_LABEL(perm_desc_), (origin + "\n希望使用上述权限，是否允许？").c_str());
    gtk_widget_set_visible(perm_card_, TRUE);
    return TRUE;
}

void BrowserWindow::resolve_pending_permission(bool allow) {
    if (perm_card_) gtk_widget_set_visible(perm_card_, FALSE);
    if (!pending_perm_request_) return;
    WebKitPermissionRequest* req = pending_perm_request_;
    pending_perm_request_ = nullptr;
    if (allow) {
        webkit_permission_request_allow(req);
        show_toast("✓ 已允许站点权限请求");
    } else {
        webkit_permission_request_deny(req);
    }
    g_object_unref(req);
}

void BrowserWindow::setup_url_entry_ux(GtkWidget* entry) {
    // 1. 1-click Clear (×) trailing icon button (shown whenever text is non-empty)
    auto sync_clear_icon = +[](GtkEditable* ed, gpointer) {
        const char* txt = gtk_editable_get_text(ed);
        bool non_empty = (txt && txt[0] != '\0');
        gtk_entry_set_icon_from_icon_name(
            GTK_ENTRY(ed), GTK_ENTRY_ICON_SECONDARY,
            non_empty ? "edit-clear-symbolic" : nullptr);
        gtk_entry_set_icon_tooltip_text(
            GTK_ENTRY(ed), GTK_ENTRY_ICON_SECONDARY,
            non_empty ? "一键清空网址 (Ctrl+Backspace)" : nullptr);
    };
    g_signal_connect(entry, "changed", G_CALLBACK(sync_clear_icon), nullptr);

    g_signal_connect(entry, "icon-release", G_CALLBACK(+[](GtkEntry* e, GtkEntryIconPosition pos, gpointer ud) {
        if (pos != GTK_ENTRY_ICON_SECONDARY) return;
        auto* self = static_cast<BrowserWindow*>(ud);
        if (self->suggest_popover_) gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
        gtk_editable_set_text(GTK_EDITABLE(e), "");
        gtk_widget_grab_focus(GTK_WIDGET(e));
    }), this);

    // 2. Ctrl+Backspace / Ctrl+Delete immediately clears the entire URL bar
    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey* ctrl, guint keyval, guint,
                                                             GdkModifierType state, gpointer ud) -> gboolean {
        bool has_ctrl = (state & GDK_CONTROL_MASK) != 0;
        if (has_ctrl && (keyval == GDK_KEY_BackSpace || keyval == GDK_KEY_Delete)) {
            auto* self = static_cast<BrowserWindow*>(ud);
            GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
            if (self->suggest_popover_) gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
            gtk_editable_set_text(GTK_EDITABLE(w), "");
            return TRUE;
        }
        return FALSE;
    }), this);
    gtk_widget_add_controller(entry, key_ctrl);

    // 3. Single-click select-all when focusing an unfocused URL bar (Chrome / Zen style)
    auto* select_pending = new bool(false);
    g_object_set_data_full(G_OBJECT(entry), "zen-select-pending", select_pending,
                           +[](gpointer p) { delete static_cast<bool*>(p); });

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
    g_signal_connect(click, "pressed", G_CALLBACK(+[](GtkGestureClick* g, int n_press, double, double, gpointer) {
        GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
        auto* pending = static_cast<bool*>(g_object_get_data(G_OBJECT(w), "zen-select-pending"));
        if (!pending) return;
        *pending = (n_press == 1 && !gtk_widget_has_focus(w));
    }), nullptr);
    auto on_release = +[](GtkGestureClick* g, int, double, double, gpointer) {
        GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
        auto* pending = static_cast<bool*>(g_object_get_data(G_OBJECT(w), "zen-select-pending"));
        if (!pending || !*pending) return;
        *pending = false;
        int start = 0;
        int end = 0;
        if (!gtk_editable_get_selection_bounds(GTK_EDITABLE(w), &start, &end) || start == end) {
            g_object_ref(w);
            g_idle_add(+[](gpointer data) -> gboolean {
                GtkWidget* ew = GTK_WIDGET(data);
                if (gtk_widget_has_focus(ew)) {
                    int s = 0;
                    int e = 0;
                    if (!gtk_editable_get_selection_bounds(GTK_EDITABLE(ew), &s, &e) || s == e) {
                        gtk_editable_select_region(GTK_EDITABLE(ew), 0, -1);
                    }
                }
                g_object_unref(ew);
                return G_SOURCE_REMOVE;
            }, w);
        }
    };
    g_signal_connect(click, "released", G_CALLBACK(on_release), nullptr);
    gtk_widget_add_controller(entry, GTK_EVENT_CONTROLLER(click));
}

void BrowserWindow::build_quick_switcher_card() {
    quick_card_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(quick_card_, "zen-quick-card");
    gtk_widget_set_halign(quick_card_, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(quick_card_, GTK_ALIGN_START);
    gtk_widget_set_size_request(quick_card_, 540, -1);
    gtk_widget_set_visible(quick_card_, FALSE);

    quick_entry_ = gtk_entry_new();
    gtk_widget_add_css_class(quick_entry_, "zen-quick-entry");
    gtk_entry_set_placeholder_text(GTK_ENTRY(quick_entry_),
                                   "快速切换标签 / 书签 / 历史（Shift+Enter 分屏打开 · Esc 关闭）");

    g_signal_connect(quick_entry_, "changed", G_CALLBACK(+[](GtkEditable* ed, gpointer ud) {
        const char* txt = gtk_editable_get_text(ed);
        static_cast<BrowserWindow*>(ud)->refresh_quick_switcher_results(txt ? txt : "");
    }), this);

    GtkEventController* qkey = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(qkey, GTK_PHASE_CAPTURE);
    g_signal_connect(qkey, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint keyval, guint,
                                                         GdkModifierType state, gpointer ud) -> gboolean {
        auto* self = static_cast<BrowserWindow*>(ud);
        bool shift = (state & GDK_SHIFT_MASK) != 0;
        bool ctrl = (state & GDK_CONTROL_MASK) != 0;
        if (keyval == GDK_KEY_Escape) {
            self->toggle_quick_switcher(false);
            return TRUE;
        }
        if (keyval == GDK_KEY_Down || (ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_j))) {
            if (!self->quick_items_.empty()) {
                self->quick_selected_ = (self->quick_selected_ + 1) % static_cast<int>(self->quick_items_.size());
                self->render_quick_switcher_rows();
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Up || (ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_k))) {
            if (!self->quick_items_.empty()) {
                int n = static_cast<int>(self->quick_items_.size());
                self->quick_selected_ = (self->quick_selected_ - 1 + n) % n;
                self->render_quick_switcher_rows();
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
            self->execute_quick_switcher(self->quick_selected_, shift);
            return TRUE;
        }
        return FALSE;
    }), this);
    gtk_widget_add_controller(quick_entry_, qkey);

    quick_list_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_box_append(GTK_BOX(quick_card_), quick_entry_);
    gtk_box_append(GTK_BOX(quick_card_), quick_list_box_);

    gtk_overlay_add_overlay(GTK_OVERLAY(viewport_overlay_), quick_card_);
}

void BrowserWindow::build_ui() {
    window_ = gtk_application_window_new(app_);
    gtk_window_set_title(GTK_WINDOW(window_), "ZenLite");
    gtk_window_set_default_size(GTK_WINDOW(window_), 1280, 820);
    gtk_widget_add_css_class(window_, "zen-window");

    g_signal_connect(window_, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer ud) -> gboolean {
        static_cast<BrowserWindow*>(ud)->save_session_now();
        return FALSE;
    }), this);

    GtkWidget* header = gtk_header_bar_new();
    gtk_widget_add_css_class(header, "zen-header");
    gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(header), TRUE);
    gtk_window_set_titlebar(GTK_WINDOW(window_), header);

    top_bar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_hexpand(top_bar_, TRUE);
    gtk_widget_set_valign(top_bar_, GTK_ALIGN_CENTER);

    auto make_icon_btn = [](const char* icon_name, const char* tooltip) -> GtkWidget* {
        GtkWidget* b = gtk_button_new_from_icon_name(icon_name);
        gtk_widget_add_css_class(b, "zen-icon-btn");
        gtk_widget_set_tooltip_text(b, tooltip);
        return b;
    };

    btn_sidebar_top_ = make_icon_btn("sidebar-show-symbolic", "切换 Zen 侧边栏 (Ctrl+B)");
    btn_back_top_ = make_icon_btn("go-previous-symbolic", "后退 (Alt+Left)");
    btn_fwd_top_ = make_icon_btn("go-next-symbolic", "前进 (Alt+Right)");
    btn_reload_top_ = make_icon_btn("view-refresh-symbolic", "刷新 / 停止 (Ctrl+R)");

    g_signal_connect_swapped(btn_sidebar_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->config_.sidebar_visible = !self->config_.sidebar_visible;
        self->storage_.save_config(self->config_);
        self->apply_layout_mode();
    }), this);
    g_signal_connect_swapped(btn_back_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->go_back(); }), this);
    g_signal_connect_swapped(btn_fwd_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->go_forward(); }), this);
    g_signal_connect_swapped(btn_reload_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->reload_or_stop(); }), this);

    // Chrome-inspired pill Omnibox
    GtkWidget* omni_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(omni_wrap, "zen-omnibox-wrap");
    gtk_widget_set_hexpand(omni_wrap, TRUE);
    gtk_widget_set_size_request(omni_wrap, 340, -1);

    security_icon_top_ = gtk_image_new_from_icon_name("system-search-symbolic");
    gtk_widget_add_css_class(security_icon_top_, "zen-security-icon");
    gtk_image_set_pixel_size(GTK_IMAGE(security_icon_top_), 14);

    url_entry_top_ = gtk_entry_new();
    gtk_widget_add_css_class(url_entry_top_, "zen-omnibox-entry");
    gtk_widget_set_hexpand(url_entry_top_, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(url_entry_top_), "输入网址或搜索内容...");
    setup_url_entry_ux(url_entry_top_);

    btn_bookmark_top_ = make_icon_btn("non-starred-symbolic", "收藏当前页 (Ctrl+D)");

    gtk_box_append(GTK_BOX(omni_wrap), security_icon_top_);
    gtk_box_append(GTK_BOX(omni_wrap), url_entry_top_);
    gtk_box_append(GTK_BOX(omni_wrap), btn_bookmark_top_);

    g_signal_connect(url_entry_top_, "activate", G_CALLBACK(+[](GtkEntry* entry, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        if (self->suggest_popover_) gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
        const char* txt = gtk_editable_get_text(GTK_EDITABLE(entry));
        self->navigate_active(txt ? txt : "");
    }), this);

    g_signal_connect(url_entry_top_, "changed", G_CALLBACK(+[](GtkEditable* ed, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        if (self->updating_url_entry_) return;
        const char* txt = gtk_editable_get_text(ed);
        self->update_suggestions(GTK_WIDGET(ed), txt ? txt : "");
    }), this);

    g_signal_connect_swapped(btn_bookmark_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->toggle_bookmark_current();
    }), this);

    // Right toolbar controls
    btn_ram_pill_top_ = gtk_button_new_with_label("⚡ -- MB");
    gtk_widget_add_css_class(btn_ram_pill_top_, "zen-ram-pill");
    gtk_widget_set_tooltip_text(btn_ram_pill_top_, "点击深度清理内存 & 休眠后台标签 (Ctrl+Shift+S)");
    g_signal_connect_swapped(btn_ram_pill_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->deep_purge_memory();
    }), this);

    btn_split_top_ = make_icon_btn("view-dual-symbolic", "分屏双开视图 (Ctrl+Alt+S)");
    g_signal_connect_swapped(btn_split_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->toggle_split_view();
    }), this);

    btn_downloads_top_ = make_icon_btn("folder-download-symbolic", "下载记录与目录 (Ctrl+J)");
    g_signal_connect(btn_downloads_top_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
        static_cast<BrowserWindow*>(ud)->show_downloads_popover(GTK_WIDGET(btn));
    }), this);

    btn_passwords_top_ = make_icon_btn("dialog-password-symbolic", "🔑 密码管理器与自动填充 (AES-256-GCM 加密)");
    g_signal_connect(btn_passwords_top_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
        static_cast<BrowserWindow*>(ud)->show_password_manager_popover(GTK_WIDGET(btn));
    }), this);

    btn_shield_top_ = make_icon_btn("security-high-symbolic", "广告与追踪器拦截 (WebKit原生编译引擎)");
    g_signal_connect_swapped(btn_shield_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->config_.adblock_enabled = !self->config_.adblock_enabled;
        self->storage_.save_config(self->config_);
        self->apply_webkit_settings();
        self->sync_toolbar_to_active_tab();
        self->show_toast(self->config_.adblock_enabled ? "🛡 已开启广告与追踪器拦截" : "🛡 已暂停广告拦截");
    }), this);

    btn_eco_top_ = make_icon_btn("weather-clear-night-symbolic", "Eco 极致省内存模式 (禁用 WebGL / 第三方字体)");
    g_signal_connect_swapped(btn_eco_top_, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->config_.eco_mode = !self->config_.eco_mode;
        self->storage_.save_config(self->config_);
        self->apply_webkit_settings();
        self->sync_toolbar_to_active_tab();
        self->show_toast(self->config_.eco_mode ? "🌿 Eco 省内存模式已开启" : "🌿 Eco 模式已关闭");
    }), this);

    btn_bookmarks_menu_top_ = make_icon_btn("user-bookmarks-symbolic", "书签与最近历史");
    g_signal_connect(btn_bookmarks_menu_top_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
        static_cast<BrowserWindow*>(ud)->show_bookmarks_popover(GTK_WIDGET(btn));
    }), this);

    btn_settings_top_ = make_icon_btn("open-menu-symbolic", "设置、内存策略与布局切换");
    g_signal_connect(btn_settings_top_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
        static_cast<BrowserWindow*>(ud)->show_settings_popover(GTK_WIDGET(btn));
    }), this);

    gtk_box_append(GTK_BOX(top_bar_), btn_sidebar_top_);
    if (incognito_) {
        GtkWidget* inc_lbl = gtk_label_new("🕵 无痕");
        gtk_widget_add_css_class(inc_lbl, "zen-incognito-badge");
        gtk_box_append(GTK_BOX(top_bar_), inc_lbl);
    }
    gtk_box_append(GTK_BOX(top_bar_), btn_back_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_fwd_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_reload_top_);
    gtk_box_append(GTK_BOX(top_bar_), omni_wrap);
    gtk_box_append(GTK_BOX(top_bar_), btn_ram_pill_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_split_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_downloads_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_passwords_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_shield_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_eco_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_bookmarks_menu_top_);
    gtk_box_append(GTK_BOX(top_bar_), btn_settings_top_);

    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header), top_bar_);

    // Root vertical layout
    root_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(window_), root_box_);

    load_progress_bar_ = gtk_progress_bar_new();
    gtk_widget_add_css_class(load_progress_bar_, "zen-progress");
    gtk_widget_set_visible(load_progress_bar_, FALSE);
    gtk_box_append(GTK_BOX(root_box_), load_progress_bar_);

    body_box_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(body_box_, TRUE);
    gtk_widget_set_vexpand(body_box_, TRUE);
    gtk_box_append(GTK_BOX(root_box_), body_box_);

    // Left Zen Sidebar
    sidebar_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(sidebar_box_, "zen-sidebar");
    gtk_widget_set_size_request(sidebar_box_, 252, -1);
    gtk_box_append(GTK_BOX(body_box_), sidebar_box_);

    // Zen Unified Single-Toolbar Controls
    zen_sidebar_nav_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    {
        GtkWidget* nav_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        btn_back_zen_ = make_icon_btn("go-previous-symbolic", "后退");
        btn_fwd_zen_ = make_icon_btn("go-next-symbolic", "前进");
        btn_reload_zen_ = make_icon_btn("view-refresh-symbolic", "刷新");
        GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, TRUE);
        btn_split_zen_ = make_icon_btn("view-dual-symbolic", "分屏双开 (Ctrl+Alt+S)");
        btn_passwords_zen_ = make_icon_btn("dialog-password-symbolic", "密码管理器");
        btn_settings_zen_ = make_icon_btn("open-menu-symbolic", "设置与内存策略");

        g_signal_connect_swapped(btn_back_zen_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->go_back(); }), this);
        g_signal_connect_swapped(btn_fwd_zen_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->go_forward(); }), this);
        g_signal_connect_swapped(btn_reload_zen_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->reload_or_stop(); }), this);
        g_signal_connect_swapped(btn_split_zen_, "clicked", G_CALLBACK(+[](BrowserWindow* self) { self->toggle_split_view(); }), this);
        g_signal_connect(btn_passwords_zen_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
            static_cast<BrowserWindow*>(ud)->show_password_manager_popover(GTK_WIDGET(btn));
        }), this);
        g_signal_connect(btn_settings_zen_, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
            static_cast<BrowserWindow*>(ud)->show_settings_popover(GTK_WIDGET(btn));
        }), this);

        gtk_box_append(GTK_BOX(nav_row), btn_back_zen_);
        gtk_box_append(GTK_BOX(nav_row), btn_fwd_zen_);
        gtk_box_append(GTK_BOX(nav_row), btn_reload_zen_);
        gtk_box_append(GTK_BOX(nav_row), spacer);
        gtk_box_append(GTK_BOX(nav_row), btn_split_zen_);
        gtk_box_append(GTK_BOX(nav_row), btn_passwords_zen_);
        gtk_box_append(GTK_BOX(nav_row), btn_settings_zen_);

        GtkWidget* zen_omni_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(zen_omni_wrap, "zen-omnibox-wrap");
        gtk_widget_add_css_class(zen_omni_wrap, "zen-omnibox-compact");
        url_entry_zen_ = gtk_entry_new();
        gtk_widget_add_css_class(url_entry_zen_, "zen-omnibox-entry");
        gtk_widget_set_hexpand(url_entry_zen_, TRUE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(url_entry_zen_), "搜索或输入网址...");
        setup_url_entry_ux(url_entry_zen_);
        g_signal_connect(url_entry_zen_, "activate", G_CALLBACK(+[](GtkEntry* entry, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            if (self->suggest_popover_) gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
            const char* txt = gtk_editable_get_text(GTK_EDITABLE(entry));
            self->navigate_active(txt ? txt : "");
        }), this);
        g_signal_connect(url_entry_zen_, "changed", G_CALLBACK(+[](GtkEditable* ed, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            if (self->updating_url_entry_) return;
            const char* txt = gtk_editable_get_text(ed);
            self->update_suggestions(GTK_WIDGET(ed), txt ? txt : "");
        }), this);
        gtk_box_append(GTK_BOX(zen_omni_wrap), url_entry_zen_);

        gtk_box_append(GTK_BOX(zen_sidebar_nav_), nav_row);
        gtk_box_append(GTK_BOX(zen_sidebar_nav_), zen_omni_wrap);
    }
    gtk_box_append(GTK_BOX(sidebar_box_), zen_sidebar_nav_);

    // Zen Essentials Pinned Grid
    essentials_label_ = gtk_label_new("ESSENTIALS");
    gtk_widget_add_css_class(essentials_label_, "zen-section-label");
    gtk_widget_set_halign(essentials_label_, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(sidebar_box_), essentials_label_);

    essentials_grid_ = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(essentials_grid_), 6);
    gtk_grid_set_row_spacing(GTK_GRID(essentials_grid_), 6);
    gtk_grid_set_column_homogeneous(GTK_GRID(essentials_grid_), TRUE);
    gtk_box_append(GTK_BOX(sidebar_box_), essentials_grid_);

    GtkWidget* tabs_lbl = gtk_label_new("TABS");
    gtk_widget_add_css_class(tabs_lbl, "zen-section-label");
    gtk_widget_set_halign(tabs_lbl, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(sidebar_box_), tabs_lbl);

    GtkWidget* tabs_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tabs_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(tabs_scroll, TRUE);

    GtkWidget* tabs_inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    tabs_list_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(tabs_inner), tabs_list_box_);

    GtkWidget* new_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    GtkWidget* btn_new_tab = gtk_button_new_with_label("+  新建标签页");
    gtk_widget_add_css_class(btn_new_tab, "zen-newtab-btn");
    gtk_widget_set_hexpand(btn_new_tab, TRUE);
    g_signal_connect_swapped(btn_new_tab, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->create_tab(kNewTabUrl, true, false, self->active_workspace_id_);
    }), this);

    GtkWidget* btn_quick = gtk_button_new_with_label("Ctrl+K");
    gtk_widget_add_css_class(btn_quick, "zen-quick-pill");
    gtk_widget_set_tooltip_text(btn_quick, "快速切换标签 / 书签 / 历史 (Ctrl+K)");
    g_signal_connect_swapped(btn_quick, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->toggle_quick_switcher(!gtk_widget_get_visible(self->quick_card_));
    }), this);

    gtk_box_append(GTK_BOX(new_row), btn_new_tab);
    gtk_box_append(GTK_BOX(new_row), btn_quick);
    gtk_box_append(GTK_BOX(tabs_inner), new_row);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tabs_scroll), tabs_inner);
    gtk_box_append(GTK_BOX(sidebar_box_), tabs_scroll);

    // Live Memory HUD Card
    GtkWidget* mem_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(mem_card, "zen-mem-card");

    GtkWidget* mem_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    mem_value_label_ = gtk_label_new("⚡ -- MB");
    gtk_widget_add_css_class(mem_value_label_, "zen-mem-value");
    gtk_widget_set_halign(mem_value_label_, GTK_ALIGN_START);
    gtk_widget_set_hexpand(mem_value_label_, TRUE);

    GtkWidget* btn_purge = gtk_button_new_with_label("深度释放");
    gtk_widget_add_css_class(btn_purge, "zen-purge-btn");
    gtk_widget_set_tooltip_text(btn_purge, "休眠全部后台标签 + 清空内存缓存 + 归还堆页 (Ctrl+Shift+S)");
    g_signal_connect_swapped(btn_purge, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->deep_purge_memory();
    }), this);

    gtk_box_append(GTK_BOX(mem_top), mem_value_label_);
    gtk_box_append(GTK_BOX(mem_top), btn_purge);

    mem_progress_bar_ = gtk_progress_bar_new();
    gtk_widget_add_css_class(mem_progress_bar_, "zen-mem-bar");

    mem_sub_label_ = gtk_label_new("0 Web进程 · 0 休眠");
    gtk_widget_add_css_class(mem_sub_label_, "zen-mem-sub");
    gtk_widget_set_halign(mem_sub_label_, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(mem_card), mem_top);
    gtk_box_append(GTK_BOX(mem_card), mem_progress_bar_);
    gtk_box_append(GTK_BOX(mem_card), mem_sub_label_);
    gtk_box_append(GTK_BOX(sidebar_box_), mem_card);

    // Zen Workspace Switcher Bar
    workspace_box_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(workspace_box_, "zen-workspaces");
    gtk_box_set_homogeneous(GTK_BOX(workspace_box_), TRUE);
    gtk_box_append(GTK_BOX(sidebar_box_), workspace_box_);

    // Main Framed Web Viewport
    viewport_overlay_ = gtk_overlay_new();
    gtk_widget_set_hexpand(viewport_overlay_, TRUE);
    gtk_widget_set_vexpand(viewport_overlay_, TRUE);
    gtk_box_append(GTK_BOX(body_box_), viewport_overlay_);

    viewport_frame_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(viewport_frame_, "zen-viewport-frame");
    gtk_widget_set_overflow(viewport_frame_, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_hexpand(viewport_frame_, TRUE);
    gtk_widget_set_vexpand(viewport_frame_, TRUE);

    split_paned_ = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(split_paned_, "zen-split-paned");
    gtk_widget_set_hexpand(split_paned_, TRUE);
    gtk_widget_set_vexpand(split_paned_, TRUE);

    web_stack_ = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(web_stack_), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_widget_set_hexpand(web_stack_, TRUE);
    gtk_widget_set_vexpand(web_stack_, TRUE);

    split_right_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(split_right_box_, TRUE);
    gtk_widget_set_vexpand(split_right_box_, TRUE);
    gtk_widget_set_visible(split_right_box_, FALSE);

    gtk_paned_set_start_child(GTK_PANED(split_paned_), web_stack_);
    gtk_paned_set_resize_start_child(GTK_PANED(split_paned_), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(split_paned_), FALSE);
    gtk_paned_set_end_child(GTK_PANED(split_paned_), split_right_box_);
    gtk_paned_set_resize_end_child(GTK_PANED(split_paned_), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(split_paned_), FALSE);

    gtk_box_append(GTK_BOX(viewport_frame_), split_paned_);

    // Build zero-WebKit Native GTK4 New Tab Page inside web_stack_
    build_native_newtab_view();

    gtk_overlay_set_child(GTK_OVERLAY(viewport_overlay_), viewport_frame_);

    // Floating Find-in-Page Bar
    find_bar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(find_bar_, "zen-findbar");
    gtk_widget_set_halign(find_bar_, GTK_ALIGN_END);
    gtk_widget_set_valign(find_bar_, GTK_ALIGN_START);
    gtk_widget_set_visible(find_bar_, FALSE);

    find_entry_ = gtk_entry_new();
    gtk_widget_add_css_class(find_entry_, "zen-omnibox-entry");
    gtk_widget_set_size_request(find_entry_, 210, -1);
    gtk_entry_set_placeholder_text(GTK_ENTRY(find_entry_), "页内查找...");

    GtkWidget* btn_find_prev = make_icon_btn("go-up-symbolic", "上一个");
    GtkWidget* btn_find_next = make_icon_btn("go-down-symbolic", "下一个");
    GtkWidget* btn_find_close = make_icon_btn("window-close-symbolic", "关闭 (Esc)");

    g_signal_connect(find_entry_, "changed", G_CALLBACK(+[](GtkEditable* ed, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        Tab* t = self->active_tab();
        if (!t || !t->webview) return;
        const char* q = gtk_editable_get_text(ed);
        WebKitFindController* fc = webkit_web_view_get_find_controller(WEBKIT_WEB_VIEW(t->webview));
        if (q && q[0] != '\0') {
            webkit_find_controller_search(fc, q,
                WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE | WEBKIT_FIND_OPTIONS_WRAP_AROUND, 256);
        } else {
            webkit_find_controller_search_finish(fc);
        }
    }), this);

    g_signal_connect(find_entry_, "activate", G_CALLBACK(+[](GtkEntry*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        Tab* t = self->active_tab();
        if (t && t->webview) {
            webkit_find_controller_search_next(webkit_web_view_get_find_controller(WEBKIT_WEB_VIEW(t->webview)));
        }
    }), this);

    g_signal_connect_swapped(btn_find_prev, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        Tab* t = self->active_tab();
        if (t && t->webview) {
            webkit_find_controller_search_previous(webkit_web_view_get_find_controller(WEBKIT_WEB_VIEW(t->webview)));
        }
    }), this);
    g_signal_connect_swapped(btn_find_next, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        Tab* t = self->active_tab();
        if (t && t->webview) {
            webkit_find_controller_search_next(webkit_web_view_get_find_controller(WEBKIT_WEB_VIEW(t->webview)));
        }
    }), this);
    g_signal_connect_swapped(btn_find_close, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->toggle_find_bar(false);
    }), this);

    gtk_box_append(GTK_BOX(find_bar_), find_entry_);
    gtk_box_append(GTK_BOX(find_bar_), btn_find_prev);
    gtk_box_append(GTK_BOX(find_bar_), btn_find_next);
    gtk_box_append(GTK_BOX(find_bar_), btn_find_close);
    gtk_overlay_add_overlay(GTK_OVERLAY(viewport_overlay_), find_bar_);

    // Floating Save/Update Password Card
    build_password_prompt_card();

    // Floating Site Permission Prompt Card
    build_permission_prompt_card();

    // Floating Quick Switcher Command Palette (Ctrl+K)
    build_quick_switcher_card();

    // Floating Toast
    toast_label_ = gtk_label_new("");
    gtk_widget_add_css_class(toast_label_, "zen-toast");
    gtk_widget_set_halign(toast_label_, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(toast_label_, GTK_ALIGN_END);
    gtk_widget_set_visible(toast_label_, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(viewport_overlay_), toast_label_);

    // Autocomplete Suggestions Popover
    suggest_popover_ = gtk_popover_new();
    gtk_widget_add_css_class(suggest_popover_, "zen-popover");
    gtk_popover_set_autohide(GTK_POPOVER(suggest_popover_), FALSE);
    gtk_popover_set_has_arrow(GTK_POPOVER(suggest_popover_), FALSE);
    gtk_widget_set_parent(suggest_popover_, url_entry_top_);
    suggest_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_size_request(suggest_box_, 440, -1);
    gtk_popover_set_child(GTK_POPOVER(suggest_popover_), suggest_box_);
}

void BrowserWindow::restore_or_seed_tabs(const std::string& initial_url) {
    if (incognito_) {
        std::string start_url = initial_url.empty()
                                    ? kNewTabUrl
                                    : zenlite::resolve_input_to_url(initial_url, config_.search_engine);
        create_tab(start_url, true, false, 0);
        return;
    }

    if (config_.restore_session) {
        auto saved = storage_.load_session();
        if (!saved.empty()) {
            int active_id = -1;
            int max_ws = static_cast<int>(workspaces_.size()) - 1;
            for (const auto& st : saved) {
                int safe_ws = (st.workspace_id >= 0 && st.workspace_id <= max_ws) ? st.workspace_id : 0;
                // Restore ALL tabs in hibernated (0 MB) state first!
                int id = create_tab(st.url, false, st.pinned, safe_ws, nullptr, st.title);
                if (st.active) active_id = id;
            }
            if (!initial_url.empty()) {
                create_tab(zenlite::resolve_input_to_url(initial_url, config_.search_engine),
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

    // Default first-run tabs: 2 hibernated Essentials (0 MB RAM) + 1 native New Tab (0 MB WebKit!)
    create_tab("https://github.com", false, true, 0, nullptr, "GitHub");
    create_tab("https://duckduckgo.com", false, true, 0, nullptr, "DuckDuckGo");

    std::string start_url = initial_url.empty()
                                ? kNewTabUrl
                                : zenlite::resolve_input_to_url(initial_url, config_.search_engine);
    create_tab(start_url, true, false, 0);
}

void BrowserWindow::save_session_now() {
    if (incognito_ || !config_.restore_session) return;
    std::vector<SessionTab> out;
    out.reserve(tabs_.size());
    for (const auto& t : tabs_) {
        SessionTab st;
        st.url = t->url;
        st.title = t->title;
        st.workspace_id = t->workspace_id;
        st.pinned = t->pinned;
        st.active = (t->id == active_tab_id_);
        out.push_back(std::move(st));
    }
    storage_.save_session(out);
}

void BrowserWindow::setup_shortcuts() {
    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(&BrowserWindow::on_key_pressed), this);
    gtk_widget_add_controller(window_, key_ctrl);
}

gboolean BrowserWindow::on_key_pressed(GtkEventControllerKey*, guint keyval, guint,
                                       GdkModifierType state, gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    bool ctrl = (state & GDK_CONTROL_MASK) != 0;
    bool shift = (state & GDK_SHIFT_MASK) != 0;
    bool alt = (state & GDK_ALT_MASK) != 0;

    if (keyval == GDK_KEY_Escape) {
        if (self->quick_card_ && gtk_widget_get_visible(self->quick_card_)) {
            self->toggle_quick_switcher(false);
            return TRUE;
        }
        if (self->perm_card_ && gtk_widget_get_visible(self->perm_card_)) {
            self->resolve_pending_permission(false);
            return TRUE;
        }
        if (gtk_widget_get_visible(self->pwd_prompt_card_)) {
            self->hide_password_prompt();
            return TRUE;
        }
        if (gtk_widget_get_visible(self->find_bar_)) {
            self->toggle_find_bar(false);
            return TRUE;
        }
        if (self->suggest_popover_ && gtk_widget_get_visible(self->suggest_popover_)) {
            gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
            return TRUE;
        }
        return FALSE;
    }

    if (keyval == GDK_KEY_F5) { self->reload_or_stop(); return TRUE; }
    if (keyval == GDK_KEY_F11) {
        if (gtk_window_is_fullscreen(GTK_WINDOW(self->window_))) gtk_window_unfullscreen(GTK_WINDOW(self->window_));
        else gtk_window_fullscreen(GTK_WINDOW(self->window_));
        return TRUE;
    }
    if (keyval == GDK_KEY_F12) { self->toggle_devtools(); return TRUE; }

    if (alt && !ctrl) {
        if (keyval == GDK_KEY_Left) { self->go_back(); return TRUE; }
        if (keyval == GDK_KEY_Right) { self->go_forward(); return TRUE; }
        if (keyval == GDK_KEY_q || keyval == GDK_KEY_Q) {
            self->toggle_quick_switcher(!gtk_widget_get_visible(self->quick_card_));
            return TRUE;
        }
        if (keyval == GDK_KEY_d || keyval == GDK_KEY_D) {
            GtkWidget* entry = (self->config_.layout_mode == LayoutMode::ZenUnified && self->config_.sidebar_visible)
                                   ? self->url_entry_zen_ : self->url_entry_top_;
            gtk_widget_grab_focus(entry);
            gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
            return TRUE;
        }
        // Alt+1 / Alt+2 / Alt+3: Instant Zen Workspace switch!
        if (keyval >= GDK_KEY_1 && keyval <= GDK_KEY_3) {
            int wid = static_cast<int>(keyval - GDK_KEY_1);
            if (wid < static_cast<int>(self->workspaces_.size())) {
                self->switch_workspace(wid);
                return TRUE;
            }
        }
    }

    if (!ctrl) return FALSE;

    if (alt) {
        if (keyval == GDK_KEY_s || keyval == GDK_KEY_S) {
            self->toggle_split_view();
            return TRUE;
        }
        if (keyval == GDK_KEY_c || keyval == GDK_KEY_C) {
            self->config_.sidebar_visible = !self->config_.sidebar_visible;
            self->storage_.save_config(self->config_);
            self->apply_layout_mode();
            return TRUE;
        }
    }

    if (shift) {
        if (keyval == GDK_KEY_N || keyval == GDK_KEY_n) { self->launch_new_window(true); return TRUE; }
        if (keyval == GDK_KEY_T || keyval == GDK_KEY_t) { self->reopen_closed_tab(); return TRUE; }
        if (keyval == GDK_KEY_S || keyval == GDK_KEY_s) { self->deep_purge_memory(); return TRUE; }
        if (keyval == GDK_KEY_I || keyval == GDK_KEY_i) { self->toggle_devtools(); return TRUE; }
        if (keyval == GDK_KEY_ISO_Left_Tab || keyval == GDK_KEY_Tab) { self->switch_mru_tab(true); return TRUE; }
    }

    switch (keyval) {
        case GDK_KEY_k: case GDK_KEY_K:
            self->toggle_quick_switcher(!gtk_widget_get_visible(self->quick_card_));
            return TRUE;
        case GDK_KEY_j: case GDK_KEY_J: {
            GtkWidget* anchor = gtk_widget_get_visible(self->top_bar_) ? self->btn_downloads_top_ : self->btn_settings_zen_;
            self->show_downloads_popover(anchor);
            return TRUE;
        }
        case GDK_KEY_n: case GDK_KEY_N:
            self->launch_new_window(false);
            return TRUE;
        case GDK_KEY_t: case GDK_KEY_T:
            self->create_tab(kNewTabUrl, true, false, self->active_workspace_id_);
            return TRUE;
        case GDK_KEY_w: case GDK_KEY_W:
            if (self->active_tab_id_ >= 0) self->close_tab(self->active_tab_id_);
            return TRUE;
        case GDK_KEY_l: case GDK_KEY_L: {
            GtkWidget* entry = (self->config_.layout_mode == LayoutMode::ZenUnified && self->config_.sidebar_visible)
                                   ? self->url_entry_zen_ : self->url_entry_top_;
            gtk_widget_grab_focus(entry);
            gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
            return TRUE;
        }
        case GDK_KEY_b: case GDK_KEY_B:
            self->config_.sidebar_visible = !self->config_.sidebar_visible;
            self->storage_.save_config(self->config_);
            self->apply_layout_mode();
            return TRUE;
        case GDK_KEY_f: case GDK_KEY_F:
            self->toggle_find_bar(true);
            return TRUE;
        case GDK_KEY_r: case GDK_KEY_R:
            self->reload_or_stop();
            return TRUE;
        case GDK_KEY_d: case GDK_KEY_D:
            self->toggle_bookmark_current();
            return TRUE;
        case GDK_KEY_Tab:
            self->switch_mru_tab(false);
            return TRUE;
        case GDK_KEY_plus: case GDK_KEY_equal:
            self->adjust_zoom(0.1);
            return TRUE;
        case GDK_KEY_minus:
            self->adjust_zoom(-0.1);
            return TRUE;
        case GDK_KEY_0:
            self->adjust_zoom(0.0, true);
            return TRUE;
        default:
            break;
    }

    if (keyval >= GDK_KEY_1 && keyval <= GDK_KEY_9) {
        int idx = static_cast<int>(keyval - GDK_KEY_1);
        // Match visual sidebar order: pinned Essentials first, then current workspace tabs
        std::vector<int> ordered;
        for (auto& t : self->tabs_) {
            if (t->pinned) ordered.push_back(t->id);
        }
        for (auto& t : self->tabs_) {
            if (!t->pinned && t->workspace_id == self->active_workspace_id_) ordered.push_back(t->id);
        }
        if (idx >= 0 && idx < static_cast<int>(ordered.size())) {
            self->activate_tab(ordered[static_cast<size_t>(idx)]);
            return TRUE;
        }
    }

    return FALSE;
}

Tab* BrowserWindow::find_tab(int tab_id) {
    for (auto& t : tabs_) {
        if (t->id == tab_id) return t.get();
    }
    return nullptr;
}

Tab* BrowserWindow::active_tab() {
    return find_tab(active_tab_id_);
}

Tab* BrowserWindow::split_tab() {
    return is_split_active() ? find_tab(split_tab_id_) : nullptr;
}

void BrowserWindow::record_mru(int tab_id) {
    mru_tab_ids_.erase(std::remove(mru_tab_ids_.begin(), mru_tab_ids_.end(), tab_id), mru_tab_ids_.end());
    mru_tab_ids_.insert(mru_tab_ids_.begin(), tab_id);
}

void BrowserWindow::detach_split_webview() {
    if (!split_right_box_) return;
    GtkWidget* child = gtk_widget_get_first_child(split_right_box_);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(child), "zen-tab-id"));
        g_object_ref(child);
        gtk_box_remove(GTK_BOX(split_right_box_), child);
        if (find_tab(tid)) {
            std::string stack_name = "tab-" + std::to_string(tid);
            gtk_stack_add_named(GTK_STACK(web_stack_), child, stack_name.c_str());
        }
        g_object_unref(child);
        child = next;
    }
    gtk_widget_set_visible(split_right_box_, FALSE);
}

void BrowserWindow::toggle_split_view(int target_tab_id) {
    if (target_tab_id < 0 && is_split_active()) {
        close_split_view();
        show_toast("已退出分屏视图");
        return;
    }

    int chosen = target_tab_id;
    if (chosen < 0 || chosen == active_tab_id_) {
        for (int mid : mru_tab_ids_) {
            Tab* cand = find_tab(mid);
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
        show_toast("需要至少 2 个网页标签才能开启分屏（按 Ctrl+K 选标签 + Shift+Enter 分屏）");
        return;
    }

    Tab* cur = active_tab();
    if (!cur || cur->url == kNewTabUrl) {
        activate_tab(chosen);
        return;
    }

    detach_split_webview();
    split_tab_id_ = chosen;
    Tab* st = split_tab();
    if (!st) {
        split_tab_id_ = -1;
        return;
    }

    st->last_active = std::time(nullptr);
    if (st->hibernated || !st->webview) {
        wake_tab(st);
    }
    if (st->webview) {
        g_object_ref(st->webview);
        if (gtk_widget_get_parent(st->webview) == web_stack_) {
            gtk_stack_remove(GTK_STACK(web_stack_), st->webview);
        }
        gtk_box_append(GTK_BOX(split_right_box_), st->webview);
        g_object_unref(st->webview);
        gtk_widget_set_visible(split_right_box_, TRUE);
        int pw = gtk_widget_get_width(split_paned_);
        if (pw > 200) gtk_paned_set_position(GTK_PANED(split_paned_), pw / 2);
        show_toast("分屏双开：" + shorten_label(cur->title, 18) + "  |  " + shorten_label(st->title, 18));
    }

    rebuild_sidebar_tabs();
    sync_toolbar_to_active_tab();
    update_memory_hud();
}

void BrowserWindow::close_split_view() {
    detach_split_webview();
    split_tab_id_ = -1;
    rebuild_sidebar_tabs();
    sync_toolbar_to_active_tab();
}

void BrowserWindow::launch_new_window(bool incognito) {
    char exe_buf[4096]{};
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    std::string exe = (len > 0) ? std::string(exe_buf, static_cast<size_t>(len)) : "zenlite";
    GError* err = nullptr;
    gboolean ok = FALSE;
    if (incognito) {
        char* argv[] = {const_cast<char*>(exe.c_str()), const_cast<char*>("--incognito"),
                        const_cast<char*>("--new-instance"), nullptr};
        ok = g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err);
    } else {
        char* argv[] = {const_cast<char*>(exe.c_str()), const_cast<char*>("--new-instance"), nullptr};
        ok = g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err);
    }
    if (ok) {
        show_toast(incognito ? "🕵 已打开无痕隐私窗口" : "已打开独立新窗口");
    } else {
        if (err) g_error_free(err);
        show_toast(incognito ? "打开无痕窗口失败" : "打开独立新窗口失败");
    }
}

int BrowserWindow::count_awake_in_process_group(int group_id, int exclude_tab_id) const {
    if (group_id <= 0) return 0;
    int count = 0;
    for (const auto& t : tabs_) {
        if (t->id != exclude_tab_id && t->webview && t->process_group_id == group_id) {
            count++;
        }
    }
    return count;
}

void BrowserWindow::terminate_webview_safely(Tab* tab) {
    if (!tab || !tab->webview) return;
    // Only terminate the WebKitWebProcess when no other awake sibling tab shares it
    // (e.g. target="_blank" / window.open tabs spawned via related-view).
    if (count_awake_in_process_group(tab->process_group_id, tab->id) == 0) {
        webkit_web_view_terminate_web_process(WEBKIT_WEB_VIEW(tab->webview));
    }
    GtkWidget* parent = gtk_widget_get_parent(tab->webview);
    if (parent == web_stack_) {
        gtk_stack_remove(GTK_STACK(web_stack_), tab->webview);
    } else if (parent == split_right_box_) {
        gtk_box_remove(GTK_BOX(split_right_box_), tab->webview);
        gtk_widget_set_visible(split_right_box_, FALSE);
    }
    tab->webview = nullptr;
    tab->process_group_id = 0;
}

int BrowserWindow::create_tab(const std::string& url, bool switch_to, bool pinned,
                              int workspace_id, WebKitWebView* related_view,
                              const std::string& title_override) {
    auto tab = std::make_unique<Tab>();
    tab->id = next_tab_id_++;
    tab->workspace_id = (workspace_id >= 0) ? workspace_id : active_workspace_id_;
    tab->url = url.empty() ? kNewTabUrl : url;
    if (!title_override.empty()) {
        tab->title = title_override;
    } else {
        tab->title = (tab->url == kNewTabUrl) ? "新标签页" : tab->url;
    }
    tab->pinned = pinned;
    tab->hibernated = (!switch_to && !related_view && tab->url != kNewTabUrl);
    tab->last_active = std::time(nullptr);

    Tab* raw = tab.get();
    int id = raw->id;
    tabs_.push_back(std::move(tab));

    if (related_view) {
        raw->hibernated = false;
        wake_tab(raw, related_view);
    }

    if (switch_to) {
        activate_tab(id);
    } else {
        rebuild_sidebar_tabs();
        update_memory_hud();
    }
    save_session_now();
    return id;
}

void BrowserWindow::wake_tab(Tab* tab, WebKitWebView* related_view) {
    if (!tab || tab->webview) return;

    // Native New Tab uses 0 bytes of WebKit!
    if (tab->url == kNewTabUrl && !related_view) {
        tab->hibernated = false;
        return;
    }

    ensure_webkit_initialized();

    WebKitWebView* wv = nullptr;
    if (related_view) {
        int src_tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(related_view), "zen-tab-id"));
        Tab* src_tab = find_tab(src_tid);
        tab->process_group_id = (src_tab && src_tab->process_group_id > 0)
                                    ? src_tab->process_group_id
                                    : next_process_group_id_++;
        wv = WEBKIT_WEB_VIEW(g_object_new(
            WEBKIT_TYPE_WEB_VIEW,
            "related-view", related_view,
            "settings", settings_,
            "user-content-manager", content_manager_,
            nullptr));
    } else {
        tab->process_group_id = next_process_group_id_++;
        wv = WEBKIT_WEB_VIEW(g_object_new(
            WEBKIT_TYPE_WEB_VIEW,
            "web-context", web_context_,
            "network-session", network_session_,
            "settings", settings_,
            "user-content-manager", content_manager_,
            nullptr));
    }

    GdkRGBA bg = config_.dark_theme ? GdkRGBA{0.055f, 0.063f, 0.090f, 1.0f}
                                    : GdkRGBA{0.96f, 0.97f, 0.985f, 1.0f};
    webkit_web_view_set_background_color(wv, &bg);
    webkit_web_view_set_zoom_level(wv, tab->zoom_level);
    webkit_web_view_set_is_muted(wv, tab->is_muted ? TRUE : FALSE);

    tab->webview = GTK_WIDGET(wv);
    tab->hibernated = false;
    tab->last_active = std::time(nullptr);

    g_object_set_data(G_OBJECT(wv), "zen-tab-id", GINT_TO_POINTER(tab->id));

    std::string stack_name = "tab-" + std::to_string(tab->id);
    gtk_stack_add_named(GTK_STACK(web_stack_), tab->webview, stack_name.c_str());

    g_signal_connect(wv, "notify::uri", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        const char* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(obj));
        if (uri && uri[0] != '\0' && std::string(uri) != "about:blank") {
            t->url = uri;
        }
        if (tid == self->active_tab_id_) self->sync_toolbar_to_active_tab();
    }), this);

    g_signal_connect(wv, "notify::title", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        const char* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(obj));
        if (title && title[0] != '\0') {
            t->title = title;
            self->schedule_sidebar_rebuild();
            if (tid == self->active_tab_id_) {
                gtk_window_set_title(GTK_WINDOW(self->window_), (t->title + " — ZenLite").c_str());
            }
        }
    }), this);

    g_signal_connect(wv, "notify::estimated-load-progress", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        if (tid != self->active_tab_id_) return;
        double p = webkit_web_view_get_estimated_load_progress(WEBKIT_WEB_VIEW(obj));
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(self->load_progress_bar_), p);
        gtk_widget_set_visible(self->load_progress_bar_, p > 0.0 && p < 1.0);
    }), this);

    g_signal_connect(wv, "notify::is-loading", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        t->is_loading = webkit_web_view_is_loading(WEBKIT_WEB_VIEW(obj));
        if (tid == self->active_tab_id_) self->sync_toolbar_to_active_tab();
    }), this);

    g_signal_connect(wv, "notify::is-playing-audio", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        t->is_playing_audio = webkit_web_view_is_playing_audio(WEBKIT_WEB_VIEW(obj));
        self->schedule_sidebar_rebuild();
    }), this);

    g_signal_connect(wv, "notify::favicon", G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(obj, "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        GdkTexture* tex = webkit_web_view_get_favicon(WEBKIT_WEB_VIEW(obj));
        if (t->favicon) {
            g_object_unref(t->favicon);
            t->favicon = nullptr;
        }
        if (tex) t->favicon = GDK_TEXTURE(g_object_ref(tex));
        self->schedule_sidebar_rebuild();
    }), this);

    g_signal_connect(wv, "load-changed", G_CALLBACK(+[](WebKitWebView* view, WebKitLoadEvent ev, gpointer ud) {
        auto* self = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(view), "zen-tab-id"));
        Tab* t = self->find_tab(tid);
        if (!t) return;
        if (ev == WEBKIT_LOAD_FINISHED) {
            const char* uri = webkit_web_view_get_uri(view);
            const char* title = webkit_web_view_get_title(view);
            if (uri && uri[0] != '\0' && std::string(uri) != kNewTabUrl && std::string(uri) != "about:blank") {
                t->url = uri;
                if (!self->incognito_) {
                    self->storage_.append_history(self->history_, title ? title : uri, uri);
                    self->save_session_now();
                }
            }
            if (tid == self->active_tab_id_) {
                gtk_widget_set_visible(self->load_progress_bar_, FALSE);
                self->sync_toolbar_to_active_tab();
            }
            self->update_memory_hud();
        }
    }), this);

    g_signal_connect(wv, "create", G_CALLBACK(+[](WebKitWebView* view, WebKitNavigationAction* action, gpointer ud) -> GtkWidget* {
        auto* self = static_cast<BrowserWindow*>(ud);
        WebKitURIRequest* req = webkit_navigation_action_get_request(action);
        const char* uri = req ? webkit_uri_request_get_uri(req) : "";
        int new_id = self->create_tab(uri ? uri : kNewTabUrl, true, false, self->active_workspace_id_, view);
        Tab* t = self->find_tab(new_id);
        return t ? t->webview : nullptr;
    }), this);

    g_signal_connect(wv, "enter-fullscreen", G_CALLBACK(+[](WebKitWebView*, gpointer ud) -> gboolean {
        auto* self = static_cast<BrowserWindow*>(ud);
        gtk_widget_set_visible(self->sidebar_box_, FALSE);
        gtk_window_fullscreen(GTK_WINDOW(self->window_));
        return FALSE;
    }), this);

    g_signal_connect(wv, "leave-fullscreen", G_CALLBACK(+[](WebKitWebView*, gpointer ud) -> gboolean {
        auto* self = static_cast<BrowserWindow*>(ud);
        gtk_window_unfullscreen(GTK_WINDOW(self->window_));
        self->apply_layout_mode();
        return FALSE;
    }), this);

    // Site permission prompt (Microphone / Camera / Notifications / Geolocation / Clipboard)
    g_signal_connect(wv, "permission-request",
        G_CALLBACK(+[](WebKitWebView* view, WebKitPermissionRequest* req, gpointer ud) -> gboolean {
            return static_cast<BrowserWindow*>(ud)->handle_permission_request(view, req);
        }), this);

    // Auto-recover from WebProcess crashes or OOM termination (prevents stuck blank viewport)
    g_signal_connect(wv, "web-process-terminated",
        G_CALLBACK(+[](WebKitWebView* view, WebKitWebProcessTerminationReason reason, gpointer ud) {
            if (reason == WEBKIT_WEB_PROCESS_TERMINATED_BY_API) return;
            auto* self = static_cast<BrowserWindow*>(ud);
            int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(view), "zen-tab-id"));
            Tab* t = self->find_tab(tid);
            if (!t) return;
            std::time_t now = std::time(nullptr);
            bool visible = (tid == self->active_tab_id_ || tid == self->split_tab_id_);
            if (visible && (now - t->last_crash_reload >= 10)) {
                t->last_crash_reload = now;
                webkit_web_view_reload(view);
                self->show_toast(reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT
                                     ? "⚠ 网页超出内存限制，已自动恢复加载"
                                     : "⚠ 网页渲染进程异常退出，已自动重新加载");
            } else if (!visible) {
                self->hibernate_tab(tid);
                self->schedule_sidebar_rebuild();
            }
        }), this);

    if (!related_view) {
        if (tab->session_state) {
            // Lossless hibernation wake: restore full Back/Forward navigation history!
            WebKitWebViewSessionState* st = webkit_web_view_session_state_new(tab->session_state);
            g_bytes_unref(tab->session_state);
            tab->session_state = nullptr;
            if (st) {
                webkit_web_view_restore_session_state(wv, st);
                webkit_web_view_session_state_unref(st);
                WebKitBackForwardList* bfl = webkit_web_view_get_back_forward_list(wv);
                WebKitBackForwardListItem* cur = bfl ? webkit_back_forward_list_get_current_item(bfl) : nullptr;
                if (cur) {
                    webkit_web_view_go_to_back_forward_list_item(wv, cur);
                } else {
                    load_url_in_tab(tab, tab->url);
                }
            } else {
                load_url_in_tab(tab, tab->url);
            }
        } else {
            load_url_in_tab(tab, tab->url);
        }
    }
}

void BrowserWindow::activate_tab(int tab_id) {
    Tab* t = find_tab(tab_id);
    if (!t) return;

    // Clicking the right-hand split tab swaps left/right focus without destroying Split View
    if (is_split_active() && tab_id == split_tab_id_) {
        detach_split_webview();
        std::swap(active_tab_id_, split_tab_id_);
        record_mru(active_tab_id_);
        Tab* left = active_tab();
        Tab* right = split_tab();
        if (left && left->webview) {
            std::string stack_name = "tab-" + std::to_string(left->id);
            gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), stack_name.c_str());
        }
        if (right && right->webview) {
            g_object_ref(right->webview);
            if (gtk_widget_get_parent(right->webview) == web_stack_) {
                gtk_stack_remove(GTK_STACK(web_stack_), right->webview);
            }
            gtk_box_append(GTK_BOX(split_right_box_), right->webview);
            g_object_unref(right->webview);
            gtk_widget_set_visible(split_right_box_, TRUE);
        }
        rebuild_sidebar_tabs();
        sync_toolbar_to_active_tab();
        if (left && left->webview) gtk_widget_grab_focus(left->webview);
        return;
    }

    if (!t->pinned && t->workspace_id != active_workspace_id_) {
        if (is_split_active()) close_split_view();
        active_workspace_id_ = t->workspace_id;
        rebuild_workspace_bar();
    }

    active_tab_id_ = tab_id;
    record_mru(tab_id);
    t->last_active = std::time(nullptr);

    if (t->url == kNewTabUrl && !t->webview) {
        if (is_split_active()) close_split_view();
        t->hibernated = false;
        gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), "ntp");
        gtk_widget_set_visible(load_progress_bar_, FALSE);
    } else {
        if (t->hibernated || !t->webview) {
            wake_tab(t);
        }
        if (t->webview) {
            std::string stack_name = "tab-" + std::to_string(t->id);
            gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), stack_name.c_str());
        } else {
            gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), "ntp");
        }
    }

    enforce_awake_tab_budget();
    rebuild_sidebar_tabs();
    sync_toolbar_to_active_tab();
    update_memory_hud();
    save_session_now();

    if (t->url == kNewTabUrl) {
        gtk_widget_grab_focus(ntp_search_entry_);
    } else if (t->webview) {
        gtk_widget_grab_focus(t->webview);
    }
}

bool BrowserWindow::hibernate_tab(int tab_id) {
    Tab* t = find_tab(tab_id);
    if (!t || t->hibernated || !t->webview) return false;
    if (t->id == active_tab_id_ || t->id == split_tab_id_) return false;
    if (t->has_active_download) return false;

    const char* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(t->webview));
    const char* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(t->webview));
    if (uri && uri[0] != '\0' && std::string(uri) != "about:blank") t->url = uri;
    if (title && title[0] != '\0') t->title = title;

    // Serialize Back/Forward history (~1-4 KB) before destroying WebView & WebProcess
    if (t->session_state) {
        g_bytes_unref(t->session_state);
        t->session_state = nullptr;
    }
    WebKitWebViewSessionState* st = webkit_web_view_get_session_state(WEBKIT_WEB_VIEW(t->webview));
    if (st) {
        t->session_state = webkit_web_view_session_state_serialize(st);
        webkit_web_view_session_state_unref(st);
    }

    terminate_webview_safely(t);
    t->hibernated = true;
    t->is_loading = false;
    t->is_playing_audio = false;
    return true;
}

int BrowserWindow::hibernate_inactive_tabs(bool include_other_workspaces) {
    int count = 0;
    for (auto& t : tabs_) {
        if (t->id == active_tab_id_ || t->id == split_tab_id_) continue;
        if (t->hibernated || !t->webview) continue;
        if (!include_other_workspaces && t->workspace_id == active_workspace_id_) continue;
        if (t->is_playing_audio && !t->is_muted) continue;
        if (t->has_active_download) continue;
        if (hibernate_tab(t->id)) count++;
    }
    if (count > 0) {
        trim_heap_memory();
        rebuild_sidebar_tabs();
        update_memory_hud();
    }
    return count;
}

MemoryPolicyConfig BrowserWindow::current_memory_policy_config() const {
    MemoryPolicyConfig cfg = MemoryPolicyConfig::linux_balanced();
    if (config_.memory_profile == MemoryProfile::Extreme) cfg = MemoryPolicyConfig::linux_extreme();
    else if (config_.memory_profile == MemoryProfile::Relaxed) cfg = MemoryPolicyConfig::linux_relaxed();

    if (config_.pss_limit_mb > 0) cfg.browser_budget_mb = static_cast<double>(config_.pss_limit_mb);
    cfg.max_live_tabs = config_.max_awake_tabs;
    cfg.freeze_idle_sec = config_.idle_sleep_seconds;
    cfg.sys_oom_guard = config_.sys_oom_guard;
    return cfg;
}

void BrowserWindow::deep_purge_memory() {
    int slept = hibernate_inactive_tabs(true);

    // Clear WebKit in-memory resource cache if WebKit is active
    if (webkit_initialized_ && network_session_) {
        WebKitWebsiteDataManager* mgr = webkit_network_session_get_website_data_manager(network_session_);
        webkit_website_data_manager_clear(
            mgr,
            WEBKIT_WEBSITE_DATA_MEMORY_CACHE,
            0, nullptr, nullptr, nullptr);
    }

    trim_heap_memory();
    show_toast(slept > 0 ? ("⚡ 已休眠 " + std::to_string(slept) + " 个后台标签并清空内存缓存")
                         : "⚡ 已清空内存缓存并归还系统堆页");

    if (purge_refresh_timer_id_) g_source_remove(purge_refresh_timer_id_);
    purge_refresh_timer_id_ = g_timeout_add(450, +[](gpointer ud) -> gboolean {
        auto* self = static_cast<BrowserWindow*>(ud);
        self->purge_refresh_timer_id_ = 0;
        self->update_memory_hud();
        return G_SOURCE_REMOVE;
    }, this);
}

void BrowserWindow::check_memory_pressure_and_reclaim(const MemorySnapshot& snap) {
    std::time_t now = std::time(nullptr);
    if (now - last_auto_reclaim_ < 20) return;

    std::vector<TabPolicyInput> inputs;
    inputs.reserve(tabs_.size());
    for (const auto& t : tabs_) {
        TabLifecycleState st = TabLifecycleState::Discarded;
        if (t->url == kNewTabUrl && !t->webview) st = TabLifecycleState::Ntp;
        else if (t->webview && !t->hibernated) st = TabLifecycleState::Active;

        bool visible_now = (t->id == active_tab_id_ || t->id == split_tab_id_);
        inputs.push_back({
            t->id, t->workspace_id, st, visible_now, t->pinned,
            t->is_playing_audio, t->is_muted, t->has_active_download, false,
            static_cast<int64_t>(t->last_active), 0, 0.0
        });
    }

    MemoryPolicySnapshot psnap;
    psnap.browser_mb = snap.total_pss_mb();
    psnap.sys_used_percent = snap.sys_used_percent();
    psnap.sys_available_mb = snap.sys_available_mb();
    psnap.now_sec = static_cast<int64_t>(now);

    PolicyDecision dec = evaluate_memory_policy(psnap, inputs, current_memory_policy_config());
    if (dec.actions.empty()) return;

    int slept = 0;
    bool trim_req = false;
    for (const auto& act : dec.actions) {
        // On WebKitGTK, both DiscardTab and idle/pressure FreezeTab hibernate losslessly (with session_state)
        if (act.kind == PolicyActionKind::DiscardTab ||
            (act.kind == PolicyActionKind::FreezeTab && dec.level >= PressureLevel::Moderate)) {
            if (hibernate_tab(act.tab_id)) slept++;
        } else if (act.kind == PolicyActionKind::TrimHostWorkingSet) {
            trim_req = true;
        }
    }

    if (dec.level >= PressureLevel::Moderate && webkit_initialized_ && network_session_) {
        WebKitWebsiteDataManager* mgr = webkit_network_session_get_website_data_manager(network_session_);
        webkit_website_data_manager_clear(mgr, WEBKIT_WEBSITE_DATA_MEMORY_CACHE, 0, nullptr, nullptr, nullptr);
    }

    if (slept > 0 || trim_req) {
        if (dec.level >= PressureLevel::Moderate) last_auto_reclaim_ = now;
        trim_heap_memory();
        if (slept > 0) {
            schedule_sidebar_rebuild();
            if (dec.level >= PressureLevel::Moderate) {
                bool sys_pressure = (snap.sys_total_kb > 0 &&
                                     (snap.sys_used_percent() >= 90.0 || snap.sys_available_mb() < 512.0));
                std::string reason = sys_pressure
                    ? ("🛡 系统内存 " + std::to_string(static_cast<int>(snap.sys_used_percent())) + "% · 自动休眠 ")
                    : "🛡 内存超过预算 · 自动休眠 ";
                show_toast(reason + std::to_string(slept) + " 个后台标签");
            }
        }
    }
}

void BrowserWindow::enforce_awake_tab_budget() {
    if (config_.max_awake_tabs <= 0) return;

    std::vector<TabPolicyInput> inputs;
    inputs.reserve(tabs_.size());
    std::time_t now = std::time(nullptr);
    for (const auto& t : tabs_) {
        TabLifecycleState st = TabLifecycleState::Discarded;
        if (t->url == kNewTabUrl && !t->webview) st = TabLifecycleState::Ntp;
        else if (t->webview && !t->hibernated) st = TabLifecycleState::Active;
        bool visible_now = (t->id == active_tab_id_ || t->id == split_tab_id_);
        inputs.push_back({
            t->id, t->workspace_id, st, visible_now, t->pinned,
            t->is_playing_audio, t->is_muted, t->has_active_download, false,
            static_cast<int64_t>(t->last_active), 0, 0.0
        });
    }

    MemoryPolicySnapshot psnap;
    psnap.now_sec = static_cast<int64_t>(now);
    MemoryPolicyConfig cfg = current_memory_policy_config();
    cfg.freeze_idle_sec = 0; // Budget enforcement only here
    cfg.browser_budget_mb = 0.0;
    cfg.sys_oom_guard = false;

    PolicyDecision dec = evaluate_memory_policy(psnap, inputs, cfg);
    int slept = 0;
    for (const auto& act : dec.actions) {
        if (act.kind == PolicyActionKind::DiscardTab && hibernate_tab(act.tab_id)) slept++;
    }
    if (slept > 0) trim_heap_memory();
}

void BrowserWindow::close_tab(int tab_id) {
    auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const auto& t) { return t->id == tab_id; });
    if (it == tabs_.end()) return;

    if (tab_id == split_tab_id_) {
        detach_split_webview();
        split_tab_id_ = -1;
    }

    Tab* closing = it->get();
    if (closing->url != kNewTabUrl) {
        closed_tabs_.push_back({closing->url, closing->title, closing->workspace_id});
        if (closed_tabs_.size() > 30) closed_tabs_.erase(closed_tabs_.begin());
    }

    if (closing->webview) {
        terminate_webview_safely(closing);
    }
    if (closing->session_state) {
        g_bytes_unref(closing->session_state);
        closing->session_state = nullptr;
    }
    if (closing->favicon) {
        g_object_unref(closing->favicon);
        closing->favicon = nullptr;
    }

    bool was_active = (tab_id == active_tab_id_);
    int idx = static_cast<int>(it - tabs_.begin());
    tabs_.erase(it);
    mru_tab_ids_.erase(std::remove(mru_tab_ids_.begin(), mru_tab_ids_.end(), tab_id), mru_tab_ids_.end());
    trim_heap_memory();

    if (tabs_.empty()) {
        create_tab(kNewTabUrl, true, false, active_workspace_id_);
        return;
    }

    if (was_active) {
        int next_id = -1;
        if (split_tab_id_ >= 0) {
            next_id = split_tab_id_;
            detach_split_webview();
            split_tab_id_ = -1;
        }
        if (next_id < 0) {
            for (int i = std::min(idx, static_cast<int>(tabs_.size()) - 1); i >= 0; --i) {
                if (tabs_[i]->workspace_id == active_workspace_id_ || tabs_[i]->pinned) {
                    next_id = tabs_[i]->id;
                    break;
                }
            }
        }
        if (next_id < 0) next_id = tabs_.front()->id;
        activate_tab(next_id);
    } else {
        rebuild_sidebar_tabs();
        sync_toolbar_to_active_tab();
        update_memory_hud();
        save_session_now();
    }
}

void BrowserWindow::reopen_closed_tab() {
    if (closed_tabs_.empty()) {
        show_toast("没有可恢复的已关闭标签页");
        return;
    }
    ClosedTab ct = closed_tabs_.back();
    closed_tabs_.pop_back();
    create_tab(ct.url, true, false, ct.workspace_id, nullptr, ct.title);
    show_toast("已恢复标签页: " + shorten_label(ct.title, 28));
}

void BrowserWindow::toggle_pin_tab(int tab_id) {
    Tab* t = find_tab(tab_id);
    if (!t) return;
    t->pinned = !t->pinned;
    rebuild_sidebar_tabs();
    save_session_now();
}

void BrowserWindow::move_tab_to_workspace(int tab_id, int workspace_id) {
    Tab* t = find_tab(tab_id);
    if (!t) return;
    t->pinned = false;
    t->workspace_id = workspace_id;
    rebuild_sidebar_tabs();
    save_session_now();
}

void BrowserWindow::switch_workspace(int workspace_id) {
    if (workspace_id == active_workspace_id_) return;
    if (is_split_active()) close_split_view();
    int prev_ws = active_workspace_id_;
    active_workspace_id_ = workspace_id;

    int target_tab_id = -1;
    // Prefer most recently used tab in the target workspace
    for (int mid : mru_tab_ids_) {
        Tab* cand = find_tab(mid);
        if (cand && !cand->pinned && cand->workspace_id == workspace_id) {
            target_tab_id = cand->id;
            break;
        }
    }
    if (target_tab_id < 0) {
        for (auto& t : tabs_) {
            if (!t->pinned && t->workspace_id == workspace_id) {
                target_tab_id = t->id;
                break;
            }
        }
    }
    if (target_tab_id < 0) {
        target_tab_id = create_tab(kNewTabUrl, true, false, workspace_id);
    } else {
        activate_tab(target_tab_id);
    }

    if (config_.workspace_auto_sleep) {
        int slept = 0;
        for (auto& t : tabs_) {
            if (!t->pinned && t->workspace_id == prev_ws && t->id != active_tab_id_) {
                if (hibernate_tab(t->id)) slept++;
            }
        }
        if (slept > 0) {
            trim_heap_memory();
            show_toast("切换工作区 · 自动休眠 " + std::to_string(slept) + " 个后台标签");
        }
    }

    rebuild_workspace_bar();
    rebuild_sidebar_tabs();
    update_memory_hud();
}

void BrowserWindow::switch_mru_tab(bool reverse) {
    if (!reverse) {
        for (int mid : mru_tab_ids_) {
            if (mid != active_tab_id_ && find_tab(mid)) {
                activate_tab(mid);
                return;
            }
        }
    }
    std::vector<int> visible_ids;
    for (auto& t : tabs_) {
        if (t->pinned || t->workspace_id == active_workspace_id_) {
            visible_ids.push_back(t->id);
        }
    }
    if (visible_ids.size() <= 1) return;
    auto it = std::find(visible_ids.begin(), visible_ids.end(), active_tab_id_);
    int cur = (it != visible_ids.end()) ? static_cast<int>(it - visible_ids.begin()) : 0;
    int delta = reverse ? -1 : 1;
    int next = (cur + delta + static_cast<int>(visible_ids.size())) % static_cast<int>(visible_ids.size());
    activate_tab(visible_ids[static_cast<size_t>(next)]);
}

// === Zen Quick Switcher Command Palette (Ctrl+K) ===

void BrowserWindow::toggle_quick_switcher(bool show) {
    if (!quick_card_) return;
    if (show) {
        if (gtk_widget_get_visible(find_bar_)) toggle_find_bar(false);
        if (suggest_popover_) gtk_popover_popdown(GTK_POPOVER(suggest_popover_));
        gtk_editable_set_text(GTK_EDITABLE(quick_entry_), "");
        refresh_quick_switcher_results("");
        gtk_widget_set_visible(quick_card_, TRUE);
        gtk_widget_grab_focus(quick_entry_);
    } else {
        gtk_widget_set_visible(quick_card_, FALSE);
        if (Tab* t = active_tab(); t && t->webview) {
            gtk_widget_grab_focus(t->webview);
        }
    }
}

void BrowserWindow::refresh_quick_switcher_results(const std::string& query) {
    quick_items_.clear();
    quick_selected_ = 0;
    std::string qlow = to_lower_ascii(query);

    auto ws_name = [&](int wid) -> std::string {
        for (const auto& ws : workspaces_) if (ws.id == wid) return ws.name;
        return "工作";
    };

    // 1. Open tabs across ALL workspaces (MRU prioritized)
    std::vector<Tab*> ordered;
    for (int mid : mru_tab_ids_) {
        if (Tab* t = find_tab(mid)) ordered.push_back(t);
    }
    for (const auto& t : tabs_) {
        if (std::find(ordered.begin(), ordered.end(), t.get()) == ordered.end()) {
            ordered.push_back(t.get());
        }
    }

    for (Tab* t : ordered) {
        if (t->url == kNewTabUrl) continue;
        if (!qlow.empty() &&
            to_lower_ascii(t->title).find(qlow) == std::string::npos &&
            to_lower_ascii(t->url).find(qlow) == std::string::npos) {
            continue;
        }
        std::string badge = ws_name(t->workspace_id);
        if (t->id == active_tab_id_) badge += " · 当前";
        else if (t->id == split_tab_id_) badge += " · 分屏";
        else if (t->hibernated) badge += " · 0MB";
        quick_items_.push_back({QuickSwitchEntry::Kind::OpenTab, t->id, t->title, t->url, t->url, badge});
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
        quick_items_.push_back({QuickSwitchEntry::Kind::Bookmark, -1, b.title, b.url, b.url, "★ 书签"});
    }

    // 3. Recent History
    for (const auto& h : history_) {
        if (quick_items_.size() >= 8) break;
        if (!qlow.empty() &&
            to_lower_ascii(h.title).find(qlow) == std::string::npos &&
            to_lower_ascii(h.url).find(qlow) == std::string::npos) {
            continue;
        }
        quick_items_.push_back({QuickSwitchEntry::Kind::History, -1, h.title, h.url, h.url, "🕒 历史"});
    }

    // 4. Direct search / URL open option when query is non-empty
    if (!query.empty()) {
        std::string target = zenlite::resolve_input_to_url(query, config_.search_engine);
        quick_items_.push_back({QuickSwitchEntry::Kind::Navigate, -1,
                                "打开 / 搜索: " + query, target, target, "新标签"});
    }

    render_quick_switcher_rows();
}

void BrowserWindow::render_quick_switcher_rows() {
    if (!quick_list_box_) return;
    GtkWidget* child = gtk_widget_get_first_child(quick_list_box_);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(quick_list_box_), child);
        child = next;
    }

    if (quick_items_.empty()) {
        GtkWidget* empty = gtk_label_new("输入关键词搜标签 / 书签 / 历史，或直接回车搜索网页");
        gtk_widget_add_css_class(empty, "zen-pop-desc");
        gtk_widget_set_halign(empty, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(quick_list_box_), empty);
        return;
    }

    int count = std::min<int>(static_cast<int>(quick_items_.size()), 8);
    for (int i = 0; i < count; ++i) {
        const auto& item = quick_items_[static_cast<size_t>(i)];
        GtkWidget* btn = gtk_button_new();
        gtk_widget_add_css_class(btn, "zen-quick-row");
        if (i == quick_selected_) gtk_widget_add_css_class(btn, "selected");

        GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_hexpand(vbox, TRUE);

        GtkWidget* tlbl = gtk_label_new(shorten_label(item.title, 48).c_str());
        gtk_widget_add_css_class(tlbl, "zen-quick-title");
        gtk_widget_set_halign(tlbl, GTK_ALIGN_START);
        gtk_label_set_ellipsize(GTK_LABEL(tlbl), PANGO_ELLIPSIZE_END);

        GtkWidget* slbl = gtk_label_new(shorten_label(item.subtitle, 62).c_str());
        gtk_widget_add_css_class(slbl, "zen-quick-sub");
        gtk_widget_set_halign(slbl, GTK_ALIGN_START);
        gtk_label_set_ellipsize(GTK_LABEL(slbl), PANGO_ELLIPSIZE_END);

        gtk_box_append(GTK_BOX(vbox), tlbl);
        gtk_box_append(GTK_BOX(vbox), slbl);

        GtkWidget* blbl = gtk_label_new(item.badge.c_str());
        gtk_widget_add_css_class(blbl, "zen-quick-badge");
        gtk_widget_set_valign(blbl, GTK_ALIGN_CENTER);

        gtk_box_append(GTK_BOX(hbox), vbox);
        gtk_box_append(GTK_BOX(hbox), blbl);
        gtk_button_set_child(GTK_BUTTON(btn), hbox);

        g_object_set_data(G_OBJECT(btn), "quick-idx", GINT_TO_POINTER(i));
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "quick-idx"));
            static_cast<BrowserWindow*>(ud)->execute_quick_switcher(idx, false);
        }), this);
        gtk_box_append(GTK_BOX(quick_list_box_), btn);
    }
}

void BrowserWindow::execute_quick_switcher(int index, bool open_in_split) {
    if (index < 0 || index >= static_cast<int>(quick_items_.size())) {
        toggle_quick_switcher(false);
        return;
    }
    QuickSwitchEntry item = quick_items_[static_cast<size_t>(index)];
    toggle_quick_switcher(false);

    if (item.kind == QuickSwitchEntry::Kind::OpenTab && item.tab_id >= 0) {
        if (open_in_split) toggle_split_view(item.tab_id);
        else activate_tab(item.tab_id);
    } else {
        int new_id = create_tab(item.url, !open_in_split, false, active_workspace_id_, nullptr, item.title);
        if (open_in_split) toggle_split_view(new_id);
    }
}

void BrowserWindow::navigate_active(const std::string& raw_input) {
    Tab* t = active_tab();
    if (!t) return;
    std::string url = zenlite::resolve_input_to_url(raw_input, config_.search_engine);

    if (url == kNewTabUrl) {
        // Switching back to native New Tab tears down WebView immediately (0 MB!)
        if (t->webview) {
            terminate_webview_safely(t);
            trim_heap_memory();
        }
        if (t->session_state) {
            g_bytes_unref(t->session_state);
            t->session_state = nullptr;
        }
        t->url = kNewTabUrl;
        t->title = "新标签页";
        gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), "ntp");
        sync_toolbar_to_active_tab();
        rebuild_sidebar_tabs();
        update_memory_hud();
        save_session_now();
        return;
    }

    t->url = url;
    if (!t->webview) {
        wake_tab(t);
        if (t->webview) {
            std::string stack_name = "tab-" + std::to_string(t->id);
            gtk_stack_set_visible_child_name(GTK_STACK(web_stack_), stack_name.c_str());
        }
    } else {
        load_url_in_tab(t, url);
    }
    if (t->webview) gtk_widget_grab_focus(t->webview);
    enforce_awake_tab_budget();
}

void BrowserWindow::load_url_in_tab(Tab* tab, const std::string& url) {
    if (!tab || !tab->webview) return;
    tab->url = url;
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(tab->webview), url.c_str());
    sync_toolbar_to_active_tab();
    rebuild_sidebar_tabs();
}

void BrowserWindow::go_back() {
    Tab* t = active_tab();
    if (t && t->webview && webkit_web_view_can_go_back(WEBKIT_WEB_VIEW(t->webview))) {
        webkit_web_view_go_back(WEBKIT_WEB_VIEW(t->webview));
    }
}

void BrowserWindow::go_forward() {
    Tab* t = active_tab();
    if (t && t->webview && webkit_web_view_can_go_forward(WEBKIT_WEB_VIEW(t->webview))) {
        webkit_web_view_go_forward(WEBKIT_WEB_VIEW(t->webview));
    }
}

void BrowserWindow::reload_or_stop() {
    Tab* t = active_tab();
    if (!t || !t->webview) return;
    if (webkit_web_view_is_loading(WEBKIT_WEB_VIEW(t->webview))) {
        webkit_web_view_stop_loading(WEBKIT_WEB_VIEW(t->webview));
    } else {
        webkit_web_view_reload(WEBKIT_WEB_VIEW(t->webview));
    }
}

// === Password Manager & Autofill Bridge ===

void BrowserWindow::on_pwd_script_message(WebKitUserContentManager*, JSCValue* value, gpointer user_data) {
    if (!value || !jsc_value_is_string(value)) return;
    char* raw = jsc_value_to_string(value);
    if (!raw) return;
    std::string payload(raw);
    g_free(raw);
    static_cast<BrowserWindow*>(user_data)->handle_password_script_message(payload);
}

void BrowserWindow::handle_password_script_message(const std::string& json_payload) {
    if (incognito_) return;
    auto fields = parse_flat_json_object(json_payload);
    auto get_field = [&](const char* k) -> std::string {
        auto it = fields.find(k);
        return (it != fields.end()) ? it->second : "";
    };

    std::string type = get_field("type");
    std::string origin = PasswordVault::normalize_origin(get_field("origin"));
    if (origin.empty() || vault_.is_locked()) return;

    // Verify origin matches the currently active tab to prevent cross-tab spoofing
    Tab* t = active_tab();
    if (!t || !t->webview) return;
    std::string active_origin = PasswordVault::normalize_origin(t->url);
    if (active_origin != origin) return;

    if (type == "need_fill") {
        if (!config_.password_autofill) return;
        auto creds = vault_.find_by_origin(origin);
        if (!creds.empty()) {
            autofill_active_tab(creds.front(), false);
        }
        for (auto& c : creds) {
            if (!c.password.empty()) OPENSSL_cleanse(c.password.data(), c.password.size());
            if (!c.username.empty()) OPENSSL_cleanse(c.username.data(), c.username.size());
        }
        return;
    }

    if (type == "capture") {
        if (vault_.is_never_save(origin)) return;
        std::string username = get_field("username");
        std::string password = get_field("password");
        if (password.empty()) return;

        int status = vault_.check_status(origin, username, password);
        if (status == 0) {
            OPENSSL_cleanse(password.data(), password.size());
            return; // Already saved identically
        }

        if (config_.password_autosave_silent) {
            if (vault_.save_or_update(origin, username, password)) {
                show_toast(status == 2 ? "🔑 已自动加密更新密码" : "🔑 已自动加密保存密码");
                sync_toolbar_to_active_tab();
            } else {
                show_toast("❌ 密码写入失败，请检查磁盘空间或权限");
            }
        } else {
            show_password_prompt(origin, username, password, status == 2);
        }
        OPENSSL_cleanse(password.data(), password.size());
    }
}

void BrowserWindow::autofill_active_tab(const Credential& cred, bool force) {
    Tab* t = active_tab();
    if (!t || !t->webview) return;
    std::string script = "window.__zenliteFill && window.__zenliteFill(" +
                         json_escape(cred.username) + ", " +
                         json_escape(cred.password) + ", " +
                         (force ? "true" : "false") + ");";
    webkit_web_view_evaluate_javascript(
        WEBKIT_WEB_VIEW(t->webview),
        script.c_str(), -1,
        kPwdWorld, nullptr, nullptr, nullptr, nullptr);
    if (!script.empty()) OPENSSL_cleanse(script.data(), script.size());
    show_toast("🔑 已自动填充账号" + (cred.username.empty() ? "" : (": " + shorten_label(cred.username, 22))));
}

void BrowserWindow::show_password_prompt(const std::string& origin, const std::string& username,
                                         const std::string& password, bool is_update) {
    pending_pwd_ = {origin, username, password, is_update};
    gtk_label_set_text(GTK_LABEL(pwd_prompt_title_),
                       is_update ? "🔑 更新已保存的密码？" : "🔑 保存密码到加密保险库？");
    gtk_label_set_text(GTK_LABEL(pwd_prompt_origin_), origin.c_str());
    gtk_editable_set_text(GTK_EDITABLE(pwd_prompt_user_entry_), username.c_str());
    gtk_editable_set_text(GTK_EDITABLE(pwd_prompt_pass_entry_), password.c_str());
    gtk_button_set_label(GTK_BUTTON(pwd_prompt_save_btn_), is_update ? "更新密码" : "保存密码");
    gtk_widget_set_visible(pwd_prompt_card_, TRUE);
}

void BrowserWindow::hide_password_prompt() {
    gtk_widget_set_visible(pwd_prompt_card_, FALSE);
    // Wipe sensitive plaintext from prompt widgets & pending struct
    gtk_editable_set_text(GTK_EDITABLE(pwd_prompt_pass_entry_), "");
    if (!pending_pwd_.password.empty()) {
        OPENSSL_cleanse(pending_pwd_.password.data(), pending_pwd_.password.size());
    }
    pending_pwd_ = {};
}

void BrowserWindow::schedule_clipboard_clear() {
    if (clipboard_clear_timer_id_) g_source_remove(clipboard_clear_timer_id_);
    clipboard_clear_timer_id_ = g_timeout_add_seconds(30, &BrowserWindow::on_clipboard_clear_timeout, this);
}

gboolean BrowserWindow::on_clipboard_clear_timeout(gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    self->clipboard_clear_timer_id_ = 0;
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    if (cb) {
        gdk_clipboard_set_text(cb, "");
    }
    self->show_toast("🔒 已自动清空剪贴板中的密码");
    return G_SOURCE_REMOVE;
}

void BrowserWindow::show_password_manager_popover(GtkWidget* anchor) {
    GtkWidget* pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "zen-popover");
    gtk_widget_set_parent(pop, anchor);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(root, 340, -1);

    GtkWidget* hdr = gtk_label_new("🔑 加密密码保险库 (AES-256-GCM)");
    gtk_widget_add_css_class(hdr, "zen-pop-title");
    gtk_widget_set_halign(hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(root), hdr);

    if (vault_.is_locked()) {
        GtkWidget* lock_desc = gtk_label_new("保险库已由主密码 (PBKDF2-SHA256) 锁定，请输入主密码解锁：");
        gtk_widget_add_css_class(lock_desc, "zen-pop-desc");
        gtk_label_set_wrap(GTK_LABEL(lock_desc), TRUE);
        gtk_widget_set_halign(lock_desc, GTK_ALIGN_START);

        GtkWidget* mp_entry = gtk_password_entry_new();
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(mp_entry), TRUE);
        g_object_set(mp_entry, "placeholder-text", "输入主密码解锁...", nullptr);

        GtkWidget* unlock_btn = gtk_button_new_with_label("🔓 解锁保险库");
        gtk_widget_add_css_class(unlock_btn, "zen-btn-primary");
        g_object_set_data(G_OBJECT(unlock_btn), "mp-entry", mp_entry);

        auto do_unlock = +[](GtkWidget* widget, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            GtkWidget* entry = GTK_IS_EDITABLE(widget)
                                   ? widget
                                   : static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(widget), "mp-entry"));
            const char* raw = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
            std::string mp = raw ? raw : "";
            if (entry) gtk_editable_set_text(GTK_EDITABLE(entry), "");
            bool ok = self->vault_.unlock_with_master_password(mp);
            if (!mp.empty()) OPENSSL_cleanse(mp.data(), mp.size());
            GtkWidget* p = gtk_widget_get_ancestor(widget, GTK_TYPE_POPOVER);
            if (ok) {
                if (p) gtk_popover_popdown(GTK_POPOVER(p));
                self->sync_toolbar_to_active_tab();
                self->show_toast("🔓 密码保险库已解锁");
            } else {
                self->show_toast("❌ 主密码错误，解密校验失败");
            }
        };
        g_signal_connect(unlock_btn, "clicked", G_CALLBACK(do_unlock), this);
        g_signal_connect(mp_entry, "activate", G_CALLBACK(do_unlock), this);

        gtk_box_append(GTK_BOX(root), lock_desc);
        gtk_box_append(GTK_BOX(root), mp_entry);
        gtk_box_append(GTK_BOX(root), unlock_btn);
        gtk_popover_set_child(GTK_POPOVER(pop), root);
        g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
            gtk_widget_unparent(GTK_WIDGET(p));
        }), nullptr);
        gtk_popover_popup(GTK_POPOVER(pop));
        return;
    }

    Tab* cur_tab = active_tab();
    std::string cur_origin = cur_tab ? PasswordVault::normalize_origin(cur_tab->url) : "";

    // Quick toggles
    auto add_sw = [&](const char* label, bool init, std::function<void(bool)> fn) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* l = gtk_label_new(label);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        gtk_widget_set_hexpand(l, TRUE);
        GtkWidget* sw = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(sw), init ? TRUE : FALSE);
        auto* hfn = new std::function<void(bool)>(std::move(fn));
        g_signal_connect_data(sw, "state-set",
            G_CALLBACK(+[](GtkSwitch*, gboolean st, gpointer ud) -> gboolean {
                (*static_cast<std::function<void(bool)>*>(ud))(st != FALSE);
                return FALSE;
            }),
            hfn,
            +[](gpointer ud, GClosure*) { delete static_cast<std::function<void(bool)>*>(ud); },
            G_CONNECT_DEFAULT);
        gtk_box_append(GTK_BOX(row), l);
        gtk_box_append(GTK_BOX(row), sw);
        gtk_box_append(GTK_BOX(root), row);
    };

    add_sw("登录页自动填充密码", config_.password_autofill, [this](bool v) {
        config_.password_autofill = v;
        storage_.save_config(config_);
    });
    add_sw("提交表单静默自动保存（免弹窗）", config_.password_autosave_silent, [this](bool v) {
        config_.password_autosave_silent = v;
        storage_.save_config(config_);
    });

    // Saved credentials list
    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 260);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);

    GtkWidget* list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    const auto& creds = vault_.all();

    if (creds.empty()) {
        GtkWidget* empty = gtk_label_new("暂无已保存的密码。\n在任意网站登录时会自动提示加密保存。");
        gtk_widget_add_css_class(empty, "zen-pop-desc");
        gtk_widget_set_halign(empty, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(list_box), empty);
    } else {
        for (const auto& c : creds) {
            GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_widget_add_css_class(card, "zen-pwd-row");

            GtkWidget* org_lbl = gtk_label_new(c.origin.c_str());
            gtk_widget_add_css_class(org_lbl, "zen-pwd-origin");
            gtk_widget_set_halign(org_lbl, GTK_ALIGN_START);

            GtkWidget* user_lbl = gtk_label_new((c.username.empty() ? "(无用户名)" : c.username).c_str());
            gtk_widget_add_css_class(user_lbl, "zen-pwd-user");
            gtk_widget_set_halign(user_lbl, GTK_ALIGN_START);

            GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);

            if (!cur_origin.empty() && cur_origin == c.origin) {
                GtkWidget* btn_fill = gtk_button_new_with_label("填充");
                gtk_widget_add_css_class(btn_fill, "zen-btn-primary");
                auto* cred_copy = new Credential(c);
                g_object_set_data_full(G_OBJECT(btn_fill), "cred", cred_copy,
                                       +[](gpointer p) {
                                           auto* cr = static_cast<Credential*>(p);
                                           if (!cr->password.empty()) OPENSSL_cleanse(cr->password.data(), cr->password.size());
                                           if (!cr->username.empty()) OPENSSL_cleanse(cr->username.data(), cr->username.size());
                                           delete cr;
                                       });
                g_signal_connect(btn_fill, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                    auto* cr = static_cast<Credential*>(g_object_get_data(G_OBJECT(b), "cred"));
                    GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
                    if (p) gtk_popover_popdown(GTK_POPOVER(p));
                    if (cr) static_cast<BrowserWindow*>(ud)->autofill_active_tab(*cr, true);
                }), this);
                gtk_box_append(GTK_BOX(btn_row), btn_fill);
            }

            GtkWidget* btn_copy = gtk_button_new_with_label("复制密码");
            gtk_widget_add_css_class(btn_copy, "zen-chip");
            auto* pass_copy = new std::string(c.password);
            g_object_set_data_full(G_OBJECT(btn_copy), "pwd", pass_copy,
                                   +[](gpointer p) {
                                       auto* s = static_cast<std::string*>(p);
                                       if (!s->empty()) OPENSSL_cleanse(s->data(), s->size());
                                       delete s;
                                   });
            g_signal_connect(btn_copy, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* self = static_cast<BrowserWindow*>(ud);
                auto* pw = static_cast<std::string*>(g_object_get_data(G_OBJECT(b), "pwd"));
                if (pw) {
                    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
                    gdk_clipboard_set_text(cb, pw->c_str());
                    self->schedule_clipboard_clear();
                    self->show_toast("📋 密码已复制（30秒后自动清空剪贴板）");
                }
            }), this);
            gtk_box_append(GTK_BOX(btn_row), btn_copy);

            GtkWidget* btn_del = gtk_button_new_with_label("删除");
            gtk_widget_add_css_class(btn_del, "zen-chip");
            using CredKey = std::pair<std::string, std::string>;
            auto* del_key = new CredKey(c.origin, c.username);
            g_object_set_data_full(G_OBJECT(btn_del), "delk", del_key,
                                   +[](gpointer p) { delete static_cast<CredKey*>(p); });
            g_signal_connect(btn_del, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* self = static_cast<BrowserWindow*>(ud);
                auto* dk = static_cast<CredKey*>(g_object_get_data(G_OBJECT(b), "delk"));
                GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
                if (p) gtk_popover_popdown(GTK_POPOVER(p));
                if (dk && self->vault_.remove(dk->first, dk->second)) {
                    self->sync_toolbar_to_active_tab();
                    self->show_toast("已删除保存的密码");
                }
            }), this);
            gtk_box_append(GTK_BOX(btn_row), btn_del);

            gtk_box_append(GTK_BOX(card), org_lbl);
            gtk_box_append(GTK_BOX(card), user_lbl);
            gtk_box_append(GTK_BOX(card), btn_row);
            gtk_box_append(GTK_BOX(list_box), card);
        }
    }

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list_box);
    gtk_box_append(GTK_BOX(root), scroll);

    // Quick "Manually Add Password for Current Site" button
    if (!cur_origin.empty()) {
        GtkWidget* btn_add = gtk_button_new_with_label("+ 手动为当前站点添加密码");
        gtk_widget_add_css_class(btn_add, "zen-chip");
        auto* org_copy = new std::string(cur_origin);
        g_object_set_data_full(G_OBJECT(btn_add), "cur-org", org_copy,
                               +[](gpointer p) { delete static_cast<std::string*>(p); });
        g_signal_connect(btn_add, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            auto* org = static_cast<std::string*>(g_object_get_data(G_OBJECT(b), "cur-org"));
            GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
            if (p) gtk_popover_popdown(GTK_POPOVER(p));
            if (org) static_cast<BrowserWindow*>(ud)->show_password_prompt(*org, "", "", false);
        }), this);
        gtk_box_append(GTK_BOX(root), btn_add);
    }

    // Import / Export Chrome / Firefox / Bitwarden CSV
    GtkWidget* io_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_imp_csv = gtk_button_new_with_label("📥 导入 CSV");
    gtk_widget_add_css_class(btn_imp_csv, "zen-chip");
    gtk_widget_set_hexpand(btn_imp_csv, TRUE);
    g_signal_connect(btn_imp_csv, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->prompt_import_passwords();
    }), this);

    GtkWidget* btn_exp_csv = gtk_button_new_with_label("📤 导出 CSV");
    gtk_widget_add_css_class(btn_exp_csv, "zen-chip");
    gtk_widget_set_hexpand(btn_exp_csv, TRUE);
    g_signal_connect(btn_exp_csv, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->prompt_export_passwords();
    }), this);
    gtk_box_append(GTK_BOX(io_row), btn_imp_csv);
    gtk_box_append(GTK_BOX(io_row), btn_exp_csv);
    gtk_box_append(GTK_BOX(root), io_row);

    // Optional Master Password upgrade (replaces plaintext .vault.key with PBKDF2-SHA256)
    if (!vault_.uses_master_password()) {
        GtkWidget* mp_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* mp_set_entry = gtk_password_entry_new();
        gtk_widget_set_hexpand(mp_set_entry, TRUE);
        g_object_set(mp_set_entry, "placeholder-text", "设置主密码 (≥6位)", nullptr);
        GtkWidget* btn_set_mp = gtk_button_new_with_label("启用主密码");
        gtk_widget_add_css_class(btn_set_mp, "zen-chip");
        g_object_set_data(G_OBJECT(btn_set_mp), "mp-set-entry", mp_set_entry);
        g_signal_connect(btn_set_mp, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            auto* entry = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(b), "mp-set-entry"));
            const char* raw = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
            std::string mp = raw ? raw : "";
            if (entry) gtk_editable_set_text(GTK_EDITABLE(entry), "");
            if (mp.size() < 6) {
                if (!mp.empty()) OPENSSL_cleanse(mp.data(), mp.size());
                self->show_toast("主密码至少需要 6 个字符");
                return;
            }
            bool ok = self->vault_.set_master_password(mp);
            OPENSSL_cleanse(mp.data(), mp.size());
            GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
            if (p) gtk_popover_popdown(GTK_POPOVER(p));
            self->show_toast(ok ? "🛡 已启用 PBKDF2 主密码并移除明文 .vault.key"
                                : "启用主密码失败");
        }), this);
        gtk_box_append(GTK_BOX(mp_row), mp_set_entry);
        gtk_box_append(GTK_BOX(mp_row), btn_set_mp);
        gtk_box_append(GTK_BOX(root), mp_row);
    }

    gtk_popover_set_child(GTK_POPOVER(pop), root);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
        gtk_widget_unparent(GTK_WIDGET(p));
    }), nullptr);
    gtk_popover_popup(GTK_POPOVER(pop));
}

// === UI Sync & Sidebar ===

void BrowserWindow::apply_layout_mode() {
    bool unified = (config_.layout_mode == LayoutMode::ZenUnified);
    gtk_widget_set_visible(sidebar_box_, config_.sidebar_visible);
    gtk_widget_set_visible(zen_sidebar_nav_, unified && config_.sidebar_visible);
    gtk_widget_set_visible(top_bar_, !unified || !config_.sidebar_visible);
}

void BrowserWindow::rebuild_workspace_bar() {
    GtkWidget* child = gtk_widget_get_first_child(workspace_box_);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(workspace_box_), child);
        child = next;
    }

    for (const auto& ws : workspaces_) {
        std::string lbl = ws.icon + " " + ws.name;
        GtkWidget* btn = gtk_button_new_with_label(lbl.c_str());
        gtk_widget_add_css_class(btn, "zen-ws-btn");
        if (ws.id == active_workspace_id_) gtk_widget_add_css_class(btn, "active-ws");
        g_object_set_data(G_OBJECT(btn), "ws-id", GINT_TO_POINTER(ws.id));
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            int wid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "ws-id"));
            static_cast<BrowserWindow*>(ud)->switch_workspace(wid);
        }), this);
        gtk_box_append(GTK_BOX(workspace_box_), btn);
    }
}

void BrowserWindow::schedule_sidebar_rebuild() {
    if (sidebar_rebuild_idle_id_ != 0) return;
    sidebar_rebuild_idle_id_ = g_idle_add(&BrowserWindow::on_sidebar_rebuild_idle, this);
}

gboolean BrowserWindow::on_sidebar_rebuild_idle(gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    self->sidebar_rebuild_idle_id_ = 0;
    self->rebuild_sidebar_tabs();
    return G_SOURCE_REMOVE;
}

void BrowserWindow::rebuild_sidebar_tabs() {
    if (sidebar_rebuild_idle_id_ != 0) {
        g_source_remove(sidebar_rebuild_idle_id_);
        sidebar_rebuild_idle_id_ = 0;
    }
    GtkWidget* child = gtk_widget_get_first_child(essentials_grid_);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_grid_remove(GTK_GRID(essentials_grid_), child);
        child = next;
    }

    child = gtk_widget_get_first_child(tabs_list_box_);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(tabs_list_box_), child);
        child = next;
    }

    int pinned_count = 0;

    for (auto& t_ptr : tabs_) {
        Tab* t = t_ptr.get();

        if (t->pinned) {
            GtkWidget* tile = gtk_button_new();
            gtk_widget_add_css_class(tile, "zen-essential-tile");
            if (t->id == active_tab_id_) gtk_widget_add_css_class(tile, "active-tab");
            if (t->hibernated) gtk_widget_add_css_class(tile, "sleeping-tab");

            std::string tip = t->title + (t->hibernated ? "  (☾ 已休眠 · 0 MB)" : "");
            gtk_widget_set_tooltip_text(tile, tip.c_str());

            GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            gtk_widget_set_halign(inner, GTK_ALIGN_CENTER);
            if (t->favicon) {
                GtkWidget* ico = gtk_image_new_from_paintable(GDK_PAINTABLE(t->favicon));
                gtk_image_set_pixel_size(GTK_IMAGE(ico), 16);
                gtk_box_append(GTK_BOX(inner), ico);
            } else {
                GtkWidget* mono = gtk_label_new(extract_host_monogram(t->url, t->title).c_str());
                gtk_box_append(GTK_BOX(inner), mono);
            }
            if (t->hibernated) {
                GtkWidget* sleep_dot = gtk_label_new("☾");
                gtk_widget_add_css_class(sleep_dot, "zen-tab-sleep-badge");
                gtk_box_append(GTK_BOX(inner), sleep_dot);
            }
            gtk_button_set_child(GTK_BUTTON(tile), inner);

            g_object_set_data(G_OBJECT(tile), "zen-tab-id", GINT_TO_POINTER(t->id));
            g_signal_connect(tile, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "zen-tab-id"));
                static_cast<BrowserWindow*>(ud)->activate_tab(tid);
            }), this);

            GtkGesture* rclick = gtk_gesture_click_new();
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rclick), GDK_BUTTON_SECONDARY);
            g_object_set_data(G_OBJECT(rclick), "zen-tab-id", GINT_TO_POINTER(t->id));
            g_signal_connect(rclick, "pressed", G_CALLBACK(+[](GtkGestureClick* g, int, double x, double y, gpointer ud) {
                int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(g), "zen-tab-id"));
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                static_cast<BrowserWindow*>(ud)->show_tab_context_menu(w, tid, x, y);
            }), this);
            gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(rclick));

            gtk_grid_attach(GTK_GRID(essentials_grid_), tile, pinned_count % 3, pinned_count / 3, 1, 1);
            pinned_count++;
            continue;
        }

        if (t->workspace_id != active_workspace_id_) continue;

        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
        gtk_widget_add_css_class(row, "zen-tab-item");
        if (t->id == active_tab_id_) gtk_widget_add_css_class(row, "active-tab");
        else if (is_split_active() && t->id == split_tab_id_) gtk_widget_add_css_class(row, "split-tab");
        if (t->hibernated) gtk_widget_add_css_class(row, "sleeping-tab");

        std::string tip = t->title + "\n" + t->url + (t->hibernated ? "\n☾ 已休眠 (0 MB，点击立即唤醒)" : "");
        gtk_widget_set_tooltip_text(row, tip.c_str());

        if (t->favicon) {
            GtkWidget* ico = gtk_image_new_from_paintable(GDK_PAINTABLE(t->favicon));
            gtk_image_set_pixel_size(GTK_IMAGE(ico), 16);
            gtk_box_append(GTK_BOX(row), ico);
        } else {
            GtkWidget* mono = gtk_label_new(extract_host_monogram(t->url, t->title).c_str());
            gtk_widget_add_css_class(mono, "zen-tab-badge");
            gtk_box_append(GTK_BOX(row), mono);
        }

        GtkWidget* lbl = gtk_label_new(t->title.empty() ? "新标签页" : t->title.c_str());
        gtk_widget_add_css_class(lbl, "zen-tab-title");
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(lbl), TRUE);
        gtk_widget_set_halign(lbl, GTK_ALIGN_START);
        gtk_widget_set_hexpand(lbl, TRUE);
        gtk_box_append(GTK_BOX(row), lbl);

        if (t->is_playing_audio && t->webview) {
            GtkWidget* btn_mute = gtk_button_new_with_label(t->is_muted ? "🔇" : "🔊");
            gtk_widget_add_css_class(btn_mute, "zen-tab-close");
            g_object_set_data(G_OBJECT(btn_mute), "zen-tab-id", GINT_TO_POINTER(t->id));
            g_signal_connect(btn_mute, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* self = static_cast<BrowserWindow*>(ud);
                int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "zen-tab-id"));
                Tab* tab = self->find_tab(tid);
                if (tab && tab->webview) {
                    tab->is_muted = !tab->is_muted;
                    webkit_web_view_set_is_muted(WEBKIT_WEB_VIEW(tab->webview), tab->is_muted ? TRUE : FALSE);
                    self->rebuild_sidebar_tabs();
                }
            }), this);
            gtk_box_append(GTK_BOX(row), btn_mute);
        }

        if (t->hibernated) {
            GtkWidget* moon = gtk_label_new("☾");
            gtk_widget_add_css_class(moon, "zen-tab-sleep-badge");
            gtk_box_append(GTK_BOX(row), moon);
        }

        GtkWidget* btn_close = gtk_button_new_with_label("✕");
        gtk_widget_add_css_class(btn_close, "zen-tab-close");
        g_object_set_data(G_OBJECT(btn_close), "zen-tab-id", GINT_TO_POINTER(t->id));
        g_signal_connect(btn_close, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "zen-tab-id"));
            static_cast<BrowserWindow*>(ud)->close_tab(tid);
        }), this);
        gtk_box_append(GTK_BOX(row), btn_close);

        GtkGesture* click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
        g_object_set_data(G_OBJECT(click), "zen-tab-id", GINT_TO_POINTER(t->id));
        g_signal_connect(click, "pressed", G_CALLBACK(+[](GtkGestureClick* g, int, double x, double y, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(g), "zen-tab-id"));
            guint btn = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
            if (btn == GDK_BUTTON_PRIMARY) self->activate_tab(tid);
            else if (btn == GDK_BUTTON_MIDDLE) self->close_tab(tid);
            else if (btn == GDK_BUTTON_SECONDARY) {
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                self->show_tab_context_menu(w, tid, x, y);
            }
        }), this);
        gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(click));

        gtk_box_append(GTK_BOX(tabs_list_box_), row);
    }

    gtk_widget_set_visible(essentials_label_, pinned_count > 0);
    gtk_widget_set_visible(essentials_grid_, pinned_count > 0);
}

void BrowserWindow::sync_toolbar_to_active_tab() {
    Tab* t = active_tab();
    if (!t) return;

    bool can_back = t->webview && webkit_web_view_can_go_back(WEBKIT_WEB_VIEW(t->webview));
    bool can_fwd = t->webview && webkit_web_view_can_go_forward(WEBKIT_WEB_VIEW(t->webview));

    gtk_widget_set_sensitive(btn_back_top_, can_back);
    gtk_widget_set_sensitive(btn_fwd_top_, can_fwd);
    gtk_widget_set_sensitive(btn_back_zen_, can_back);
    gtk_widget_set_sensitive(btn_fwd_zen_, can_fwd);

    const char* reload_ico = t->is_loading ? "process-stop-symbolic" : "view-refresh-symbolic";
    gtk_button_set_icon_name(GTK_BUTTON(btn_reload_top_), reload_ico);
    gtk_button_set_icon_name(GTK_BUTTON(btn_reload_zen_), reload_ico);

    gtk_widget_remove_css_class(security_icon_top_, "zen-security-secure");
    if (t->url.rfind("https://", 0) == 0) {
        gtk_image_set_from_icon_name(GTK_IMAGE(security_icon_top_), "channel-secure-symbolic");
        gtk_widget_add_css_class(security_icon_top_, "zen-security-secure");
    } else if (t->url == kNewTabUrl) {
        gtk_image_set_from_icon_name(GTK_IMAGE(security_icon_top_), "system-search-symbolic");
    } else {
        gtk_image_set_from_icon_name(GTK_IMAGE(security_icon_top_), "channel-insecure-symbolic");
    }

    std::string display_url = (t->url == kNewTabUrl) ? "" : t->url;
    updating_url_entry_ = true;
    if (!gtk_widget_has_focus(url_entry_top_)) {
        gtk_editable_set_text(GTK_EDITABLE(url_entry_top_), display_url.c_str());
    }
    if (!gtk_widget_has_focus(url_entry_zen_)) {
        gtk_editable_set_text(GTK_EDITABLE(url_entry_zen_), display_url.c_str());
    }
    updating_url_entry_ = false;

    bool bookmarked = storage_.is_bookmarked(bookmarks_, t->url);
    gtk_button_set_icon_name(GTK_BUTTON(btn_bookmark_top_),
                             bookmarked ? "starred-symbolic" : "non-starred-symbolic");

    // Highlight key icon if current site has saved credentials (zero plaintext copy!)
    bool has_saved_pwd = vault_.has_credentials_for_origin(t->url);
    if (has_saved_pwd) {
        gtk_widget_add_css_class(btn_passwords_top_, "pwd-has-creds");
        gtk_widget_add_css_class(btn_passwords_zen_, "pwd-has-creds");
    } else {
        gtk_widget_remove_css_class(btn_passwords_top_, "pwd-has-creds");
        gtk_widget_remove_css_class(btn_passwords_zen_, "pwd-has-creds");
    }

    if (is_split_active()) {
        gtk_widget_add_css_class(btn_split_top_, "active-toggle");
        gtk_widget_add_css_class(btn_split_zen_, "active-toggle");
    } else {
        gtk_widget_remove_css_class(btn_split_top_, "active-toggle");
        gtk_widget_remove_css_class(btn_split_zen_, "active-toggle");
    }

    if (config_.adblock_enabled) gtk_widget_add_css_class(btn_shield_top_, "shield-on");
    else gtk_widget_remove_css_class(btn_shield_top_, "shield-on");

    if (config_.eco_mode) gtk_widget_add_css_class(btn_eco_top_, "eco-on");
    else gtk_widget_remove_css_class(btn_eco_top_, "eco-on");

    std::string prefix = incognito_ ? "[无痕] " : "";
    std::string win_title = prefix + t->title + " — ZenLite";
    if (Tab* st = split_tab()) {
        win_title = prefix + shorten_label(t->title, 26) + " | " + shorten_label(st->title, 26) + " — ZenLite";
    }
    gtk_window_set_title(GTK_WINDOW(window_), win_title.c_str());
}

void BrowserWindow::update_ntp_clock() {
    if (!ntp_clock_label_) return;
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_r(&now, &tm_now);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    gtk_label_set_text(GTK_LABEL(ntp_clock_label_), buf);
}

void BrowserWindow::update_memory_hud() {
    if (mem_sampling_in_flight_) return;
    mem_sampling_in_flight_ = true;

    // Sample /proc/<pid>/smaps_rollup & /proc/meminfo off the GTK UI thread to prevent mmap_lock stalls
    GTask* task = g_task_new(nullptr, cancellable_, &BrowserWindow::on_mem_sample_ready,
                             new AsyncCallbackGuard{alive_, this});
    g_task_run_in_thread(task, +[](GTask* t, gpointer, gpointer, GCancellable*) {
        auto* snap = new MemorySnapshot(sample_memory_usage());
        g_task_return_pointer(t, snap, +[](gpointer p) { delete static_cast<MemorySnapshot*>(p); });
    });
    g_object_unref(task);
}

void BrowserWindow::on_mem_sample_ready(GObject*, GAsyncResult* res, gpointer user_data) {
    std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(user_data));
    GError* err = nullptr;
    auto* snap = static_cast<MemorySnapshot*>(g_task_propagate_pointer(G_TASK(res), &err));
    if (err) {
        g_error_free(err);
        if (*guard->alive) guard->self->mem_sampling_in_flight_ = false;
        return;
    }
    if (!*guard->alive) {
        delete snap;
        return;
    }
    auto* self = guard->self;
    self->mem_sampling_in_flight_ = false;
    if (snap) {
        self->apply_memory_snapshot(*snap);
        delete snap;
    }
}

void BrowserWindow::apply_memory_snapshot(const MemorySnapshot& snap) {
    double pss_mb = snap.total_pss_mb();
    std::string fmt = format_memory_mb(pss_mb);

    int awake_web_count = 0;
    int sleep_count = 0;
    for (const auto& t : tabs_) {
        if (t->webview) awake_web_count++;
        else if (t->hibernated) sleep_count++;
    }

    gtk_button_set_label(GTK_BUTTON(btn_ram_pill_top_), ("⚡ " + fmt).c_str());
    gtk_label_set_text(GTK_LABEL(mem_value_label_), ("⚡ " + fmt + " PSS").c_str());

    std::ostringstream sub;
    sub << awake_web_count << " 活跃网页 · " << sleep_count << " 休眠 (0 MB)";
    if (snap.sys_total_kb > 0) {
        sub << " · 系统 " << static_cast<int>(snap.sys_used_percent()) << "%";
    }
    gtk_label_set_text(GTK_LABEL(mem_sub_label_), sub.str().c_str());

    if (ntp_mem_hint_) {
        std::ostringstream hint;
        hint << "⚡ 当前总占用 " << fmt << " PSS · 已保存 " << vault_.all().size()
             << " 组加密密码 · Ctrl+Shift+S 深度释放";
        gtk_label_set_text(GTK_LABEL(ntp_mem_hint_), hint.str().c_str());
    }

    std::ostringstream tip;
    tip << "真实物理内存占用 (Linux PSS)\n"
        << "• 浏览器主界面: " << format_memory_mb(snap.ui_pss_mb()) << "\n"
        << "• WebKit 子进程 (" << snap.child_process_count << "): " << format_memory_mb(snap.web_pss_mb()) << "\n"
        << "• 总计 PSS: " << fmt << "  (RSS: " << format_memory_mb(snap.total_rss_mb()) << ")\n";
    if (snap.sys_total_kb > 0) {
        tip << "• 系统内存: 已用 " << static_cast<int>(snap.sys_used_percent())
            << "% (可用 " << format_memory_mb(snap.sys_available_mb())
            << " / " << format_memory_mb(snap.sys_total_mb()) << ")\n";
    }
    tip << "点击按钮立即休眠后台标签并清理内存缓存";
    gtk_widget_set_tooltip_text(btn_ram_pill_top_, tip.str().c_str());
    gtk_widget_set_tooltip_text(mem_value_label_, tip.str().c_str());

    double budget_mb = (config_.pss_limit_mb > 0) ? static_cast<double>(config_.pss_limit_mb) : 450.0;
    double frac = std::clamp(pss_mb / (budget_mb * 1.25), 0.03, 1.0);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(mem_progress_bar_), frac);
    gtk_widget_remove_css_class(mem_progress_bar_, "mem-warn");
    gtk_widget_remove_css_class(mem_progress_bar_, "mem-high");
    if (pss_mb > budget_mb || snap.sys_used_percent() >= 88.0) {
        gtk_widget_add_css_class(mem_progress_bar_, "mem-high");
    } else if (pss_mb > budget_mb * 0.7) {
        gtk_widget_add_css_class(mem_progress_bar_, "mem-warn");
    }

    check_memory_pressure_and_reclaim(snap);
}

void BrowserWindow::show_toast(const std::string& msg) {
    gtk_label_set_text(GTK_LABEL(toast_label_), msg.c_str());
    gtk_widget_set_visible(toast_label_, TRUE);
    if (toast_timer_id_) g_source_remove(toast_timer_id_);
    toast_timer_id_ = g_timeout_add(2600, &BrowserWindow::on_toast_timeout, this);
}

gboolean BrowserWindow::on_toast_timeout(gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    gtk_widget_set_visible(self->toast_label_, FALSE);
    self->toast_timer_id_ = 0;
    return G_SOURCE_REMOVE;
}

gboolean BrowserWindow::on_mem_timer(gpointer user_data) {
    static_cast<BrowserWindow*>(user_data)->update_memory_hud();
    return G_SOURCE_CONTINUE;
}

gboolean BrowserWindow::on_clock_timer(gpointer user_data) {
    static_cast<BrowserWindow*>(user_data)->update_ntp_clock();
    return G_SOURCE_CONTINUE;
}

gboolean BrowserWindow::on_idle_sleep_timer(gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    if (self->config_.idle_sleep_seconds <= 0) return G_SOURCE_CONTINUE;

    std::time_t now = std::time(nullptr);
    std::vector<TabPolicyInput> inputs;
    inputs.reserve(self->tabs_.size());
    for (const auto& t : self->tabs_) {
        TabLifecycleState st = TabLifecycleState::Discarded;
        if (t->url == kNewTabUrl && !t->webview) st = TabLifecycleState::Ntp;
        else if (t->webview && !t->hibernated) st = TabLifecycleState::Active;
        bool visible_now = (t->id == self->active_tab_id_ || t->id == self->split_tab_id_);
        inputs.push_back({
            t->id, t->workspace_id, st, visible_now, t->pinned,
            t->is_playing_audio, t->is_muted, t->has_active_download, false,
            static_cast<int64_t>(t->last_active), 0, 0.0
        });
    }

    MemoryPolicySnapshot psnap;
    psnap.now_sec = static_cast<int64_t>(now);
    MemoryPolicyConfig cfg = self->current_memory_policy_config();
    cfg.browser_budget_mb = 0.0;
    cfg.sys_oom_guard = false;
    cfg.max_live_tabs = 0;

    PolicyDecision dec = evaluate_memory_policy(psnap, inputs, cfg);
    int slept = 0;
    for (const auto& act : dec.actions) {
        if ((act.kind == PolicyActionKind::FreezeTab || act.kind == PolicyActionKind::DiscardTab) &&
            self->hibernate_tab(act.tab_id)) {
            slept++;
        }
    }
    if (slept > 0) {
        trim_heap_memory();
        self->rebuild_sidebar_tabs();
        self->update_memory_hud();
    }
    return G_SOURCE_CONTINUE;
}

void BrowserWindow::show_tab_context_menu(GtkWidget* anchor, int tab_id, double x, double y) {
    Tab* t = find_tab(tab_id);
    if (!t) return;

    GtkWidget* pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "zen-popover");
    gtk_widget_set_parent(pop, anchor);
    GdkRectangle rect{static_cast<int>(x), static_cast<int>(y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    auto add_item = [&](const std::string& label, std::function<void()> fn) {
        GtkWidget* btn = gtk_button_new_with_label(label.c_str());
        gtk_widget_add_css_class(btn, "zen-suggest-row");
        gtk_widget_set_halign(btn, GTK_ALIGN_FILL);
        auto* heap_fn = new std::function<void()>(std::move(fn));
        g_signal_connect_data(btn, "clicked",
            G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* f = static_cast<std::function<void()>*>(ud);
                GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
                if (p) gtk_popover_popdown(GTK_POPOVER(p));
                (*f)();
            }),
            heap_fn,
            +[](gpointer ud, GClosure*) { delete static_cast<std::function<void()>*>(ud); },
            G_CONNECT_DEFAULT);
        gtk_box_append(GTK_BOX(box), btn);
    };

    if (t->url != kNewTabUrl && t->id != active_tab_id_) {
        add_item(t->id == split_tab_id_ ? "◫  退出此标签的分屏" : "◫  分屏并排查看 (与当前页同屏)",
                 [this, tab_id]() {
                     if (tab_id == split_tab_id_) close_split_view();
                     else toggle_split_view(tab_id);
                 });
    }

    if (!t->hibernated && t->webview && t->id != active_tab_id_ && t->id != split_tab_id_) {
        add_item("☾  立即休眠 (释放内存)", [this, tab_id]() {
            if (hibernate_tab(tab_id)) {
                trim_heap_memory();
                rebuild_sidebar_tabs();
                update_memory_hud();
                show_toast("☾ 标签已休眠，Web 进程已释放");
            }
        });
    } else if (t->hibernated) {
        add_item("☀  唤醒此标签", [this, tab_id]() { activate_tab(tab_id); });
    }

    add_item(t->pinned ? "📌 取消固定 (移出 Essentials)" : "📌 固定到 Essentials", [this, tab_id]() {
        toggle_pin_tab(tab_id);
    });

    add_item("⧉  复制标签页", [this, tab_id]() {
        if (Tab* src = find_tab(tab_id)) {
            create_tab(src->url, true, false, src->workspace_id);
        }
    });

    for (const auto& ws : workspaces_) {
        if (ws.id != t->workspace_id) {
            add_item("→  移动到 " + ws.icon + " " + ws.name, [this, tab_id, wid = ws.id]() {
                move_tab_to_workspace(tab_id, wid);
            });
        }
    }

    add_item("✕  关闭标签页", [this, tab_id]() { close_tab(tab_id); });

    gtk_popover_set_child(GTK_POPOVER(pop), box);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
        gtk_widget_unparent(GTK_WIDGET(p));
    }), nullptr);
    gtk_popover_popup(GTK_POPOVER(pop));
}

void BrowserWindow::show_settings_popover(GtkWidget* anchor) {
    GtkWidget* pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "zen-popover");
    gtk_widget_set_parent(pop, anchor);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_set_size_request(root, 326, -1);

    auto add_title = [&](const char* txt) {
        GtkWidget* l = gtk_label_new(txt);
        gtk_widget_add_css_class(l, "zen-pop-title");
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(root), l);
    };

    auto add_chip_row = [&](const std::vector<std::pair<std::string, bool>>& items,
                            std::function<void(int)> on_pick) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            GtkWidget* b = gtk_button_new_with_label(items[i].first.c_str());
            gtk_widget_add_css_class(b, "zen-chip");
            if (items[i].second) gtk_widget_add_css_class(b, "selected");
            gtk_widget_set_hexpand(b, TRUE);

            auto* fn = new std::function<void()>([on_pick, i]() { on_pick(i); });
            g_signal_connect_data(b, "clicked",
                G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
                    auto* f = static_cast<std::function<void()>*>(ud);
                    GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(btn), GTK_TYPE_POPOVER);
                    if (p) gtk_popover_popdown(GTK_POPOVER(p));
                    (*f)();
                }),
                fn,
                +[](gpointer ud, GClosure*) { delete static_cast<std::function<void()>*>(ud); },
                G_CONNECT_DEFAULT);
            gtk_box_append(GTK_BOX(row), b);
        }
        gtk_box_append(GTK_BOX(root), row);
    };

    auto add_toggle = [&](const char* label, bool initial, std::function<void(bool)> on_toggle) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* lbl = gtk_label_new(label);
        gtk_widget_set_halign(lbl, GTK_ALIGN_START);
        gtk_widget_set_hexpand(lbl, TRUE);
        GtkWidget* sw = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(sw), initial ? TRUE : FALSE);

        auto* fn = new std::function<void(bool)>(std::move(on_toggle));
        g_signal_connect_data(sw, "state-set",
            G_CALLBACK(+[](GtkSwitch*, gboolean state, gpointer ud) -> gboolean {
                (*static_cast<std::function<void(bool)>*>(ud))(state != FALSE);
                return FALSE;
            }),
            fn,
            +[](gpointer ud, GClosure*) { delete static_cast<std::function<void(bool)>*>(ud); },
            G_CONNECT_DEFAULT);

        gtk_box_append(GTK_BOX(row), lbl);
        gtk_box_append(GTK_BOX(row), sw);
        gtk_box_append(GTK_BOX(root), row);
    };

    add_title("⚡ 内存优化策略");
    add_chip_row({
        {"极致 (≤280M)", config_.memory_profile == MemoryProfile::Extreme},
        {"均衡 (≤520M)", config_.memory_profile == MemoryProfile::Balanced},
        {"流畅 (≤900M)", config_.memory_profile == MemoryProfile::Relaxed}
    }, [this](int idx) {
        config_.memory_profile = static_cast<MemoryProfile>(idx);
        apply_memory_profile();
        show_toast("已切换内存策略");
    });

    add_title("☾ 后台标签自动休眠");
    add_chip_row({
        {"1分钟", config_.idle_sleep_seconds == 60},
        {"2分钟", config_.idle_sleep_seconds == 120 || config_.idle_sleep_seconds == 180},
        {"5分钟", config_.idle_sleep_seconds == 300 || config_.idle_sleep_seconds == 600},
        {"关闭", config_.idle_sleep_seconds == 0}
    }, [this](int idx) {
        const int secs[] = {60, 120, 300, 0};
        config_.idle_sleep_seconds = secs[idx];
        storage_.save_config(config_);
        show_toast("自动休眠时间已更新");
    });

    add_title("🎨 界面风格 (Zen / Chrome)");
    add_chip_row({
        {"Chrome+Zen 混合", config_.layout_mode == LayoutMode::Hybrid},
        {"纯 Zen 单侧边栏", config_.layout_mode == LayoutMode::ZenUnified}
    }, [this](int idx) {
        config_.layout_mode = (idx == 1) ? LayoutMode::ZenUnified : LayoutMode::Hybrid;
        if (config_.layout_mode == LayoutMode::ZenUnified) config_.sidebar_visible = true;
        storage_.save_config(config_);
        apply_layout_mode();
        sync_toolbar_to_active_tab();
    });

    add_chip_row({
        {"靛蓝", config_.accent == "indigo"},
        {"珊瑚红", config_.accent == "coral"},
        {"翡翠绿", config_.accent == "emerald"},
        {"晴空蓝", config_.accent == "sky"}
    }, [this](int idx) {
        const char* names[] = {"indigo", "coral", "emerald", "sky"};
        config_.accent = names[idx];
        storage_.save_config(config_);
        apply_theme_css();
    });

    add_title("🔍 默认搜索引擎");
    add_chip_row({
        {"DuckDuckGo", config_.search_engine == "duckduckgo"},
        {"Google", config_.search_engine == "google"},
        {"Bing", config_.search_engine == "bing"},
        {"百度", config_.search_engine == "baidu"}
    }, [this](int idx) {
        const char* engines[] = {"duckduckgo", "google", "bing", "baidu"};
        config_.search_engine = engines[idx];
        storage_.save_config(config_);
    });

    add_toggle("深色模式 (Zen Obsidian)", config_.dark_theme, [this](bool v) {
        config_.dark_theme = v;
        storage_.save_config(config_);
        apply_theme_css();
    });
    add_toggle("重启自动恢复标签页 (后台0MB休眠)", config_.restore_session, [this](bool v) {
        config_.restore_session = v;
        storage_.save_config(config_);
    });
    add_toggle("自动填充已保存密码", config_.password_autofill, [this](bool v) {
        config_.password_autofill = v;
        storage_.save_config(config_);
    });
    add_toggle("广告与追踪器拦截", config_.adblock_enabled, [this](bool v) {
        config_.adblock_enabled = v;
        storage_.save_config(config_);
        apply_webkit_settings();
        sync_toolbar_to_active_tab();
    });
    add_toggle("Eco 模式 (禁 WebGL & 第三方字体)", config_.eco_mode, [this](bool v) {
        config_.eco_mode = v;
        storage_.save_config(config_);
        apply_webkit_settings();
        sync_toolbar_to_active_tab();
    });
    add_toggle("无图极速模式 (极限省内存)", config_.block_images, [this](bool v) {
        config_.block_images = v;
        storage_.save_config(config_);
        apply_webkit_settings();
        show_toast(v ? "已开启无图极速模式（刷新生效）" : "已恢复图片加载");
    });
    add_toggle("切换工作区自动休眠旧标签", config_.workspace_auto_sleep, [this](bool v) {
        config_.workspace_auto_sleep = v;
        storage_.save_config(config_);
    });
    add_toggle("系统高内存自动保护 (RAM≥88% 休眠)", config_.sys_oom_guard, [this](bool v) {
        config_.sys_oom_guard = v;
        storage_.save_config(config_);
    });

    GtkWidget* win_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_new_win = gtk_button_new_with_label("🗔 新建窗口 (Ctrl+N)");
    gtk_widget_add_css_class(btn_new_win, "zen-chip");
    gtk_widget_set_hexpand(btn_new_win, TRUE);
    g_signal_connect(btn_new_win, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->launch_new_window(false);
    }), this);

    GtkWidget* btn_inc_win = gtk_button_new_with_label("🕵 无痕 (Ctrl+Shift+N)");
    gtk_widget_add_css_class(btn_inc_win, "zen-chip");
    gtk_widget_set_hexpand(btn_inc_win, TRUE);
    g_signal_connect(btn_inc_win, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->launch_new_window(true);
    }), this);
    gtk_box_append(GTK_BOX(win_row), btn_new_win);
    gtk_box_append(GTK_BOX(win_row), btn_inc_win);
    gtk_box_append(GTK_BOX(root), win_row);

    // UserScripts (~/.config/zenlite/userscripts/*.js)
    std::string us_title = "🧩 UserScripts (" + std::to_string(userscripts_.size()) + " 个已加载)";
    add_title(us_title.c_str());
    GtkWidget* us_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_us_reload = gtk_button_new_with_label("🔄 重载脚本");
    gtk_widget_add_css_class(btn_us_reload, "zen-chip");
    gtk_widget_set_hexpand(btn_us_reload, TRUE);
    g_signal_connect(btn_us_reload, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->reload_userscripts(true);
    }), this);

    GtkWidget* btn_us_dir = gtk_button_new_with_label("📂 打开目录");
    gtk_widget_add_css_class(btn_us_dir, "zen-chip");
    gtk_widget_set_hexpand(btn_us_dir, TRUE);
    g_signal_connect(btn_us_dir, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->open_userscripts_folder();
    }), this);
    gtk_box_append(GTK_BOX(us_row), btn_us_reload);
    gtk_box_append(GTK_BOX(us_row), btn_us_dir);
    gtk_box_append(GTK_BOX(root), us_row);

    GtkWidget* btn_dl_open = gtk_button_new_with_label("📂 打开下载目录 ~/Downloads (Ctrl+J)");
    gtk_widget_add_css_class(btn_dl_open, "zen-chip");
    g_signal_connect(btn_dl_open, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->open_downloads_folder();
    }), this);
    gtk_box_append(GTK_BOX(root), btn_dl_open);

    GtkWidget* btn_clear = gtk_button_new_with_label("🧹 清理磁盘缓存与浏览历史");
    gtk_widget_add_css_class(btn_clear, "zen-chip");
    g_signal_connect_swapped(btn_clear, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        if (self->webkit_initialized_ && self->network_session_) {
            WebKitWebsiteDataManager* mgr = webkit_network_session_get_website_data_manager(self->network_session_);
            webkit_website_data_manager_clear(
                mgr,
                static_cast<WebKitWebsiteDataTypes>(WEBKIT_WEBSITE_DATA_DISK_CACHE | WEBKIT_WEBSITE_DATA_MEMORY_CACHE),
                0, nullptr, nullptr, nullptr);
        }
        self->storage_.clear_history(self->history_);
        trim_heap_memory();
        self->show_toast("🧹 已清理缓存与历史记录");
    }), this);
    gtk_box_append(GTK_BOX(root), btn_clear);

    gtk_popover_set_child(GTK_POPOVER(pop), root);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
        gtk_widget_unparent(GTK_WIDGET(p));
    }), nullptr);
    gtk_popover_popup(GTK_POPOVER(pop));
}

void BrowserWindow::show_bookmarks_popover(GtkWidget* anchor) {
    GtkWidget* pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "zen-popover");
    gtk_widget_set_parent(pop, anchor);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_size_request(root, 310, -1);

    GtkWidget* hdr = gtk_label_new("★ 书签收藏");
    gtk_widget_add_css_class(hdr, "zen-pop-title");
    gtk_widget_set_halign(hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(root), hdr);

    if (bookmarks_.empty()) {
        GtkWidget* empty = gtk_label_new("暂无书签，按 Ctrl+D 收藏当前页面");
        gtk_widget_add_css_class(empty, "zen-pop-desc");
        gtk_box_append(GTK_BOX(root), empty);
    } else {
        for (const auto& b : bookmarks_) {
            GtkWidget* btn = gtk_button_new_with_label(shorten_label(b.title + " — " + b.url, 40).c_str());
            gtk_widget_add_css_class(btn, "zen-suggest-row");
            auto* url_copy = new std::string(b.url);
            g_object_set_data_full(G_OBJECT(btn), "bm-url", url_copy, +[](gpointer p) {
                delete static_cast<std::string*>(p);
            });
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
                auto* self = static_cast<BrowserWindow*>(ud);
                auto* u = static_cast<std::string*>(g_object_get_data(G_OBJECT(bt), "bm-url"));
                GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
                if (p) gtk_popover_popdown(GTK_POPOVER(p));
                if (u) self->navigate_active(*u);
            }), this);
            gtk_box_append(GTK_BOX(root), btn);
        }
    }

    if (!history_.empty()) {
        GtkWidget* hhdr = gtk_label_new("🕒 最近访问");
        gtk_widget_add_css_class(hhdr, "zen-pop-title");
        gtk_widget_set_halign(hhdr, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(root), hhdr);

        size_t lim = std::min<size_t>(history_.size(), 6);
        for (size_t i = 0; i < lim; ++i) {
            const auto& h = history_[i];
            GtkWidget* btn = gtk_button_new_with_label(shorten_label(h.title, 38).c_str());
            gtk_widget_add_css_class(btn, "zen-suggest-row");
            auto* url_copy = new std::string(h.url);
            g_object_set_data_full(G_OBJECT(btn), "hist-url", url_copy, +[](gpointer p) {
                delete static_cast<std::string*>(p);
            });
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
                auto* self = static_cast<BrowserWindow*>(ud);
                auto* u = static_cast<std::string*>(g_object_get_data(G_OBJECT(bt), "hist-url"));
                GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
                if (p) gtk_popover_popdown(GTK_POPOVER(p));
                if (u) self->navigate_active(*u);
            }), this);
            gtk_box_append(GTK_BOX(root), btn);
        }
    }

    GtkWidget* bm_io_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_bm_imp = gtk_button_new_with_label("📥 导入 HTML");
    gtk_widget_add_css_class(btn_bm_imp, "zen-chip");
    gtk_widget_set_hexpand(btn_bm_imp, TRUE);
    g_signal_connect(btn_bm_imp, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->prompt_import_bookmarks();
    }), this);

    GtkWidget* btn_bm_exp = gtk_button_new_with_label("📤 导出 HTML");
    gtk_widget_add_css_class(btn_bm_exp, "zen-chip");
    gtk_widget_set_hexpand(btn_bm_exp, TRUE);
    g_signal_connect(btn_bm_exp, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->prompt_export_bookmarks();
    }), this);
    gtk_box_append(GTK_BOX(bm_io_row), btn_bm_imp);
    gtk_box_append(GTK_BOX(bm_io_row), btn_bm_exp);
    gtk_box_append(GTK_BOX(root), bm_io_row);

    gtk_popover_set_child(GTK_POPOVER(pop), root);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
        gtk_widget_unparent(GTK_WIDGET(p));
    }), nullptr);
    gtk_popover_popup(GTK_POPOVER(pop));
}

void BrowserWindow::update_suggestions(GtkWidget* anchor_entry, const std::string& query) {
    if (!suggest_popover_ || (anchor_entry != url_entry_top_ && anchor_entry != url_entry_zen_)) return;
    if (query.size() < 2 || !gtk_widget_has_focus(anchor_entry)) {
        gtk_popover_popdown(GTK_POPOVER(suggest_popover_));
        return;
    }

    if (gtk_widget_get_parent(suggest_popover_) != anchor_entry) {
        gtk_popover_popdown(GTK_POPOVER(suggest_popover_));
        gtk_widget_unparent(suggest_popover_);
        gtk_widget_set_parent(suggest_popover_, anchor_entry);
        gtk_widget_set_size_request(suggest_box_, (anchor_entry == url_entry_zen_) ? 228 : 440, -1);
    }

    std::string qlow = to_lower_ascii(query);
    std::vector<std::pair<std::string, std::string>> matches;

    for (const auto& b : bookmarks_) {
        if (to_lower_ascii(b.title).find(qlow) != std::string::npos ||
            to_lower_ascii(b.url).find(qlow) != std::string::npos) {
            matches.push_back({"★ " + b.title, b.url});
            if (matches.size() >= 6) break;
        }
    }
    if (matches.size() < 6) {
        for (const auto& h : history_) {
            if (to_lower_ascii(h.title).find(qlow) != std::string::npos ||
                to_lower_ascii(h.url).find(qlow) != std::string::npos) {
                matches.push_back({"🕒 " + h.title, h.url});
                if (matches.size() >= 6) break;
            }
        }
    }

    if (matches.empty()) {
        gtk_popover_popdown(GTK_POPOVER(suggest_popover_));
        return;
    }

    GtkWidget* c = gtk_widget_get_first_child(suggest_box_);
    while (c) {
        GtkWidget* next = gtk_widget_get_next_sibling(c);
        gtk_box_remove(GTK_BOX(suggest_box_), c);
        c = next;
    }

    for (const auto& m : matches) {
        GtkWidget* btn = gtk_button_new_with_label(shorten_label(m.first + "  (" + m.second + ")", 58).c_str());
        gtk_widget_add_css_class(btn, "zen-suggest-row");
        auto* url_copy = new std::string(m.second);
        g_object_set_data_full(G_OBJECT(btn), "sug-url", url_copy, +[](gpointer p) {
            delete static_cast<std::string*>(p);
        });
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
            auto* self = static_cast<BrowserWindow*>(ud);
            auto* u = static_cast<std::string*>(g_object_get_data(G_OBJECT(bt), "sug-url"));
            gtk_popover_popdown(GTK_POPOVER(self->suggest_popover_));
            if (u) self->navigate_active(*u);
        }), this);
        gtk_box_append(GTK_BOX(suggest_box_), btn);
    }

    gtk_popover_popup(GTK_POPOVER(suggest_popover_));
}

void BrowserWindow::toggle_bookmark_current() {
    Tab* t = active_tab();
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
    sync_toolbar_to_active_tab();
}

void BrowserWindow::toggle_find_bar(bool show) {
    if (show && quick_card_ && gtk_widget_get_visible(quick_card_)) {
        toggle_quick_switcher(false);
    }
    gtk_widget_set_visible(find_bar_, show);
    if (show) {
        gtk_widget_grab_focus(find_entry_);
        gtk_editable_select_region(GTK_EDITABLE(find_entry_), 0, -1);
    } else {
        Tab* t = active_tab();
        if (t && t->webview) {
            webkit_find_controller_search_finish(webkit_web_view_get_find_controller(WEBKIT_WEB_VIEW(t->webview)));
            gtk_widget_grab_focus(t->webview);
        }
    }
}

void BrowserWindow::toggle_devtools() {
    Tab* t = active_tab();
    if (!t || !t->webview) return;
    WebKitWebInspector* inspector = webkit_web_view_get_inspector(WEBKIT_WEB_VIEW(t->webview));
    webkit_web_inspector_show(inspector);
}

void BrowserWindow::adjust_zoom(double delta, bool reset) {
    Tab* t = active_tab();
    if (!t || !t->webview) return;
    t->zoom_level = reset ? 1.0 : std::clamp(t->zoom_level + delta, 0.5, 2.5);
    webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(t->webview), t->zoom_level);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "页面缩放: %.0f%%", t->zoom_level * 100.0);
    show_toast(buf);
}

void BrowserWindow::on_download_started(WebKitNetworkSession*, WebKitDownload* download, gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    int dl_tab_id = -1;
    if (WebKitWebView* view = webkit_download_get_web_view(download)) {
        dl_tab_id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(view), "zen-tab-id"));
        if (Tab* t = self->find_tab(dl_tab_id)) {
            t->has_active_download = true;
        }
    }
    int dl_id = self->next_download_id_++;
    g_object_set_data(G_OBJECT(download), "zen-dl-tab-id", GINT_TO_POINTER(dl_tab_id));
    g_object_set_data(G_OBJECT(download), "zen-dl-id", GINT_TO_POINTER(dl_id));

    WebKitURIRequest* req = webkit_download_get_request(download);
    const char* uri = req ? webkit_uri_request_get_uri(req) : "";
    DownloadRecord rec;
    rec.id = dl_id;
    rec.filename = "下载中...";
    rec.url = uri ? uri : "";
    rec.started_at = std::time(nullptr);
    self->downloads_.insert(self->downloads_.begin(), std::move(rec));
    if (self->downloads_.size() > 50) self->downloads_.resize(50);

    g_signal_connect(download, "decide-destination",
                     G_CALLBACK(&BrowserWindow::on_download_decide_destination), user_data);
    g_signal_connect(download, "failed", G_CALLBACK(+[](WebKitDownload* d, GError*, gpointer ud) {
        auto* s = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "zen-dl-tab-id"));
        if (Tab* t = s->find_tab(tid)) t->has_active_download = false;
        int did = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "zen-dl-id"));
        for (auto& r : s->downloads_) {
            if (r.id == did) { r.failed = true; break; }
        }
        s->show_toast("⚠ 下载失败或已取消");
    }), user_data);
    g_signal_connect(download, "finished", G_CALLBACK(+[](WebKitDownload* d, gpointer ud) {
        auto* s = static_cast<BrowserWindow*>(ud);
        int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "zen-dl-tab-id"));
        if (Tab* t = s->find_tab(tid)) t->has_active_download = false;
        int did = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "zen-dl-id"));
        const char* dest = webkit_download_get_destination(d);
        std::string name = dest ? fs::path(dest).filename().string() : "文件";
        for (auto& r : s->downloads_) {
            if (r.id == did) {
                r.finished = true;
                if (dest) {
                    r.dest_path = dest;
                    r.filename = name;
                }
                break;
            }
        }
        s->show_toast("✓ 下载完成: " + name);
    }), user_data);
}

gboolean BrowserWindow::on_download_decide_destination(WebKitDownload* download,
                                                       const gchar* suggested,
                                                       gpointer user_data) {
    auto* self = static_cast<BrowserWindow*>(user_data);
    const char* home = std::getenv("HOME");
    fs::path dl_dir = (home ? fs::path(home) : fs::path("/tmp")) / "Downloads";
    std::error_code ec;
    fs::create_directories(dl_dir, ec);

    std::string fname = sanitize_download_filename(suggested ? suggested : "");
    fs::path dest = dl_dir / fname;
    int suffix = 1;
    while (fs::exists(dest)) {
        dest = dl_dir / (fs::path(fname).stem().string() + "_" + std::to_string(suffix++) + fs::path(fname).extension().string());
    }

    int did = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(download), "zen-dl-id"));
    for (auto& r : self->downloads_) {
        if (r.id == did) {
            r.filename = dest.filename().string();
            r.dest_path = dest.string();
            break;
        }
    }

    webkit_download_set_destination(download, dest.string().c_str());
    self->show_toast("↓ 开始下载: " + dest.filename().string() + " → ~/Downloads");
    return TRUE;
}

void BrowserWindow::show_downloads_popover(GtkWidget* anchor) {
    if (!anchor) return;
    GtkWidget* pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "zen-popover");
    gtk_widget_set_parent(pop, anchor);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(root, 320, -1);

    GtkWidget* hdr = gtk_label_new("📥 最近下载");
    gtk_widget_add_css_class(hdr, "zen-pop-title");
    gtk_widget_set_halign(hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(root), hdr);

    if (downloads_.empty()) {
        GtkWidget* empty = gtk_label_new("本次会话暂无下载记录。\n文件默认保存至 ~/Downloads。");
        gtk_widget_add_css_class(empty, "zen-pop-desc");
        gtk_widget_set_halign(empty, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(root), empty);
    } else {
        size_t lim = std::min<size_t>(downloads_.size(), 10);
        for (size_t i = 0; i < lim; ++i) {
            const auto& d = downloads_[i];
            GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_widget_add_css_class(row, "zen-dl-row");

            GtkWidget* info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
            gtk_widget_set_hexpand(info, TRUE);
            GtkWidget* name_lbl = gtk_label_new(shorten_label(d.filename, 30).c_str());
            gtk_widget_add_css_class(name_lbl, "zen-pwd-origin");
            gtk_widget_set_halign(name_lbl, GTK_ALIGN_START);

            std::string status = d.failed ? "❌ 失败" : (d.finished ? "✓ 已完成" : "↓ 下载中...");
            GtkWidget* st_lbl = gtk_label_new(status.c_str());
            gtk_widget_add_css_class(st_lbl, "zen-dl-status");
            gtk_widget_set_halign(st_lbl, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(info), name_lbl);
            gtk_box_append(GTK_BOX(info), st_lbl);
            gtk_box_append(GTK_BOX(row), info);

            if (d.finished && !d.dest_path.empty()) {
                GtkWidget* btn_open = gtk_button_new_with_label("打开");
                gtk_widget_add_css_class(btn_open, "zen-chip");
                auto* path_copy = new std::string(d.dest_path);
                g_object_set_data_full(G_OBJECT(btn_open), "dl-path", path_copy,
                                       +[](gpointer p) { delete static_cast<std::string*>(p); });
                auto on_open_dl = +[](GtkButton* bt, gpointer) {
                    auto* p = static_cast<std::string*>(g_object_get_data(G_OBJECT(bt), "dl-path"));
                    GtkWidget* pop_w = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
                    if (pop_w) gtk_popover_popdown(GTK_POPOVER(pop_w));
                    if (p && !p->empty()) {
                        char* argv[] = {const_cast<char*>("xdg-open"), const_cast<char*>(p->c_str()), nullptr};
                        g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr);
                    }
                };
                g_signal_connect(btn_open, "clicked", G_CALLBACK(on_open_dl), nullptr);
                gtk_box_append(GTK_BOX(row), btn_open);
            }
            gtk_box_append(GTK_BOX(root), row);
        }
    }

    GtkWidget* foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btn_dir = gtk_button_new_with_label("📂 打开下载目录");
    gtk_widget_add_css_class(btn_dir, "zen-chip");
    gtk_widget_set_hexpand(btn_dir, TRUE);
    g_signal_connect(btn_dir, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
        GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
        if (p) gtk_popover_popdown(GTK_POPOVER(p));
        static_cast<BrowserWindow*>(ud)->open_downloads_folder();
    }), this);
    gtk_box_append(GTK_BOX(foot), btn_dir);

    if (!downloads_.empty()) {
        GtkWidget* btn_clr = gtk_button_new_with_label("清空列表");
        gtk_widget_add_css_class(btn_clr, "zen-chip");
        g_signal_connect(btn_clr, "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer ud) {
            GtkWidget* p = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER);
            if (p) gtk_popover_popdown(GTK_POPOVER(p));
            static_cast<BrowserWindow*>(ud)->downloads_.clear();
        }), this);
        gtk_box_append(GTK_BOX(foot), btn_clr);
    }
    gtk_box_append(GTK_BOX(root), foot);

    gtk_popover_set_child(GTK_POPOVER(pop), root);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
        gtk_widget_unparent(GTK_WIDGET(p));
    }), nullptr);
    gtk_popover_popup(GTK_POPOVER(pop));
}

// === Standardized Bookmarks HTML & Passwords CSV Import / Export ===

void BrowserWindow::prompt_import_bookmarks() {
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "导入书签 (Chrome / Firefox / Edge HTML)");
    gtk_file_dialog_open(
        dlg, GTK_WINDOW(window_), cancellable_,
        +[](GObject* src, GAsyncResult* res, gpointer ud) {
            std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(ud));
            GError* err = nullptr;
            GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, &err);
            if (err) { g_error_free(err); return; }
            if (!file) return;
            char* path = g_file_get_path(file);
            g_object_unref(file);
            if (!path) return;
            std::string fpath(path);
            g_free(path);
            if (!*guard->alive) return;

            std::ifstream in(fpath, std::ios::binary);
            if (!in.is_open()) {
                guard->self->show_toast("❌ 无法读取书签文件");
                return;
            }
            std::string html((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto imported = import_bookmarks_netscape_html(html);
            int added = 0;
            for (const auto& b : imported) {
                if (!guard->self->storage_.is_bookmarked(guard->self->bookmarks_, b.url)) {
                    guard->self->bookmarks_.push_back(b);
                    added++;
                }
            }
            if (added > 0) {
                guard->self->storage_.save_bookmarks(guard->self->bookmarks_);
                guard->self->sync_toolbar_to_active_tab();
            }
            guard->self->show_toast("★ 已导入 " + std::to_string(added) + " 条新书签（共解析 " +
                                    std::to_string(imported.size()) + " 条）");
        },
        new AsyncCallbackGuard{alive_, this});
    g_object_unref(dlg);
}

void BrowserWindow::prompt_export_bookmarks() {
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "导出书签为标准 HTML");
    gtk_file_dialog_set_initial_name(dlg, "zenlite_bookmarks.html");
    gtk_file_dialog_save(
        dlg, GTK_WINDOW(window_), cancellable_,
        +[](GObject* src, GAsyncResult* res, gpointer ud) {
            std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(ud));
            GError* err = nullptr;
            GFile* file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, &err);
            if (err) { g_error_free(err); return; }
            if (!file) return;
            char* path = g_file_get_path(file);
            g_object_unref(file);
            if (!path) return;
            std::string fpath(path);
            g_free(path);
            if (!*guard->alive) return;

            std::string html = export_bookmarks_netscape_html(guard->self->bookmarks_);
            std::ofstream out(fpath, std::ios::binary | std::ios::trunc);
            if (out.is_open()) {
                out.write(html.data(), static_cast<std::streamsize>(html.size()));
                out.close();
                guard->self->show_toast("📤 已导出 " + std::to_string(guard->self->bookmarks_.size()) + " 条书签");
            } else {
                guard->self->show_toast("❌ 导出书签写入失败");
            }
        },
        new AsyncCallbackGuard{alive_, this});
    g_object_unref(dlg);
}

void BrowserWindow::prompt_import_passwords() {
    if (vault_.is_locked()) {
        show_toast("🔒 请先解锁密码保险库再导入 CSV");
        return;
    }
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "导入密码 (Chrome / Edge / Firefox / Bitwarden CSV)");
    gtk_file_dialog_open(
        dlg, GTK_WINDOW(window_), cancellable_,
        +[](GObject* src, GAsyncResult* res, gpointer ud) {
            std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(ud));
            GError* err = nullptr;
            GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, &err);
            if (err) { g_error_free(err); return; }
            if (!file) return;
            char* path = g_file_get_path(file);
            g_object_unref(file);
            if (!path) return;
            std::string fpath(path);
            g_free(path);
            if (!*guard->alive || guard->self->vault_.is_locked()) return;

            std::ifstream in(fpath, std::ios::binary);
            if (!in.is_open()) {
                guard->self->show_toast("❌ 无法读取 CSV 文件");
                return;
            }
            std::string csv((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto imported = import_passwords_csv(csv);
            if (!csv.empty()) OPENSSL_cleanse(csv.data(), csv.size());

            int saved = 0;
            for (auto& c : imported) {
                if (guard->self->vault_.save_or_update(c.origin, c.username, c.password)) {
                    saved++;
                }
                if (!c.password.empty()) OPENSSL_cleanse(c.password.data(), c.password.size());
                if (!c.username.empty()) OPENSSL_cleanse(c.username.data(), c.username.size());
            }
            guard->self->sync_toolbar_to_active_tab();
            guard->self->show_toast("🔑 已加密导入 " + std::to_string(saved) + " 组密码");
        },
        new AsyncCallbackGuard{alive_, this});
    g_object_unref(dlg);
}

void BrowserWindow::prompt_export_passwords() {
    if (vault_.is_locked()) {
        show_toast("🔒 请先解锁密码保险库再导出 CSV");
        return;
    }
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "导出密码为明文 CSV（仅限迁移，请妥善保管）");
    gtk_file_dialog_set_initial_name(dlg, "zenlite_passwords.csv");
    gtk_file_dialog_save(
        dlg, GTK_WINDOW(window_), cancellable_,
        +[](GObject* src, GAsyncResult* res, gpointer ud) {
            std::unique_ptr<AsyncCallbackGuard> guard(static_cast<AsyncCallbackGuard*>(ud));
            GError* err = nullptr;
            GFile* file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, &err);
            if (err) { g_error_free(err); return; }
            if (!file) return;
            char* path = g_file_get_path(file);
            g_object_unref(file);
            if (!path) return;
            std::string fpath(path);
            g_free(path);
            if (!*guard->alive || guard->self->vault_.is_locked()) return;

            std::vector<PortableCredential> creds;
            creds.reserve(guard->self->vault_.all().size());
            for (const auto& c : guard->self->vault_.all()) {
                creds.push_back({c.origin, c.username, c.password});
            }
            std::string csv = export_passwords_csv(creds);
            for (auto& c : creds) {
                if (!c.password.empty()) OPENSSL_cleanse(c.password.data(), c.password.size());
            }

            // Write with strict 0600 permissions so other users cannot read plaintext CSV
            int fd = open(fpath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            bool ok = false;
            if (fd >= 0) {
                fchmod(fd, 0600);
                ssize_t w = write(fd, csv.data(), csv.size());
                ok = (w == static_cast<ssize_t>(csv.size()));
                fsync(fd);
                close(fd);
            }
            if (!csv.empty()) OPENSSL_cleanse(csv.data(), csv.size());
            guard->self->show_toast(ok ? ("📤 已导出 " + std::to_string(creds.size()) + " 组密码 (权限 0600)")
                                       : "❌ 导出密码 CSV 失败");
        },
        new AsyncCallbackGuard{alive_, this});
    g_object_unref(dlg);
}

} // namespace zenlite
