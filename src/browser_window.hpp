#pragma once

#include "memory_monitor.hpp"
#include "memory_policy.hpp"
#include "password_vault.hpp"
#include "storage.hpp"
#include "userscript.hpp"

#include <ctime>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <vector>
#include <webkit/webkit.h>

namespace zenlite {

struct Workspace {
    int id = 0;
    std::string name;
    std::string icon;
};

struct Tab {
    int id = 0;
    int workspace_id = 0;
    int process_group_id = 0; // Tracks shared WebProcess across related-view popups
    std::string url;
    std::string title;
    bool pinned = false;
    bool hibernated = false;
    bool is_loading = false;
    bool is_playing_audio = false;
    bool is_muted = false;
    bool has_active_download = false;
    double zoom_level = 1.0;
    std::time_t last_active = 0;
    std::time_t last_crash_reload = 0;

    GtkWidget* webview = nullptr;       // nullptr when hibernated OR native New Tab (0 bytes WebKit RAM!)
    GdkTexture* favicon = nullptr;
    GBytes* session_state = nullptr;    // Serialized WebKit Back/Forward history (~1-4 KB) kept across hibernation
};

struct ClosedTab {
    std::string url;
    std::string title;
    int workspace_id = 0;
};

struct PendingPasswordPrompt {
    std::string origin;
    std::string username;
    std::string password;
    bool is_update = false;
};

struct QuickSwitchEntry {
    enum class Kind { OpenTab, Bookmark, History, Navigate };
    Kind kind = Kind::OpenTab;
    int tab_id = -1;
    std::string title;
    std::string subtitle;
    std::string url;
    std::string badge;
};

struct DownloadRecord {
    int id = 0;
    std::string filename;
    std::string dest_path;
    std::string url;
    bool finished = false;
    bool failed = false;
    std::time_t started_at = 0;
};

class BrowserWindow {
public:
    BrowserWindow(GtkApplication* app, const std::string& initial_url = "", bool incognito = false);
    ~BrowserWindow();

    void present();
    void open_url_in_new_tab(const std::string& url, bool switch_to = true);

private:
    // Lifetime guard for async GLib/WebKit callbacks (prevents Use-After-Free on window close)
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    GCancellable* cancellable_ = nullptr;

    // Core GTK/WebKit objects (WebKit is lazily initialized only on first real web URL!)
    GtkApplication* app_ = nullptr;
    GtkWidget* window_ = nullptr;
    GtkCssProvider* css_provider_ = nullptr;

    bool webkit_initialized_ = false;
    WebKitWebContext* web_context_ = nullptr;
    WebKitNetworkSession* network_session_ = nullptr;
    WebKitSettings* settings_ = nullptr;
    WebKitUserContentManager* content_manager_ = nullptr;
    WebKitUserContentFilterStore* filter_store_ = nullptr;
    WebKitUserContentFilter* adblock_filter_ = nullptr;
    WebKitUserContentFilter* custom_adblock_filter_ = nullptr;
    WebKitUserContentFilter* eco_filter_ = nullptr;

    // Layout widgets
    GtkWidget* root_box_ = nullptr;
    GtkWidget* top_bar_ = nullptr;
    GtkWidget* body_box_ = nullptr;
    GtkWidget* sidebar_box_ = nullptr;
    GtkWidget* zen_sidebar_nav_ = nullptr;
    GtkWidget* viewport_overlay_ = nullptr;
    GtkWidget* viewport_frame_ = nullptr;
    GtkWidget* split_paned_ = nullptr;
    GtkWidget* web_stack_ = nullptr;
    GtkWidget* split_right_box_ = nullptr;

    // Native GTK4 Zero-WebKit New Tab Page
    GtkWidget* ntp_view_ = nullptr;
    GtkWidget* ntp_clock_label_ = nullptr;
    GtkWidget* ntp_search_entry_ = nullptr;
    GtkWidget* ntp_mem_hint_ = nullptr;

    // Top bar controls (Hybrid mode)
    GtkWidget* btn_sidebar_top_ = nullptr;
    GtkWidget* btn_back_top_ = nullptr;
    GtkWidget* btn_fwd_top_ = nullptr;
    GtkWidget* btn_reload_top_ = nullptr;
    GtkWidget* security_icon_top_ = nullptr;
    GtkWidget* url_entry_top_ = nullptr;
    GtkWidget* btn_bookmark_top_ = nullptr;
    GtkWidget* btn_ram_pill_top_ = nullptr;
    GtkWidget* btn_split_top_ = nullptr;
    GtkWidget* btn_downloads_top_ = nullptr;
    GtkWidget* btn_passwords_top_ = nullptr;
    GtkWidget* btn_shield_top_ = nullptr;
    GtkWidget* btn_eco_top_ = nullptr;
    GtkWidget* btn_bookmarks_menu_top_ = nullptr;
    GtkWidget* btn_settings_top_ = nullptr;
    GtkWidget* load_progress_bar_ = nullptr;

    // Sidebar unified nav controls (ZenUnified mode)
    GtkWidget* btn_back_zen_ = nullptr;
    GtkWidget* btn_fwd_zen_ = nullptr;
    GtkWidget* btn_reload_zen_ = nullptr;
    GtkWidget* btn_split_zen_ = nullptr;
    GtkWidget* url_entry_zen_ = nullptr;
    GtkWidget* btn_passwords_zen_ = nullptr;
    GtkWidget* btn_settings_zen_ = nullptr;

    // Sidebar tab & workspace containers
    GtkWidget* essentials_label_ = nullptr;
    GtkWidget* essentials_grid_ = nullptr;
    GtkWidget* tabs_list_box_ = nullptr;
    GtkWidget* workspace_box_ = nullptr;

    // Memory HUD widgets
    GtkWidget* mem_value_label_ = nullptr;
    GtkWidget* mem_sub_label_ = nullptr;
    GtkWidget* mem_progress_bar_ = nullptr;

    // Floating overlays
    GtkWidget* find_bar_ = nullptr;
    GtkWidget* find_entry_ = nullptr;
    GtkWidget* quick_card_ = nullptr;
    GtkWidget* quick_entry_ = nullptr;
    GtkWidget* quick_list_box_ = nullptr;
    std::vector<QuickSwitchEntry> quick_items_;
    int quick_selected_ = 0;
    GtkWidget* toast_label_ = nullptr;
    guint toast_timer_id_ = 0;

    // Floating Save/Update Password Prompt Card
    GtkWidget* pwd_prompt_card_ = nullptr;
    GtkWidget* pwd_prompt_title_ = nullptr;
    GtkWidget* pwd_prompt_origin_ = nullptr;
    GtkWidget* pwd_prompt_user_entry_ = nullptr;
    GtkWidget* pwd_prompt_pass_entry_ = nullptr;
    GtkWidget* pwd_prompt_save_btn_ = nullptr;
    PendingPasswordPrompt pending_pwd_;

    // Floating Site Permission Request Card (Mic / Camera / Notification / Geo / Clipboard)
    GtkWidget* perm_card_ = nullptr;
    GtkWidget* perm_title_ = nullptr;
    GtkWidget* perm_desc_ = nullptr;
    WebKitPermissionRequest* pending_perm_request_ = nullptr;

    // Autocomplete popover
    GtkWidget* suggest_popover_ = nullptr;
    GtkWidget* suggest_box_ = nullptr;
    bool updating_url_entry_ = false;

    // State & Persistence
    bool incognito_ = false;
    Storage storage_;
    PasswordVault vault_;
    BrowserConfig config_;
    std::vector<Bookmark> bookmarks_;
    std::vector<HistoryEntry> history_;
    std::vector<Workspace> workspaces_;
    std::vector<std::unique_ptr<Tab>> tabs_;
    std::vector<ClosedTab> closed_tabs_;
    std::vector<int> mru_tab_ids_;
    std::vector<UserScriptMeta> userscripts_;
    std::vector<DownloadRecord> downloads_;

    int next_tab_id_ = 1;
    int next_process_group_id_ = 1;
    int next_download_id_ = 1;
    int active_tab_id_ = -1;
    int split_tab_id_ = -1;
    int active_workspace_id_ = 0;

    guint mem_timer_id_ = 0;
    guint idle_sleep_timer_id_ = 0;
    guint clock_timer_id_ = 0;
    guint purge_refresh_timer_id_ = 0;
    guint clipboard_clear_timer_id_ = 0;
    guint sidebar_rebuild_idle_id_ = 0;
    bool mem_sampling_in_flight_ = false;
    std::time_t last_auto_reclaim_ = 0;

    // Initialization
    void ensure_webkit_initialized();
    void init_content_filters();
    void apply_memory_profile();
    void apply_webkit_settings();
    void apply_theme_css();
    void build_ui();
    void build_native_newtab_view();
    void build_password_prompt_card();
    void build_permission_prompt_card();
    void build_quick_switcher_card();
    void setup_url_entry_ux(GtkWidget* entry);
    void setup_shortcuts();
    void restore_or_seed_tabs(const std::string& initial_url);
    void save_session_now();

    // UserScripts, Permissions, Downloads & Import/Export
    void install_all_user_scripts();
    int reload_userscripts(bool notify = true);
    void open_userscripts_folder();
    void open_downloads_folder();
    void show_downloads_popover(GtkWidget* anchor);
    gboolean handle_permission_request(WebKitWebView* view, WebKitPermissionRequest* req);
    void resolve_pending_permission(bool allow);
    void prompt_import_bookmarks();
    void prompt_export_bookmarks();
    void prompt_import_passwords();
    void prompt_export_passwords();

    // Tab management, Split View & hibernation
    Tab* find_tab(int tab_id);
    Tab* active_tab();
    Tab* split_tab();
    bool is_split_active() const { return split_tab_id_ >= 0 && split_tab_id_ != active_tab_id_; }
    void record_mru(int tab_id);
    void detach_split_webview();
    void toggle_split_view(int target_tab_id = -1);
    void close_split_view();
    void launch_new_window(bool incognito = false);
    int count_awake_in_process_group(int group_id, int exclude_tab_id = -1) const;
    void terminate_webview_safely(Tab* tab);
    int create_tab(const std::string& url, bool switch_to = true, bool pinned = false,
                   int workspace_id = -1, WebKitWebView* related_view = nullptr,
                   const std::string& title_override = "");
    void activate_tab(int tab_id);
    void wake_tab(Tab* tab, WebKitWebView* related_view = nullptr);
    bool hibernate_tab(int tab_id);
    int hibernate_inactive_tabs(bool include_other_workspaces = true);
    void deep_purge_memory();
    MemoryPolicyConfig current_memory_policy_config() const;
    void enforce_awake_tab_budget();
    void check_memory_pressure_and_reclaim(const MemorySnapshot& snap);
    void close_tab(int tab_id);
    void reopen_closed_tab();
    void toggle_pin_tab(int tab_id);
    void move_tab_to_workspace(int tab_id, int workspace_id);
    void switch_workspace(int workspace_id);
    void switch_mru_tab(bool reverse = false);

    // Quick Switcher (Ctrl+K)
    void toggle_quick_switcher(bool show);
    void refresh_quick_switcher_results(const std::string& query);
    void render_quick_switcher_rows();
    void execute_quick_switcher(int index, bool open_in_split);

    // Navigation & URL handling
    void navigate_active(const std::string& raw_input);
    void load_url_in_tab(Tab* tab, const std::string& url);
    void go_back();
    void go_forward();
    void reload_or_stop();

    // Password Manager & Autofill
    void handle_password_script_message(const std::string& json_payload);
    void autofill_active_tab(const Credential& cred, bool force);
    void show_password_prompt(const std::string& origin, const std::string& username,
                              const std::string& password, bool is_update);
    void hide_password_prompt();
    void schedule_clipboard_clear();
    void show_password_manager_popover(GtkWidget* anchor);

    // UI sync
    void apply_layout_mode();
    void schedule_sidebar_rebuild();
    void rebuild_sidebar_tabs();
    void rebuild_workspace_bar();
    void sync_toolbar_to_active_tab();
    void update_memory_hud();
    void apply_memory_snapshot(const MemorySnapshot& snap);
    void update_ntp_clock();
    void show_toast(const std::string& msg);
    void show_tab_context_menu(GtkWidget* anchor, int tab_id, double x, double y);
    void show_settings_popover(GtkWidget* anchor);
    void show_bookmarks_popover(GtkWidget* anchor);
    void update_suggestions(GtkWidget* anchor_entry, const std::string& query);
    void toggle_bookmark_current();
    void toggle_find_bar(bool show);
    void toggle_devtools();
    void adjust_zoom(double delta, bool reset = false);

    // Static GTK/WebKit callbacks
    static gboolean on_mem_timer(gpointer user_data);
    static void on_mem_sample_ready(GObject* source, GAsyncResult* res, gpointer user_data);
    static gboolean on_idle_sleep_timer(gpointer user_data);
    static gboolean on_clock_timer(gpointer user_data);
    static gboolean on_toast_timeout(gpointer user_data);
    static gboolean on_clipboard_clear_timeout(gpointer user_data);
    static gboolean on_sidebar_rebuild_idle(gpointer user_data);
    static gboolean on_key_pressed(GtkEventControllerKey* ctrl, guint keyval, guint keycode,
                                   GdkModifierType state, gpointer user_data);
    static void on_download_started(WebKitNetworkSession* session, WebKitDownload* download, gpointer user_data);
    static gboolean on_download_decide_destination(WebKitDownload* download, const gchar* suggested, gpointer user_data);
    static void on_adblock_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data);
    static void on_custom_adblock_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data);
    static void on_eco_filter_saved(GObject* source, GAsyncResult* res, gpointer user_data);
    static void on_pwd_script_message(WebKitUserContentManager* mgr, JSCValue* value, gpointer user_data);
};

} // namespace zenlite
