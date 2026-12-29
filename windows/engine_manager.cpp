#include "engine_manager.hpp"
#include "win_utils.hpp"

#include <objbase.h>
#include <WebView2EnvironmentOptions.h>
#include <filesystem>

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;

namespace zenlite::win {

EngineManager::EngineManager(const std::string& data_dir) {
    fs::path p = fs::path(data_dir) / "EBWebView";
    std::error_code ec;
    fs::create_directories(p, ec);
    user_data_folder_ = utf8_to_wide(p.string());
}

EngineManager::~EngineManager() {
    alive_->store(false);
    stop_engine();
}

bool EngineManager::is_runtime_installed(std::wstring* version_out) {
    LPWSTR ver = nullptr;
    HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &ver);
    if (SUCCEEDED(hr) && ver) {
        if (version_out) *version_out = ver;
        CoTaskMemFree(ver);
        return true;
    }
    return false;
}

void EngineManager::ensure_initialized(MemoryProfile profile,
                                       std::function<void(HRESULT, ICoreWebView2Environment*)> on_ready) {
    if (env_) {
        if (on_ready) on_ready(S_OK, env_.Get());
        return;
    }
    if (on_ready) pending_callbacks_.push_back(std::move(on_ready));
    if (initializing_) return;

    initializing_ = true;
    start_create(profile, /*with_extra_args=*/true);
}

void EngineManager::start_create(MemoryProfile profile, bool with_extra_args) {
    auto options = Make<CoreWebView2EnvironmentOptions>();
    options->put_Language(L"zh-CN");
    options->put_AllowSingleSignOnUsingOSPrimaryAccount(FALSE);

    if (with_extra_args) {
        // Keep full V8 JIT & DNS/TLS preconnect for native Edge-class page load speed;
        // disable SmartScreen cloud URL stalls, throttle background JS timers quickly after load,
        // avoid GPU shader disk cache bloat, and cap HTTP disk cache size.
        std::wstring args =
            L"--disable-features=msSmartScreenProtection,msWebOOUI "
            L"--enable-features=QuickIntensiveWakeUpThrottlingAfterLoading "
            L"--disable-gpu-shader-disk-cache";
        if (profile == MemoryProfile::Extreme) {
            args += L" --disk-cache-size=33554432";
        } else if (profile == MemoryProfile::Balanced) {
            args += L" --disk-cache-size=67108864";
        }
        options->put_AdditionalBrowserArguments(args.c_str());
    }

    auto alive = alive_;
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_folder_.c_str(),
        options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, alive, profile, with_extra_args](HRESULT result, ICoreWebView2Environment* created_env) -> HRESULT {
                if (!alive->load()) return S_OK;
                if (FAILED(result) && with_extra_args) {
                    // Graceful fallback without AdditionalBrowserArguments
                    start_create(profile, false);
                    return S_OK;
                }

                initializing_ = false;
                if (SUCCEEDED(result) && created_env) {
                    env_ = created_env;
                    ComPtr<ICoreWebView2Environment5> env5;
                    if (SUCCEEDED(env_.As(&env5))) {
                        env5->add_BrowserProcessExited(
                            Callback<ICoreWebView2BrowserProcessExitedEventHandler>(
                                [this, alive](ICoreWebView2Environment*, ICoreWebView2BrowserProcessExitedEventArgs*) -> HRESULT {
                                    if (!alive->load()) return S_OK;
                                    env_.Reset();
                                    has_exited_token_ = false;
                                    if (on_engine_exited_) on_engine_exited_();
                                    return S_OK;
                                }).Get(),
                            &exited_token_);
                        has_exited_token_ = true;
                    }
                }

                auto cbs = std::move(pending_callbacks_);
                pending_callbacks_.clear();
                for (auto& cb : cbs) {
                    cb(result, env_.Get());
                }
                return S_OK;
            }).Get());

    if (FAILED(hr)) {
        if (with_extra_args) {
            start_create(profile, false);
            return;
        }
        initializing_ = false;
        auto cbs = std::move(pending_callbacks_);
        pending_callbacks_.clear();
        for (auto& cb : cbs) {
            cb(hr, nullptr);
        }
    }
}

void EngineManager::stop_engine() {
    if (!env_) return;
    if (has_exited_token_) {
        ComPtr<ICoreWebView2Environment5> env5;
        if (SUCCEEDED(env_.As(&env5))) {
            env5->remove_BrowserProcessExited(exited_token_);
        }
        has_exited_token_ = false;
    }
    env_.Reset();
}

void EngineManager::query_processes(std::function<void(WebViewProcessSnapshot)> on_done) const {
    if (!on_done) return;
    if (!env_) {
        on_done({});
        return;
    }

    // Prefer ICoreWebView2Environment13::GetProcessExtendedInfos for Renderer PID <-> Frame URI mapping
    ComPtr<ICoreWebView2Environment13> env13;
    if (SUCCEEDED(env_.As(&env13))) {
        HRESULT hr = env13->GetProcessExtendedInfos(
            Callback<ICoreWebView2GetProcessExtendedInfosCompletedHandler>(
                [on_done](HRESULT hr_res, ICoreWebView2ProcessExtendedInfoCollection* col) -> HRESULT {
                    WebViewProcessSnapshot snap;
                    if (SUCCEEDED(hr_res) && col) {
                        UINT32 count = 0;
                        col->get_Count(&count);
                        for (UINT32 i = 0; i < count; ++i) {
                            ComPtr<ICoreWebView2ProcessExtendedInfo> ext;
                            if (FAILED(col->GetValueAtIndex(i, &ext)) || !ext) continue;
                            ComPtr<ICoreWebView2ProcessInfo> info;
                            if (FAILED(ext->get_ProcessInfo(&info)) || !info) continue;
                            INT32 pid = 0;
                            info->get_ProcessId(&pid);
                            if (pid <= 0) continue;
                            DWORD dpid = static_cast<DWORD>(pid);
                            snap.all_pids.push_back(dpid);

                            COREWEBVIEW2_PROCESS_KIND kind = COREWEBVIEW2_PROCESS_KIND_BROWSER;
                            info->get_Kind(&kind);
                            if (kind == COREWEBVIEW2_PROCESS_KIND_RENDERER) {
                                ComPtr<ICoreWebView2FrameInfoCollection> frames;
                                if (SUCCEEDED(ext->get_AssociatedFrameInfos(&frames)) && frames) {
                                    ComPtr<ICoreWebView2FrameInfoCollectionIterator> it;
                                    if (SUCCEEDED(frames->GetIterator(&it)) && it) {
                                        BOOL has_cur = FALSE;
                                        it->get_HasCurrent(&has_cur);
                                        while (has_cur) {
                                            ComPtr<ICoreWebView2FrameInfo> fi;
                                            if (SUCCEEDED(it->GetCurrent(&fi)) && fi) {
                                                LPWSTR src = nullptr;
                                                if (SUCCEEDED(fi->get_Source(&src)) && src) {
                                                    snap.renderer_uris[dpid].push_back(wide_cstr_to_utf8(src));
                                                    CoTaskMemFree(src);
                                                }
                                            }
                                            BOOL moved = FALSE;
                                            it->MoveNext(&moved);
                                            has_cur = moved;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    on_done(std::move(snap));
                    return S_OK;
                }).Get());
        if (SUCCEEDED(hr)) return;
    }

    // Fallback to ICoreWebView2Environment8::GetProcessInfos
    WebViewProcessSnapshot snap;
    ComPtr<ICoreWebView2Environment8> env8;
    if (SUCCEEDED(env_.As(&env8))) {
        ComPtr<ICoreWebView2ProcessInfoCollection> col;
        if (SUCCEEDED(env8->GetProcessInfos(&col)) && col) {
            UINT32 count = 0;
            col->get_Count(&count);
            for (UINT32 i = 0; i < count; ++i) {
                ComPtr<ICoreWebView2ProcessInfo> info;
                if (SUCCEEDED(col->GetValueAtIndex(i, &info)) && info) {
                    INT32 pid = 0;
                    info->get_ProcessId(&pid);
                    if (pid > 0) snap.all_pids.push_back(static_cast<DWORD>(pid));
                }
            }
        }
    }
    on_done(std::move(snap));
}

} // namespace zenlite::win
