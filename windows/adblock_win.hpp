#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wrl.h>
#include <WebView2.h>

#include <string>
#include <vector>

namespace zenlite::win {

// Three-layer low-memory ad & tracker blocker for WebView2:
// L1: Built-in Edge Tracking Prevention (STRICT)
// L2: Domain-level WebResourceRequestedFilter (shared core domain list + adblock_custom.txt)
//     returning empty 204 responses before network transfer
// + Lightweight cosmetic CSS hiding & SPA lazy-image / video memory-saver injection
class AdBlockWin {
public:
    explicit AdBlockWin(const std::string& config_dir);

    void attach_to_webview(ICoreWebView2Environment* env,
                           ICoreWebView2* webview,
                           bool enabled,
                           bool eco_mode) const;

    const std::vector<std::wstring>& domains() const { return domains_; }

private:
    std::vector<std::wstring> domains_;
    void load_custom_domains(const std::string& path);
};

} // namespace zenlite::win
