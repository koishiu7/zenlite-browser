#include "password_vault.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace zenlite {

namespace {

constexpr const char kVaultMagicV1[4] = {'Z', 'L', 'V', '1'};
constexpr const char kVaultMagicV2[4] = {'Z', 'L', 'V', '2'};
constexpr unsigned char kFlagKeyFile = 0x00;
constexpr unsigned char kFlagPbkdf2Master = 0x01;
constexpr size_t kSaltLen = 16;
constexpr size_t kIvLen = 12;
constexpr size_t kTagLen = 16;
constexpr int kPbkdf2Iterations = 600000;

bool write_file_0600_atomic(const std::string& path, const void* data, size_t len) {
    std::string tmp = path + ".tmp." + std::to_string(getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    fchmod(fd, 0600);

    const unsigned char* p = static_cast<const unsigned char*>(data);
    size_t remaining = len;
    while (remaining > 0) {
        ssize_t w = write(fd, p, remaining);
        if (w <= 0) {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        p += w;
        remaining -= static_cast<size_t>(w);
    }
    fsync(fd);
    close(fd);

    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    chmod(path.c_str(), 0600);
    // Best-effort fsync of parent directory for crash durability
    fs::path parent = fs::path(path).parent_path();
    if (!parent.empty()) {
        int dfd = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
        if (dfd >= 0) {
            fsync(dfd);
            close(dfd);
        }
    }
    return true;
}

void cleanse_string(std::string& s) {
    if (!s.empty()) {
        OPENSSL_cleanse(s.data(), s.size());
        s.clear();
    }
}

} // namespace

PasswordVault::PasswordVault(const std::string& data_dir)
    : key_path_(data_dir + "/.vault.key"),
      vault_path_(data_dir + "/vault.enc") {
    std::error_code ec;
    fs::create_directories(data_dir, ec);
    chmod(data_dir.c_str(), 0700);
    load();
}

PasswordVault::~PasswordVault() {
    cleanse_credentials();
    cleanse_key();
}

void PasswordVault::cleanse_credentials() {
    for (auto& c : credentials_) {
        cleanse_string(c.password);
        cleanse_string(c.username);
    }
    credentials_.clear();
}

void PasswordVault::cleanse_key() {
    OPENSSL_cleanse(key_, sizeof(key_));
    OPENSSL_cleanse(salt_, sizeof(salt_));
    key_ready_ = false;
}

std::string PasswordVault::normalize_origin(const std::string& url_or_origin) {
    auto scheme_pos = url_or_origin.find("://");
    if (scheme_pos == std::string::npos) return "";
    std::string scheme = url_or_origin.substr(0, scheme_pos);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme != "http" && scheme != "https") return "";

    size_t host_start = scheme_pos + 3;
    size_t host_end = url_or_origin.find_first_of("/?#", host_start);
    std::string authority = (host_end == std::string::npos)
                                ? url_or_origin.substr(host_start)
                                : url_or_origin.substr(host_start, host_end - host_start);
    for (char& c : authority) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (authority.empty()) return "";
    return scheme + "://" + authority;
}

std::string PasswordVault::escape_field(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string PasswordVault::unescape_field(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == 't') out.push_back('\t');
            else if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else out.push_back(n);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool PasswordVault::ensure_key() {
    if (key_ready_) return true;

    std::ifstream kf(key_path_, std::ios::binary);
    if (kf.is_open()) {
        kf.read(reinterpret_cast<char*>(key_), sizeof(key_));
        if (kf.gcount() == static_cast<std::streamsize>(sizeof(key_))) {
            chmod(key_path_.c_str(), 0600);
            key_ready_ = true;
            return true;
        }
    }

    if (RAND_bytes(key_, sizeof(key_)) != 1) return false;
    if (!write_file_0600_atomic(key_path_, key_, sizeof(key_))) return false;
    key_ready_ = true;
    return true;
}

bool PasswordVault::derive_master_key(const std::string& master_password,
                                      const unsigned char* salt,
                                      unsigned char* out_key) const {
    if (master_password.empty()) return false;
    return PKCS5_PBKDF2_HMAC(
               master_password.data(),
               static_cast<int>(master_password.size()),
               salt,
               static_cast<int>(kSaltLen),
               kPbkdf2Iterations,
               EVP_sha256(),
               32,
               out_key) == 1;
}

bool PasswordVault::encrypt_aes256_gcm(const std::string& plaintext, std::string& out_blob) const {
    if (!key_ready_) return false;
    unsigned char iv[kIvLen];
    if (RAND_bytes(iv, sizeof(iv)) != 1) return false;

    // Build authenticated header (AAD): Magic("ZLV2") + Flags + [Salt] + IV
    std::string header;
    header.reserve(4 + 1 + kSaltLen + kIvLen);
    header.append(kVaultMagicV2, sizeof(kVaultMagicV2));
    header.push_back(static_cast<char>(uses_master_password_ ? kFlagPbkdf2Master : kFlagKeyFile));
    if (uses_master_password_) {
        header.append(reinterpret_cast<const char*>(salt_), kSaltLen);
    }
    header.append(reinterpret_cast<const char*>(iv), kIvLen);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    std::string cipher(plaintext.size() + 16, '\0');
    int aad_len = 0, out_len1 = 0, out_len2 = 0;
    unsigned char tag[kTagLen];

    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx, nullptr, nullptr, key_, iv) == 1 &&
              EVP_EncryptUpdate(ctx, nullptr, &aad_len,
                                reinterpret_cast<const unsigned char*>(header.data()),
                                static_cast<int>(header.size())) == 1 &&
              EVP_EncryptUpdate(ctx,
                                reinterpret_cast<unsigned char*>(cipher.data()), &out_len1,
                                reinterpret_cast<const unsigned char*>(plaintext.data()),
                                static_cast<int>(plaintext.size())) == 1 &&
              EVP_EncryptFinal_ex(ctx,
                                  reinterpret_cast<unsigned char*>(cipher.data()) + out_len1,
                                  &out_len2) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kTagLen, tag) == 1;

    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return false;

    cipher.resize(static_cast<size_t>(out_len1 + out_len2));
    out_blob.clear();
    out_blob.reserve(header.size() + kTagLen + cipher.size());
    out_blob.append(header);
    out_blob.append(reinterpret_cast<const char*>(tag), kTagLen);
    out_blob.append(cipher);
    return true;
}

bool PasswordVault::decrypt_aes256_gcm(const std::string& blob, std::string& out_plaintext) const {
    if (!key_ready_) return false;
    if (blob.size() < 4) return false;

    bool is_v2 = (std::memcmp(blob.data(), kVaultMagicV2, sizeof(kVaultMagicV2)) == 0);
    bool is_v1 = (std::memcmp(blob.data(), kVaultMagicV1, sizeof(kVaultMagicV1)) == 0);
    if (!is_v1 && !is_v2) return false;

    size_t iv_offset = 0;
    size_t aad_len_bytes = 0;

    if (is_v1) {
        iv_offset = sizeof(kVaultMagicV1);
        aad_len_bytes = 0; // Legacy ZLV1 had no AAD
    } else {
        if (blob.size() < 5) return false;
        unsigned char flags = static_cast<unsigned char>(blob[4]);
        if (flags == kFlagKeyFile) {
            iv_offset = 5;
        } else if (flags == kFlagPbkdf2Master) {
            iv_offset = 5 + kSaltLen;
        } else {
            return false;
        }
        aad_len_bytes = iv_offset + kIvLen;
    }

    size_t header_total = iv_offset + kIvLen + kTagLen;
    if (blob.size() < header_total) return false;

    const unsigned char* iv = reinterpret_cast<const unsigned char*>(blob.data() + iv_offset);
    const unsigned char* tag = iv + kIvLen;
    const unsigned char* ct = tag + kTagLen;
    int ct_len = static_cast<int>(blob.size() - header_total);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    out_plaintext.assign(static_cast<size_t>(ct_len) + 16, '\0');
    int aad_out = 0, out_len1 = 0, out_len2 = 0;

    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_DecryptInit_ex(ctx, nullptr, nullptr, key_, iv) == 1;
    if (ok && aad_len_bytes > 0) {
        ok = EVP_DecryptUpdate(ctx, nullptr, &aad_out,
                               reinterpret_cast<const unsigned char*>(blob.data()),
                               static_cast<int>(aad_len_bytes)) == 1;
    }
    if (ok) {
        ok = EVP_DecryptUpdate(ctx,
                               reinterpret_cast<unsigned char*>(out_plaintext.data()), &out_len1,
                               ct, ct_len) == 1 &&
             EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagLen, const_cast<unsigned char*>(tag)) == 1 &&
             EVP_DecryptFinal_ex(ctx,
                                 reinterpret_cast<unsigned char*>(out_plaintext.data()) + out_len1,
                                 &out_len2) == 1;
    }

    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        cleanse_string(out_plaintext);
        return false;
    }
    out_plaintext.resize(static_cast<size_t>(out_len1 + out_len2));
    return true;
}

bool PasswordVault::parse_plaintext(const std::string& plain) {
    cleanse_credentials();
    never_save_.clear();

    std::istringstream iss(plain);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        if (line[0] == 'C' && line.size() > 2 && line[1] == '\t') {
            std::vector<std::string> parts;
            size_t start = 2;
            while (true) {
                size_t tab = line.find('\t', start);
                if (tab == std::string::npos) {
                    parts.push_back(line.substr(start));
                    break;
                }
                parts.push_back(line.substr(start, tab - start));
                start = tab + 1;
            }
            if (parts.size() >= 4) {
                Credential c;
                c.origin = unescape_field(parts[0]);
                c.username = unescape_field(parts[1]);
                c.password = unescape_field(parts[2]);
                c.updated_at = std::atoll(parts[3].c_str());
                if (!c.origin.empty() && !c.password.empty()) {
                    credentials_.push_back(std::move(c));
                }
            }
        } else if (line[0] == 'N' && line.size() > 2 && line[1] == '\t') {
            std::string org = unescape_field(line.substr(2));
            if (!org.empty()) never_save_.push_back(std::move(org));
        }
    }
    return true;
}

bool PasswordVault::load() {
    cleanse_credentials();
    never_save_.clear();
    locked_ = false;
    uses_master_password_ = false;

    std::ifstream vf(vault_path_, std::ios::binary);
    if (!vf.is_open()) {
        return ensure_key(); // Fresh vault defaults to local 0600 keyfile
    }

    std::string blob((std::istreambuf_iterator<char>(vf)), std::istreambuf_iterator<char>());
    if (blob.size() >= 5 + kSaltLen &&
        std::memcmp(blob.data(), kVaultMagicV2, sizeof(kVaultMagicV2)) == 0 &&
        static_cast<unsigned char>(blob[4]) == kFlagPbkdf2Master) {
        uses_master_password_ = true;
        std::memcpy(salt_, blob.data() + 5, kSaltLen);
        locked_ = true;
        key_ready_ = false;
        return true; // Caller must invoke unlock_with_master_password()
    }

    if (!ensure_key()) return false;
    std::string plain;
    if (!decrypt_aes256_gcm(blob, plain)) return false;

    bool ok = parse_plaintext(plain);
    cleanse_string(plain);
    return ok;
}

bool PasswordVault::unlock_with_master_password(const std::string& master_password) {
    if (!uses_master_password_) return true;

    std::ifstream vf(vault_path_, std::ios::binary);
    if (!vf.is_open()) return false;
    std::string blob((std::istreambuf_iterator<char>(vf)), std::istreambuf_iterator<char>());
    if (blob.size() < 5 + kSaltLen) return false;

    unsigned char candidate_key[32]{};
    if (!derive_master_key(master_password, reinterpret_cast<const unsigned char*>(blob.data() + 5), candidate_key)) {
        return false;
    }

    std::memcpy(key_, candidate_key, sizeof(key_));
    std::memcpy(salt_, blob.data() + 5, kSaltLen);
    OPENSSL_cleanse(candidate_key, sizeof(candidate_key));
    key_ready_ = true;

    std::string plain;
    if (!decrypt_aes256_gcm(blob, plain)) {
        cleanse_key();
        locked_ = true;
        return false;
    }

    bool ok = parse_plaintext(plain);
    cleanse_string(plain);
    locked_ = !ok;
    return ok;
}

bool PasswordVault::set_master_password(const std::string& master_password) {
    if (locked_ || master_password.empty()) return false;

    unsigned char new_salt[kSaltLen]{};
    unsigned char new_key[32]{};
    if (RAND_bytes(new_salt, sizeof(new_salt)) != 1) return false;
    if (!derive_master_key(master_password, new_salt, new_key)) return false;

    unsigned char prev_key[32]{};
    unsigned char prev_salt[kSaltLen]{};
    bool prev_mp = uses_master_password_;
    bool prev_ready = key_ready_;
    std::memcpy(prev_key, key_, sizeof(key_));
    std::memcpy(prev_salt, salt_, sizeof(salt_));

    std::memcpy(key_, new_key, sizeof(key_));
    std::memcpy(salt_, new_salt, sizeof(salt_));
    OPENSSL_cleanse(new_key, sizeof(new_key));
    uses_master_password_ = true;
    key_ready_ = true;

    if (!save()) {
        std::memcpy(key_, prev_key, sizeof(key_));
        std::memcpy(salt_, prev_salt, sizeof(salt_));
        uses_master_password_ = prev_mp;
        key_ready_ = prev_ready;
        OPENSSL_cleanse(prev_key, sizeof(prev_key));
        return false;
    }

    OPENSSL_cleanse(prev_key, sizeof(prev_key));
    // Remove plaintext keyfile once migrated to PBKDF2 master password
    unlink(key_path_.c_str());
    return true;
}

bool PasswordVault::save() const {
    if (!key_ready_ || locked_) return false;
    std::ostringstream oss;
    for (const auto& c : credentials_) {
        oss << "C\t" << escape_field(c.origin)
            << "\t" << escape_field(c.username)
            << "\t" << escape_field(c.password)
            << "\t" << c.updated_at << "\n";
    }
    for (const auto& n : never_save_) {
        oss << "N\t" << escape_field(n) << "\n";
    }

    std::string plain = oss.str();
    std::string blob;
    bool ok = encrypt_aes256_gcm(plain, blob);
    cleanse_string(plain);
    if (!ok) return false;
    return write_file_0600_atomic(vault_path_, blob.data(), blob.size());
}

bool PasswordVault::has_credentials_for_origin(const std::string& origin) const {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    if (norm.empty()) return false;
    for (const auto& c : credentials_) {
        if (c.origin == norm) return true;
    }
    return false;
}

std::vector<Credential> PasswordVault::find_by_origin(const std::string& origin) const {
    std::vector<Credential> out;
    if (locked_) return out;
    std::string norm = normalize_origin(origin);
    if (norm.empty()) return out;
    for (const auto& c : credentials_) {
        if (c.origin == norm) out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const Credential& a, const Credential& b) {
        return a.updated_at > b.updated_at;
    });
    return out;
}

int PasswordVault::check_status(const std::string& origin, const std::string& username,
                                const std::string& password) const {
    if (locked_) return 0;
    std::string norm = normalize_origin(origin);
    if (norm.empty() || password.empty()) return 0;
    for (const auto& c : credentials_) {
        if (c.origin == norm && c.username == username) {
            return (c.password == password) ? 0 : 2;
        }
    }
    return 1;
}

bool PasswordVault::save_or_update(const std::string& origin, const std::string& username,
                                   const std::string& password) {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    if (norm.empty() || password.empty()) return false;

    never_save_.erase(std::remove(never_save_.begin(), never_save_.end(), norm), never_save_.end());

    long long now = static_cast<long long>(std::time(nullptr));
    for (auto& c : credentials_) {
        if (c.origin == norm && c.username == username) {
            cleanse_string(c.password);
            c.password = password;
            c.updated_at = now;
            return save();
        }
    }

    credentials_.push_back({norm, username, password, now});
    return save();
}

bool PasswordVault::remove(const std::string& origin, const std::string& username) {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    auto before = credentials_.size();
    for (auto& c : credentials_) {
        if (c.origin == norm && c.username == username) {
            cleanse_string(c.password);
        }
    }
    credentials_.erase(std::remove_if(credentials_.begin(), credentials_.end(),
        [&](const Credential& c) { return c.origin == norm && c.username == username; }),
        credentials_.end());
    if (credentials_.size() != before) {
        return save();
    }
    return false;
}

bool PasswordVault::is_never_save(const std::string& origin) const {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    return std::find(never_save_.begin(), never_save_.end(), norm) != never_save_.end();
}

bool PasswordVault::add_never_save(const std::string& origin) {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    if (norm.empty()) return false;
    if (is_never_save(norm)) return true;
    never_save_.push_back(norm);
    return save();
}

bool PasswordVault::remove_never_save(const std::string& origin) {
    if (locked_) return false;
    std::string norm = normalize_origin(origin);
    auto before = never_save_.size();
    never_save_.erase(std::remove(never_save_.begin(), never_save_.end(), norm), never_save_.end());
    if (never_save_.size() != before) return save();
    return false;
}

} // namespace zenlite
