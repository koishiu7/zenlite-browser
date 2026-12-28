#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wrl.h>
#include <WebView2.h>

#include "../core/storage.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace zenlite::win {

struct WebViewProcessSnapshot {
    std::vector<DWORD> all_pids;
    // Map renderer PID -> list of source URIs currently hosted in that renderer
    std::unordered_map<DWORD, std::vector<std::string>> renderer_uris;
};

// Manages lazy WebView2 Environment lifecycle:
// - Starts with ZERO msedgewebview2.exe processes until first real web URL is opened.
// - Supports T3 full engine stop when all tabs are NTP/Discarded.
class EngineManager {
public:
    EngineManager(const std::string& data_dir);
    ~EngineManager();

    bool is_ready() const { return env_ != nullptr; }
    bool is_initializing() const { return initializing_; }
    ICoreWebView2Environment* environment() const { return env_.Get(); }

    static bool is_runtime_installed(std::wstring* version_out = nullptr);

    // Lazily initializes WebView2 Environment (with profile-tuned low-RAM flags + clean fallback).
    void ensure_initialized(MemoryProfile profile,
                            std::function<void(HRESULT, ICoreWebView2Environment*)> on_ready);

    // T3 Engine Stop: releases Environment so WebView2 browser/GPU/network processes exit cleanly.
    void stop_engine();

    // Queries live WebView2 process list & Frame->PID mapping via Environment13 (or fallback Env8).
    void query_processes(std::function<void(WebViewProcessSnapshot)> on_done) const;

    void set_on_engine_exited(std::function<void()> cb) { on_engine_exited_ = std::move(cb); }

private:
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::wstring user_data_folder_;
    Microsoft::WRL::ComPtr<ICoreWebView2Environment> env_;
    EventRegistrationToken exited_token_{};
    bool has_exited_token_ = false;
    bool initializing_ = false;
    std::vector<std::function<void(HRESULT, ICoreWebView2Environment*)>> pending_callbacks_;
    std::function<void()> on_engine_exited_;

    void start_create(MemoryProfile profile, bool with_extra_args);
};

} // namespace zenlite::win
