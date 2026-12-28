#pragma once

#include <string>
#include <vector>

namespace zenlite {

struct Credential {
    std::string origin;   // e.g. "https://github.com"
    std::string username;
    std::string password;
    long long updated_at = 0;
};

// Local AES-256-GCM encrypted password vault (ZLV2 with authenticated header AAD,
// backward-compatible reading of legacy ZLV1). Stored with strict 0600 permissions
// under ~/.local/share/zenlite/vault.enc. Supports either zero-friction local keyfile
// or PBKDF2-HMAC-SHA256 master password derivation (600,000 iterations).
class PasswordVault {
public:
    explicit PasswordVault(const std::string& data_dir);
    ~PasswordVault();

    PasswordVault(const PasswordVault&) = delete;
    PasswordVault& operator=(const PasswordVault&) = delete;

    bool load();
    bool save() const;

    // Optional Master Password protection (PBKDF2-HMAC-SHA256)
    bool uses_master_password() const { return uses_master_password_; }
    bool is_locked() const { return locked_; }
    bool unlock_with_master_password(const std::string& master_password);
    bool set_master_password(const std::string& master_password);

    bool has_credentials_for_origin(const std::string& origin) const;
    std::vector<Credential> find_by_origin(const std::string& origin) const;
    const std::vector<Credential>& all() const { return credentials_; }
    const std::vector<std::string>& never_save_origins() const { return never_save_; }

    // Returns: 0 = already identical (or locked), 1 = newly added, 2 = updated existing password
    int check_status(const std::string& origin, const std::string& username, const std::string& password) const;

    bool save_or_update(const std::string& origin, const std::string& username, const std::string& password);
    bool remove(const std::string& origin, const std::string& username);

    bool is_never_save(const std::string& origin) const;
    bool add_never_save(const std::string& origin);
    bool remove_never_save(const std::string& origin);

    static std::string normalize_origin(const std::string& url_or_origin);

private:
    std::string key_path_;
    std::string vault_path_;
    unsigned char key_[32]{};
    unsigned char salt_[16]{};
    bool key_ready_ = false;
    bool uses_master_password_ = false;
    bool locked_ = false;

    std::vector<Credential> credentials_;
    std::vector<std::string> never_save_;

    void cleanse_credentials();
    void cleanse_key();
    bool ensure_key();
    bool derive_master_key(const std::string& master_password, const unsigned char* salt, unsigned char* out_key) const;
    bool encrypt_aes256_gcm(const std::string& plaintext, std::string& out_blob) const;
    bool decrypt_aes256_gcm(const std::string& blob, std::string& out_plaintext) const;
    bool parse_plaintext(const std::string& plain);

    static std::string escape_field(const std::string& s);
    static std::string unescape_field(const std::string& s);
};

} // namespace zenlite
