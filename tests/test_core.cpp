#include "../src/password_vault.hpp"
#include "../src/storage.hpp"
#include "../src/utils.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

void test_json_parser() {
    // 1. Standard payload
    auto m1 = zenlite::parse_flat_json_object(
        R"({"type":"capture","origin":"https://example.com","username":"alice","password":"s3\"cr\\et\n"})");
    assert(m1["type"] == "capture");
    assert(m1["origin"] == "https://example.com");
    assert(m1["username"] == "alice");
    assert(m1["password"] == "s3\"cr\\et\n");

    // 2. Spoofing resistance: username contains `"password":"fake"`
    auto m2 = zenlite::parse_flat_json_object(
        R"({"type":"capture","username":"bob\",\"password\":\"fake","password":"real_password","origin":"https://a.com"})");
    assert(m2["username"] == "bob\",\"password\":\"fake");
    assert(m2["password"] == "real_password");
    assert(m2["origin"] == "https://a.com");

    // 3. Unicode escape + non-string primitive skipped cleanly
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
    std::cout << "[PASS] test_download_filename_sanitizer\n";
}

void test_password_vault_and_master_password() {
    fs::path tmp = fs::temp_directory_path() / ("zenlite_test_" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    {
        zenlite::PasswordVault v(tmp.string());
        assert(!v.is_locked());
        v.save_or_update("https://GitHub.com/login", "octocat", "p@ss\tword\\123");
        v.add_never_save("https://bank.example/signin");
        assert(v.check_status("https://github.com", "octocat", "p@ss\tword\\123") == 0);
        assert(v.check_status("https://github.com", "octocat", "newpass") == 2);
        assert(v.is_never_save("https://bank.example/other"));
    }

    // Reload from ZLV2 keyfile vault
    {
        zenlite::PasswordVault v(tmp.string());
        auto creds = v.find_by_origin("https://github.com/settings");
        assert(creds.size() == 1);
        assert(creds[0].username == "octocat");
        assert(creds[0].password == "p@ss\tword\\123");

        // Upgrade to PBKDF2 master password (removes plaintext .vault.key)
        assert(v.set_master_password("CorrectHorseBatteryStaple!"));
        assert(!fs::exists(tmp / ".vault.key"));
    }

    // Reload locked PBKDF2 vault -> wrong password fails, right password unlocks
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

    // Tamper with ZLV2 header byte (AAD check must reject!)
    {
        std::string vault_file = (tmp / "vault.enc").string();
        std::ifstream in(vault_file, std::ios::binary);
        std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        assert(blob.size() > 30);
        blob[6] ^= 0x01; // Flip a bit inside authenticated salt header
        std::ofstream out(vault_file, std::ios::binary | std::ios::trunc);
        out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        out.close();

        zenlite::PasswordVault v(tmp.string());
        assert(!v.unlock_with_master_password("CorrectHorseBatteryStaple!"));
    }

    fs::remove_all(tmp, ec);
    std::cout << "[PASS] test_password_vault_and_master_password\n";
}

void test_atomic_storage() {
    fs::path tmp = fs::temp_directory_path() / ("zenlite_store_" + std::to_string(getpid()));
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

} // namespace

int main() {
    test_json_parser();
    test_download_filename_sanitizer();
    test_password_vault_and_master_password();
    test_atomic_storage();
    std::cout << "All ZenLite core unit tests passed.\n";
    return 0;
}
