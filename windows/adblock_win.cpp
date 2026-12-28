#include "adblock_win.hpp"
#include "win_utils.hpp"

#include <array>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace zenlite::win {

namespace {

// Focused list of heavy display-ad networks for L2 WebResourceRequested filtering.
// Analytics & third-party trackers are handled natively at zero IPC cost by L1
// (Edge Tracking Prevention STRICT) inside Chromium's C++ network thread.
constexpr std::array<const char*, 12> kFastWinAdDomains = {
    "doubleclick.net",
    "googlesyndication.com",
    "googleadservices.com",
    "criteo.com",
    "taboola.com",
    "outbrain.com",
    "adnxs.com",
    "amazon-adsystem.com",
    "pos.baidu.com",
    "cpro.baidu.com",
    "tanx.com",
    "gdt.qq.com"
};

// Zero-MutationObserver lightweight script:
// Avoids continuous DOM subtree scanning on heavy React/SPA apps (Jira, GitHub, etc.).
constexpr const wchar_t* kWinEcoAndCosmeticScript = LR"JS(
(function() {
  if (window.__zenliteWinInit) return;
  window.__zenliteWinInit = true;

  try {
    var st = document.createElement('style');
    st.textContent = "iframe[src*='doubleclick'],iframe[src*='googlesyndication'],ins.adsbygoogle,div[id^='google_ads_'],div[id^='div-gpt-ad'],[data-ad-slot],.adsbygoogle{display:none!important;}";
    (document.head || document.documentElement).appendChild(st);
  } catch (e) {}

  function applyOneShot() {
    var imgs = document.getElementsByTagName('img');
    for (var i = 0; i < imgs.length; i++) {
      if (!imgs[i].hasAttribute('loading')) imgs[i].setAttribute('loading', 'lazy');
      if (!imgs[i].hasAttribute('decoding')) imgs[i].setAttribute('decoding', 'async');
    }
    var vids = document.getElementsByTagName('video');
    for (var j = 0; j < vids.length; j++) {
      if (vids[j].paused && !vids[j].autoplay && (!vids[j].preload || vids[j].preload === 'auto')) {
        vids[j].preload = 'metadata';
      }
    }
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', applyOneShot, { once: true });
  } else {
    applyOneShot();
  }

  document.addEventListener('visibilitychange', function() {
    if (!document.hidden) return;
    var vids = document.getElementsByTagName('video');
    for (var i = 0; i < vids.length; i++) {
      if (!vids[i].paused && vids[i].muted) {
        try { vids[i].pause(); } catch (e) {}
      }
    }
  });
})();
)JS";

} // namespace

AdBlockWin::AdBlockWin(const std::string& config_dir) {
    domains_.reserve(kFastWinAdDomains.size() + 8);
    for (const char* d : kFastWinAdDomains) {
        domains_.push_back(utf8_to_wide(d));
    }
    load_custom_domains((fs::path(config_dir) / "adblock_custom.txt").string());
}

void AdBlockWin::load_custom_domains(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t s = line.find_first_not_of(" \t");
        if (s == std::string::npos || line[s] == '#') continue;
        size_t e = line.find_last_not_of(" \t");
        std::string dom = line.substr(s, e - s + 1);
        if (!dom.empty()) domains_.push_back(utf8_to_wide(dom));
    }
}

void AdBlockWin::attach_to_webview(ICoreWebView2Environment* env,
                                   ICoreWebView2* webview,
                                   bool enabled,
                                   bool /*eco_mode*/) const {
    if (!env || !webview) return;

    enabled_flag_->store(enabled, std::memory_order_relaxed);

    // L1: Built-in Edge Tracking Prevention (STRICT) runs natively in C++ network thread (zero IPC!)
    ComPtr<ICoreWebView2_13> wv13;
    if (SUCCEEDED(webview->QueryInterface(IID_PPV_ARGS(&wv13)))) {
        ComPtr<ICoreWebView2Profile> profile;
        if (SUCCEEDED(wv13->get_Profile(&profile)) && profile) {
            ComPtr<ICoreWebView2Profile3> profile3;
            if (SUCCEEDED(profile.As(&profile3))) {
                profile3->put_PreferredTrackingPreventionLevel(
                    enabled ? COREWEBVIEW2_TRACKING_PREVENTION_LEVEL_STRICT
                            : COREWEBVIEW2_TRACKING_PREVENTION_LEVEL_BALANCED);
            }
        }
    }

    // One-shot cosmetic hiding + lazy media script (no continuous MutationObserver)
    webview->AddScriptToExecuteOnDocumentCreated(kWinEcoAndCosmeticScript, nullptr);

    // L2: Fast 12-domain display-ad filter (1 wildcard per domain -> 10x fewer COM IPC calls!).
    // Registered unconditionally and gated by shared enabled_flag_ so live toggles apply
    // immediately to already-open tabs as well as newly created tabs.
    for (const auto& dom : domains_) {
        std::wstring pat = L"*://*" + dom + L"/*";
        webview->AddWebResourceRequestedFilter(pat.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    }

    ComPtr<ICoreWebView2Environment> env_ref(env);
    auto flag = enabled_flag_;
    EventRegistrationToken tok{};
    webview->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [env_ref, flag](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                if (!flag->load(std::memory_order_relaxed)) {
                    return S_OK;
                }
                COREWEBVIEW2_WEB_RESOURCE_CONTEXT ctx = COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL;
                args->get_ResourceContext(&ctx);
                if (ctx == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT) {
                    return S_OK;
                }
                ComPtr<ICoreWebView2WebResourceResponse> resp;
                if (SUCCEEDED(env_ref->CreateWebResourceResponse(
                        nullptr, 200, L"OK", L"Content-Type: text/plain", &resp)) && resp) {
                    args->put_Response(resp.Get());
                }
                return S_OK;
            }).Get(),
        &tok);
}

} // namespace zenlite::win
