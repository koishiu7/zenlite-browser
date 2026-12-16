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

// Local AES-256-GCM encrypted password vault stored with strict 0600 permissions
// under ~/.local/share/zenlite/vault.enc (key in ~/.local/share/zenlite/.vault.key).
class PasswordVault {
public:
    explicit PasswordVault(const std::string& data_dir);

    bool load();
    bool save() const;

    std::vector<Credential> find_by_origin(const std::string& origin) const;
    const std::vector<Credential>& all() const { return credentials_; }
    const std::vector<std::string>& never_save_origins() const { return never_save_; }

    // Returns: 0 = already identical, 1 = newly added, 2 = updated existing password
    int check_status(const std::string& origin, const std::string& username, const std::string& password) const;

    void save_or_update(const std::string& origin, const std::string& username, const std::string& password);
    bool remove(const std::string& origin, const std::string& username);

    bool is_never_save(const std::string& origin) const;
    void add_never_save(const std::string& origin);
    void remove_never_save(const std::string& origin);

    static std::string normalize_origin(const std::string& url_or_origin);

private:
    std::string key_path_;
    std::string vault_path_;
    unsigned char key_[32]{};
    bool key_ready_ = false;

    std::vector<Credential> credentials_;
    std::vector<std::string> never_save_;

    bool ensure_key();
    bool encrypt_aes256_gcm(const std::string& plaintext, std::string& out_blob) const;
    bool decrypt_aes256_gcm(const std::string& blob, std::string& out_plaintext) const;

    static std::string escape_field(const std::string& s);
    static std::string unescape_field(const std::string& s);
};

} // namespace zenlite
