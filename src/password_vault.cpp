#include "password_vault.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace zenlite {

namespace {

constexpr const char kVaultMagic[4] = {'Z', 'L', 'V', '1'};
constexpr size_t kIvLen = 12;
constexpr size_t kTagLen = 16;

bool write_file_0600_atomic(const std::string& path, const void* data, size_t len) {
    std::string tmp = path + ".tmp";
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
    return true;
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

bool PasswordVault::encrypt_aes256_gcm(const std::string& plaintext, std::string& out_blob) const {
    if (!key_ready_) return false;
    unsigned char iv[kIvLen];
    if (RAND_bytes(iv, sizeof(iv)) != 1) return false;

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    std::string cipher(plaintext.size() + 16, '\0');
    int out_len1 = 0, out_len2 = 0;
    unsigned char tag[kTagLen];

    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx, nullptr, nullptr, key_, iv) == 1 &&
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
    out_blob.reserve(sizeof(kVaultMagic) + kIvLen + kTagLen + cipher.size());
    out_blob.append(kVaultMagic, sizeof(kVaultMagic));
    out_blob.append(reinterpret_cast<const char*>(iv), kIvLen);
    out_blob.append(reinterpret_cast<const char*>(tag), kTagLen);
    out_blob.append(cipher);
    return true;
}

bool PasswordVault::decrypt_aes256_gcm(const std::string& blob, std::string& out_plaintext) const {
    if (!key_ready_) return false;
    constexpr size_t kHeaderLen = sizeof(kVaultMagic) + kIvLen + kTagLen;
    if (blob.size() < kHeaderLen) return false;
    if (std::memcmp(blob.data(), kVaultMagic, sizeof(kVaultMagic)) != 0) return false;

    const unsigned char* iv = reinterpret_cast<const unsigned char*>(blob.data() + sizeof(kVaultMagic));
    const unsigned char* tag = iv + kIvLen;
    const unsigned char* ct = tag + kTagLen;
    int ct_len = static_cast<int>(blob.size() - kHeaderLen);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    out_plaintext.assign(static_cast<size_t>(ct_len) + 16, '\0');
    int out_len1 = 0, out_len2 = 0;

    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_DecryptInit_ex(ctx, nullptr, nullptr, key_, iv) == 1 &&
              EVP_DecryptUpdate(ctx,
                                reinterpret_cast<unsigned char*>(out_plaintext.data()), &out_len1,
                                ct, ct_len) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagLen, const_cast<unsigned char*>(tag)) == 1 &&
              EVP_DecryptFinal_ex(ctx,
                                  reinterpret_cast<unsigned char*>(out_plaintext.data()) + out_len1,
                                  &out_len2) == 1;

    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        out_plaintext.clear();
        return false;
    }
    out_plaintext.resize(static_cast<size_t>(out_len1 + out_len2));
    return true;
}

bool PasswordVault::load() {
    credentials_.clear();
    never_save_.clear();
    if (!ensure_key()) return false;

    std::ifstream vf(vault_path_, std::ios::binary);
    if (!vf.is_open()) return true; // Fresh vault

    std::string blob((std::istreambuf_iterator<char>(vf)), std::istreambuf_iterator<char>());
    std::string plain;
    if (!decrypt_aes256_gcm(blob, plain)) return false;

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

bool PasswordVault::save() const {
    if (!key_ready_) return false;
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

    std::string blob;
    if (!encrypt_aes256_gcm(oss.str(), blob)) return false;
    return write_file_0600_atomic(vault_path_, blob.data(), blob.size());
}

std::vector<Credential> PasswordVault::find_by_origin(const std::string& origin) const {
    std::string norm = normalize_origin(origin);
    std::vector<Credential> out;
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
    std::string norm = normalize_origin(origin);
    if (norm.empty() || password.empty()) return 0;
    for (const auto& c : credentials_) {
        if (c.origin == norm && c.username == username) {
            return (c.password == password) ? 0 : 2;
        }
    }
    return 1;
}

void PasswordVault::save_or_update(const std::string& origin, const std::string& username,
                                   const std::string& password) {
    std::string norm = normalize_origin(origin);
    if (norm.empty() || password.empty()) return;

    // Remove from never-save if user explicitly saves
    remove_never_save(norm);

    long long now = static_cast<long long>(std::time(nullptr));
    for (auto& c : credentials_) {
        if (c.origin == norm && c.username == username) {
            c.password = password;
            c.updated_at = now;
            save();
            return;
        }
    }

    credentials_.push_back({norm, username, password, now});
    save();
}

bool PasswordVault::remove(const std::string& origin, const std::string& username) {
    std::string norm = normalize_origin(origin);
    auto before = credentials_.size();
    credentials_.erase(std::remove_if(credentials_.begin(), credentials_.end(),
        [&](const Credential& c) { return c.origin == norm && c.username == username; }),
        credentials_.end());
    if (credentials_.size() != before) {
        save();
        return true;
    }
    return false;
}

bool PasswordVault::is_never_save(const std::string& origin) const {
    std::string norm = normalize_origin(origin);
    return std::find(never_save_.begin(), never_save_.end(), norm) != never_save_.end();
}

void PasswordVault::add_never_save(const std::string& origin) {
    std::string norm = normalize_origin(origin);
    if (norm.empty() || is_never_save(norm)) return;
    never_save_.push_back(norm);
    save();
}

void PasswordVault::remove_never_save(const std::string& origin) {
    std::string norm = normalize_origin(origin);
    auto before = never_save_.size();
    never_save_.erase(std::remove(never_save_.begin(), never_save_.end(), norm), never_save_.end());
    if (never_save_.size() != before) save();
}

} // namespace zenlite
