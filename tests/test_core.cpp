#ifdef NDEBUG
#undef NDEBUG
#endif

#include "../core/import_export.hpp"
#include "../core/memory_policy.hpp"
#include "../core/storage.hpp"
#include "../core/tab_model.hpp"
#include "../core/userscript.hpp"
#include "../core/utils.hpp"

#ifndef _WIN32
#include "../src/password_vault.hpp"
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

int current_pid() {
#ifdef _WIN32
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(getpid());
#endif
}

void test_json_parser() {
    auto m1 = zenlite::parse_flat_json_object(
        R"({"type":"capture","origin":"https://example.com","username":"alice","password":"s3\"cr\\et\n"})");
    assert(m1["type"] == "capture");
    assert(m1["origin"] == "https://example.com");
    assert(m1["username"] == "alice");
    assert(m1["password"] == "s3\"cr\\et\n");

    auto m2 = zenlite::parse_flat_json_object(
        R"({"type":"capture","username":"bob\",\"password\":\"fake","password":"real_password","origin":"https://a.com"})");
    assert(m2["username"] == "bob\",\"password\":\"fake");
    assert(m2["password"] == "real_password");
    assert(m2["origin"] == "https://a.com");

    auto m3 = zenlite::parse_flat_json_object(
        R"({"flag":true,"count":42,"nested":{"password":"nope"},"user":"\u4e2d\u6587"})");
    assert(m3.find("password") == m3.end());
    assert(m3["user"] == "中文");

    std::cout << "[PASS] test_json_parser\n";
}

void test_download_filename_sanitizer() {
    assert(zenlite::sanitize_download_filename("../../.bashrc") == "bashrc");
    assert(zenlite::sanitize_download_filename("/etc/passwd") == "passwd");
    assert(zenlite::sanitize_download_filename("C:\\Windows\\System32\\evil.exe") == "evil.exe");
    assert(zenlite::sanitize_download_filename(".../.env") == "env");
    assert(zenlite::sanitize_download_filename("..") == "download.bin");
    assert(zenlite::sanitize_download_filename("") == "download.bin");
    assert(zenlite::sanitize_download_filename("report\r\n2026.pdf") == "report2026.pdf");
    assert(zenlite::sanitize_download_filename("bad:file*name?.txt") == "badfilename.txt");
    std::cout << "[PASS] test_download_filename_sanitizer\n";
}

void test_url_resolution_and_labels() {
    assert(zenlite::resolve_input_to_url("   ", "duckduckgo") == zenlite::kNewTabUrl);
    assert(zenlite::resolve_input_to_url("https://github.com/koishiu7", "google") == "https://github.com/koishiu7");
    assert(zenlite::resolve_input_to_url("example.com/docs", "google") == "https://example.com/docs");
    assert(zenlite::resolve_input_to_url("localhost:3000/api", "google") == "http://localhost:3000/api");
    assert(zenlite::resolve_input_to_url("127.0.0.1:8080", "google") == "http://127.0.0.1:8080");
    assert(zenlite::resolve_input_to_url("192.168.1.1", "google") == "http://192.168.1.1");
    assert(zenlite::resolve_input_to_url("10.0.0.5:8000", "google") == "http://10.0.0.5:8000");
    assert(zenlite::resolve_input_to_url("172.16.0.10", "google") == "http://172.16.0.10");
    assert(zenlite::resolve_input_to_url("172.31.255.1:9000", "google") == "http://172.31.255.1:9000");
    assert(zenlite::resolve_input_to_url("[::1]:5173", "google") == "http://[::1]:5173");
    assert(zenlite::resolve_input_to_url("myserver:8080/status", "google") == "http://myserver:8080/status");
    assert(zenlite::resolve_input_to_url("zen browser", "google") == "https://www.google.com/search?q=zen+browser");
    assert(zenlite::resolve_input_to_url("zen browser", "bing") == "https://www.bing.com/search?q=zen+browser");
    assert(zenlite::resolve_input_to_url("zen browser", "baidu") == "https://www.baidu.com/s?wd=zen+browser");
    assert(zenlite::resolve_input_to_url("zen browser", "duckduckgo") == "https://duckduckgo.com/?q=zen+browser");

    // UTF-8 safe label truncation (must never cut inside a multi-byte character)
    std::string zh = "禅意极速浏览器测试标题";
    std::string short_zh = zenlite::shorten_label(zh, 4);
    assert(short_zh == "禅意极速…");
    assert(zenlite::extract_host_monogram(zenlite::kNewTabUrl, "") == "✦");
    assert(zenlite::extract_host_monogram("https://www.github.com/a", "GitHub") == "G");
    std::cout << "[PASS] test_url_resolution_and_labels\n";
}

void test_ghost_history_stack() {
    zenlite::GhostHistoryStack hs;
    assert(!hs.can_go_back() && !hs.can_go_forward());
    hs.push("https://a.com", "A", 0);
    hs.update_current_scroll(320);
    hs.push("https://b.com", "B", 0);
    hs.push("https://c.com", "C", 0);
    assert(hs.can_go_back() && !hs.can_go_forward());

    const auto* b = hs.step_back();
    assert(b && b->url == "https://b.com");
    assert(hs.can_go_forward());
    const auto* a = hs.step_back();
    assert(a && a->url == "https://a.com" && a->scroll_y == 320);
    assert(!hs.can_go_back());

    // Pushing new URL from middle truncates forward stack
    hs.push("https://d.com", "D", 0);
    assert(!hs.can_go_forward());
    assert(hs.size() == 2);
    std::cout << "[PASS] test_ghost_history_stack\n";
}

void test_memory_policy_watchdog() {
    auto cfg = zenlite::MemoryPolicyConfig::windows_balanced(); // budget 800MB, max 6 live

    // 1. L3 Critical (94% system RAM): discards all eligible bg tabs, lowers audio tab target, trims host
    std::vector<zenlite::TabPolicyInput> tabs = {
        {1, 0, zenlite::TabLifecycleState::Active, true,  false, false, false, false, false, 1000, 0, 180.0},
        {2, 0, zenlite::TabLifecycleState::Active, false, false, false, false, false, false, 900,  0, 150.0},
        {3, 0, zenlite::TabLifecycleState::Frozen, false, false, false, false, false, false, 800,  850, 40.0},
        {4, 0, zenlite::TabLifecycleState::Active, false, false, true,  false, false, false, 950,  0, 200.0}, // audio!
    };
    zenlite::MemoryPolicySnapshot snap{570.0, 94.0, 900.0, 91.0, false, 1010, 1010};
    auto dec = zenlite::evaluate_memory_policy(snap, tabs, cfg);
    assert(dec.level == zenlite::PressureLevel::Critical);

    auto has_action = [&](zenlite::PolicyActionKind k, int tid) {
        return std::any_of(dec.actions.begin(), dec.actions.end(), [&](const auto& a) {
            return a.kind == k && a.tab_id == tid;
        });
    };
    assert(has_action(zenlite::PolicyActionKind::DiscardTab, 2));
    assert(has_action(zenlite::PolicyActionKind::DiscardTab, 3));
    assert(!has_action(zenlite::PolicyActionKind::DiscardTab, 1)); // active protected
    assert(!has_action(zenlite::PolicyActionKind::DiscardTab, 4)); // audio protected
    assert(has_action(zenlite::PolicyActionKind::SetLowMemoryTarget, 4));
    assert(has_action(zenlite::PolicyActionKind::TrimHostWorkingSet, -1));

    // 2. T3 Engine Stop when 0 live tabs for >= engine_stop_idle_sec
    std::vector<zenlite::TabPolicyInput> idle_tabs = {
        {1, 0, zenlite::TabLifecycleState::Ntp, true, false, false, false, false, false, 1000, 0, 0.0},
        {2, 0, zenlite::TabLifecycleState::Discarded, false, false, false, false, false, false, 500, 0, 0.0},
    };
    zenlite::MemoryPolicySnapshot idle_snap{120.0, 50.0, 8000.0, 50.0, false, 2000, 1000};
    auto dec_t3 = zenlite::evaluate_memory_policy(idle_snap, idle_tabs, cfg);
    assert(dec_t3.level == zenlite::PressureLevel::Normal);
    assert(std::any_of(dec_t3.actions.begin(), dec_t3.actions.end(),
                       [](const auto& a) { return a.kind == zenlite::PolicyActionKind::StopEngine; }));

    // 3. Linux Extreme preset: browser budget breach triggers Moderate half-reclaim & protects active/download
    auto lcfg = zenlite::MemoryPolicyConfig::linux_extreme(); // budget 280MB, max 3 live
    std::vector<zenlite::TabPolicyInput> ltabs = {
        {1, 0, zenlite::TabLifecycleState::Active, true,  false, false, false, false, false, 1000, 0, 120.0},
        {2, 0, zenlite::TabLifecycleState::Active, false, false, false, false, false, false, 800,  0, 90.0},
        {3, 0, zenlite::TabLifecycleState::Active, false, false, false, false, false, false, 900,  0, 90.0},
        {4, 0, zenlite::TabLifecycleState::Active, false, false, false, false, true,  false, 700,  0, 50.0}, // active download!
    };
    zenlite::MemoryPolicySnapshot lsnap{350.0, 55.0, 4000.0, 0.0, false, 1010, 1010};
    auto dec_lin = zenlite::evaluate_memory_policy(lsnap, ltabs, lcfg);
    assert(dec_lin.level == zenlite::PressureLevel::Moderate);
    auto has_lin = [&](zenlite::PolicyActionKind k, int tid) {
        return std::any_of(dec_lin.actions.begin(), dec_lin.actions.end(), [&](const auto& a) {
            return a.kind == k && a.tab_id == tid;
        });
    };
    assert(has_lin(zenlite::PolicyActionKind::DiscardTab, 2));  // oldest eligible bg discarded
    assert(!has_lin(zenlite::PolicyActionKind::DiscardTab, 4)); // active download protected
    assert(!has_lin(zenlite::PolicyActionKind::DiscardTab, 1)); // active tab protected

    std::cout << "[PASS] test_memory_policy_watchdog\n";
}

void test_atomic_storage() {
    fs::path tmp = fs::temp_directory_path() / ("zenlite_store_" + std::to_string(current_pid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);

    zenlite::Storage st(tmp.string());
    zenlite::BrowserConfig cfg;
    cfg.memory_profile = zenlite::MemoryProfile::Balanced;
    cfg.pss_limit_mb = 520;
    cfg.sys_oom_guard = true;
    cfg.search_engine = "google";
    st.save_config(cfg);

    auto loaded = st.load_config();
    assert(loaded.memory_profile == zenlite::MemoryProfile::Balanced);
    assert(loaded.pss_limit_mb == 520);
    assert(loaded.sys_oom_guard == true);
    assert(loaded.search_engine == "google");

    st.save_session({{"https://example.com", "Example", 1, true, true}});
    auto sess = st.load_session();
    assert(sess.size() == 1);
    assert(sess[0].url == "https://example.com");
    assert(sess[0].workspace_id == 1 && sess[0].pinned && sess[0].active);

    fs::remove_all(tmp, ec);
    std::cout << "[PASS] test_atomic_storage\n";
}

void test_userscript_parser_and_matcher() {
    const std::string src = R"JS(
// ==UserScript==
// @name        GitHub Dark Enhancer
// @match       *://*.github.com/*
// @include     https://wiki.archlinux.org/*
// @exclude     *://github.com/login*
// @run-at      document-start
// ==/UserScript==
console.log("hi");
)JS";
    auto meta = zenlite::parse_userscript(src, "gh.user.js");
    assert(meta.name == "GitHub Dark Enhancer");
    assert(meta.run_at_start == true);
    assert(meta.matches.size() == 2);
    assert(meta.excludes.size() == 1);

    assert(zenlite::userscript_matches_url(meta, "https://github.com/koishiu7/zenlite-browser"));
    assert(zenlite::userscript_matches_url(meta, "https://gist.github.com/koishiu7"));
    assert(zenlite::userscript_matches_url(meta, "https://wiki.archlinux.org/title/Wayland"));
    assert(!zenlite::userscript_matches_url(meta, "https://github.com/login?return_to=/"));
    assert(!zenlite::userscript_matches_url(meta, "https://example.com/"));
    assert(!zenlite::userscript_matches_url(meta, "about:blank"));

    auto wrapped = zenlite::wrap_userscript_for_webview(meta, true);
    assert(wrapped.find("GitHub Dark Enhancer") != std::string::npos);
    assert(wrapped.find("DOMContentLoaded") == std::string::npos); // document-start runs immediately

    auto end_meta = zenlite::parse_userscript("// ==UserScript==\n// @name EndScript\n// ==/UserScript==\n1;", "e.js");
    assert(!end_meta.run_at_start);
    assert(zenlite::wrap_userscript_for_webview(end_meta, true).find("DOMContentLoaded") != std::string::npos);

    // Directory loader skips dotfiles & non-.js and strips UTF-8 BOM
    fs::path tmp = fs::temp_directory_path() / ("zenlite_us_" + std::to_string(current_pid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    {
        std::ofstream f1(tmp / "01_test.js", std::ios::binary);
        f1 << "\xEF\xBB\xBF// ==UserScript==\n// @name First\n// @match <all_urls>\n// ==/UserScript==\n1;\n";
        std::ofstream f2(tmp / ".hidden.js");
        f2 << "console.log('skip');\n";
        std::ofstream f3(tmp / "readme.txt");
        f3 << "not a script";
    }
    auto loaded = zenlite::load_userscripts_from_dir(tmp.string());
    assert(loaded.size() == 1);
    assert(loaded[0].name == "First");
    assert(zenlite::userscript_matches_url(loaded[0], "https://any.site/x"));
    fs::remove_all(tmp, ec);
    std::cout << "[PASS] test_userscript_parser_and_matcher\n";
}

void test_bookmarks_and_passwords_import_export() {
    // 1. Netscape HTML Bookmarks round-trip + entity escaping + deduplication
    std::vector<zenlite::Bookmark> bms = {
        {"GitHub & \"Code\" <Dev>", "https://github.com/koishiu7?a=1&b=2"},
        {"禅意文档", "https://wiki.archlinux.org/title/Wayland"},
    };
    std::string html = zenlite::export_bookmarks_netscape_html(bms);
    assert(html.find("NETSCAPE-Bookmark-file-1") != std::string::npos);
    html += "<DT><A HREF=\"javascript:alert(1)\">BadJS</A>\n";
    html += "<DT><A HREF=\"https://wiki.archlinux.org/title/Wayland\">Duplicate</A>\n";

    auto parsed_bms = zenlite::import_bookmarks_netscape_html(html);
    assert(parsed_bms.size() == 2);
    assert(parsed_bms[0].title == "GitHub & \"Code\" <Dev>");
    assert(parsed_bms[0].url == "https://github.com/koishiu7?a=1&b=2");
    assert(parsed_bms[1].title == "禅意文档");

    // 2. Chrome/Edge CSV round-trip with commas, quotes, newlines
    std::vector<zenlite::PortableCredential> creds = {
        {"https://github.com", "alice", "p@ss,with\"quotes\"\nline2"},
        {"https://example.org", "bob@test.io", "simple123"},
    };
    std::string csv = zenlite::export_passwords_csv(creds);
    auto imported = zenlite::import_passwords_csv(csv);
    assert(imported.size() == 2);
    assert(imported[0].origin == "https://github.com");
    assert(imported[0].username == "alice");
    assert(imported[0].password == "p@ss,with\"quotes\"\nline2");
    assert(imported[1].password == "simple123");

    // 3. Bitwarden CSV format with UTF-8 BOM & bare domain
    std::string bw_csv =
        "\xEF\xBB\xBF" "folder,favorite,type,name,notes,fields,reprompt,login_uri,login_username,login_password\r\n"
        "Work,0,login,MySite,,,0,gitlab.com,devuser,\"s3cr,et\"\"!\"\r\n";
    auto bw_imported = zenlite::import_passwords_csv(bw_csv);
    assert(bw_imported.size() == 1);
    assert(bw_imported[0].origin == "https://gitlab.com");
    assert(bw_imported[0].username == "devuser");
    assert(bw_imported[0].password == "s3cr,et\"!");

    std::cout << "[PASS] test_bookmarks_and_passwords_import_export\n";
}

#ifndef _WIN32
void test_password_vault_and_master_password() {
    fs::path tmp = fs::temp_directory_path() / ("zenlite_test_" + std::to_string(current_pid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    {
        zenlite::PasswordVault v(tmp.string());
        assert(!v.is_locked());
        assert(!v.has_credentials_for_origin("https://github.com"));
        assert(v.save_or_update("https://GitHub.com/login", "octocat", "p@ss\tword\\123"));
        assert(v.has_credentials_for_origin("https://github.com/any/path"));
        assert(v.add_never_save("https://bank.example/signin"));
        assert(v.check_status("https://github.com", "octocat", "p@ss\tword\\123") == 0);
        assert(v.check_status("https://github.com", "octocat", "newpass") == 2);
        assert(v.is_never_save("https://bank.example/other"));
    }

    {
        zenlite::PasswordVault v(tmp.string());
        auto creds = v.find_by_origin("https://github.com/settings");
        assert(creds.size() == 1);
        assert(creds[0].username == "octocat");
        assert(creds[0].password == "p@ss\tword\\123");

        assert(v.set_master_password("CorrectHorseBatteryStaple!"));
        assert(!fs::exists(tmp / ".vault.key"));
    }

    {
        zenlite::PasswordVault v(tmp.string());
        assert(v.uses_master_password());
        assert(v.is_locked());
        assert(!v.unlock_with_master_password("wrong_password"));
        assert(v.is_locked());
        assert(v.unlock_with_master_password("CorrectHorseBatteryStaple!"));
        assert(!v.is_locked());
        auto creds = v.find_by_origin("https://github.com");
        assert(creds.size() == 1 && creds[0].password == "p@ss\tword\\123");
    }

    {
        std::string vault_file = (tmp / "vault.enc").string();
        std::ifstream in(vault_file, std::ios::binary);
        std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        assert(blob.size() > 30);
        blob[6] ^= 0x01;
        std::ofstream out(vault_file, std::ios::binary | std::ios::trunc);
        out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        out.close();

        zenlite::PasswordVault v(tmp.string());
        assert(!v.unlock_with_master_password("CorrectHorseBatteryStaple!"));
    }

    fs::remove_all(tmp, ec);
    std::cout << "[PASS] test_password_vault_and_master_password\n";
}
#endif

} // namespace

int main() {
    test_json_parser();
    test_download_filename_sanitizer();
    test_url_resolution_and_labels();
    test_ghost_history_stack();
    test_memory_policy_watchdog();
    test_atomic_storage();
    test_userscript_parser_and_matcher();
    test_bookmarks_and_passwords_import_export();
#ifndef _WIN32
    test_password_vault_and_master_password();
#endif
    std::cout << "All ZenLite core unit tests passed.\n";
    return 0;
}
