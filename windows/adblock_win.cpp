#include "adblock_win.hpp"
#include "win_utils.hpp"
#include "../core/adblock_domains.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace zenlite::win {

namespace {

constexpr const wchar_t* kWinEcoAndCosmeticScript = LR"JS(
(function() {
  if (window.__zenliteWinInit) return;
  window.__zenliteWinInit = true;

  // Cosmetic hiding of common ad slots
  try {
    var st = document.createElement('style');
    st.textContent = "iframe[src*='doubleclick'],iframe[src*='googlesyndication'],ins.adsbygoogle,div[id^='google_ads_'],div[id^='div-gpt-ad'],[data-ad-slot],.adsbygoogle{display:none!important;}";
    (document.head || document.documentElement).appendChild(st);
  } catch (e) {}

  function tuneImg(img) {
    if (!img || img.nodeType !== 1) return;
    if (!img.hasAttribute('loading')) img.setAttribute('loading', 'lazy');
    if (!img.hasAttribute('decoding')) img.setAttribute('decoding', 'async');
  }
  function tuneVideo(v) {
    if (!v || v.nodeType !== 1) return;
    if (v.paused && !v.autoplay && (!v.preload || v.preload === 'auto')) {
      v.preload = 'metadata';
    }
  }
  function applyLazy(root) {
    var scope = root || document;
    if (!scope.getElementsByTagName) return;
    var imgs = scope.getElementsByTagName('img');
    for (var i = 0; i < imgs.length; i++) tuneImg(imgs[i]);
    var vids = scope.getElementsByTagName('video');
    for (var j = 0; j < vids.length; j++) tuneVideo(vids[j]);
  }
  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', function() { applyLazy(document); }, { once: true });
  } else {
    applyLazy(document);
  }

  var pending = [];
  var timer = null;
  function flush() {
    timer = null;
    var batch = pending;
    pending = [];
    for (var i = 0; i < batch.length; i++) {
      var n = batch[i];
      if (!n || n.nodeType !== 1) continue;
      if (n.tagName === 'IMG') tuneImg(n);
      else if (n.tagName === 'VIDEO') tuneVideo(n);
      else applyLazy(n);
    }
  }
  if (typeof MutationObserver !== 'undefined' && document.documentElement) {
    var obs = new MutationObserver(function(muts) {
      if (pending.length > 200) return;
      for (var i = 0; i < muts.length; i++) {
        var added = muts[i].addedNodes;
        for (var j = 0; j < added.length; j++) {
          if (added[j].nodeType === 1) pending.push(added[j]);
        }
      }
      if (pending.length && !timer) timer = setTimeout(flush, 250);
    });
    obs.observe(document.documentElement, { childList: true, subtree: true });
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
    domains_.reserve(kBlockedAdDomains.size() + 16);
    for (const char* d : kBlockedAdDomains) {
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

    // L1: Enable built-in Edge Tracking Prevention (STRICT) via ICoreWebView2Profile3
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

    // Inject lightweight SPA memory-saver & cosmetic ad-hiding script
    webview->AddScriptToExecuteOnDocumentCreated(kWinEcoAndCosmeticScript, nullptr);

    if (!enabled) return;

    // L2: Register browser-process URL filters only for blocked ad/tracker domains
    // (non-matching requests incur ZERO IPC callback overhead!)
    for (const auto& dom : domains_) {
        std::wstring p1 = L"*://*." + dom + L"/*";
        std::wstring p2 = L"*://" + dom + L"/*";
        webview->AddWebResourceRequestedFilter(p1.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        webview->AddWebResourceRequestedFilter(p2.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    }

    ComPtr<ICoreWebView2Environment> env_ref(env);
    EventRegistrationToken tok{};
    webview->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [env_ref](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_WEB_RESOURCE_CONTEXT ctx = COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL;
                args->get_ResourceContext(&ctx);
                // Never block top-level document navigations if user deliberately visits a domain
                if (ctx == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT) {
                    return S_OK;
                }
                ComPtr<ICoreWebView2WebResourceResponse> resp;
                if (SUCCEEDED(env_ref->CreateWebResourceResponse(nullptr, 204, L"No Content", L"", &resp)) && resp) {
                    args->put_Response(resp.Get());
                }
                return S_OK;
            }).Get(),
        &tok);
}

} // namespace zenlite::win
