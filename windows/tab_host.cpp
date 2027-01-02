#include "tab_host.hpp"
#include "win_utils.hpp"
#include "../core/utils.hpp"

#include <shlobj.h>
#include <algorithm>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace zenlite::win {

namespace {

std::wstring get_downloads_dir() {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &raw)) && raw) {
        std::wstring res(raw);
        CoTaskMemFree(raw);
        return res;
    }
    return L".";
}

} // namespace

TabHost::TabHost(int tab_id, int ws_id, const std::string& initial_url,
                 const std::string& title_override, bool is_pinned)
    : id(tab_id),
      workspace_id(ws_id),
      url(initial_url.empty() ? kNewTabUrl : initial_url),
      title(!title_override.empty() ? title_override : (url == kNewTabUrl ? "新标签页" : url)),
      pinned(is_pinned),
      last_active_sec(static_cast<int64_t>(std::time(nullptr))) {
    if (url == kNewTabUrl) {
        state = TabLifecycleState::Ntp;
    } else {
        state = TabLifecycleState::Discarded;
        ghost_history.push(url, title, 0);
    }
}

TabHost::~TabHost() {
    *alive_ = false;
    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    webview_.Reset();
}

void TabHost::attach_and_load(HWND parent_hwnd,
                              RECT bounds,
                              ICoreWebView2Environment* env,
                              const AdBlockWin& adblock,
                              const std::vector<UserScriptMeta>& userscripts,
                              bool adblock_enabled,
                              bool eco_mode,
                              bool dark_mode,
                              bool incognito,
                              bool visible,
                              const TabCallbacks& callbacks) {
    last_bounds_ = bounds;
    pending_visible_ = visible;

    if (url == kNewTabUrl) {
        state = TabLifecycleState::Ntp;
        return;
    }

    if (controller_ && webview_) {
        if (state == TabLifecycleState::Frozen) {
            resume(visible);
        } else {
            set_bounds(bounds);
            set_visible(visible);
        }
        return;
    }

    if (!env || creating_) return;
    creating_ = true;
    is_loading = true;

    ComPtr<ICoreWebView2Environment> env_ref(env);
    TabCallbacks cbs = callbacks;
    auto alive = alive_;
    std::vector<UserScriptMeta> scripts_copy = userscripts;

    auto on_ctrl_ready = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [this, alive, parent_hwnd, env_ref, adblock_enabled, eco_mode, dark_mode, incognito, cbs,
         scripts_copy = std::move(scripts_copy), &adblock](
            HRESULT hr, ICoreWebView2Controller* ctrl) -> HRESULT {
            if (!*alive) {
                if (ctrl) ctrl->Close();
                return S_OK;
            }
            creating_ = false;
            if (FAILED(hr) || !ctrl) {
                is_loading = false;
                if (cbs.on_toast) cbs.on_toast("WebView2 创建失败，请检查运行时");
                if (cbs.on_state_changed) cbs.on_state_changed(id);
                return S_OK;
            }

            controller_ = ctrl;
            controller_->get_CoreWebView2(&webview_);
            state = TabLifecycleState::Active;
            last_active_sec = static_cast<int64_t>(std::time(nullptr));

            // Configure low-bloat settings + built-in secure password autosave (disabled in incognito)
            ComPtr<ICoreWebView2Settings> settings;
            if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
                settings->put_IsStatusBarEnabled(FALSE);
                settings->put_AreDefaultContextMenusEnabled(TRUE);
                settings->put_AreDevToolsEnabled(TRUE);
                settings->put_IsZoomControlEnabled(TRUE);

                ComPtr<ICoreWebView2Settings4> s4;
                if (SUCCEEDED(settings.As(&s4))) {
                    s4->put_IsPasswordAutosaveEnabled(incognito ? FALSE : TRUE);
                    s4->put_IsGeneralAutofillEnabled(incognito ? FALSE : TRUE);
                }
                ComPtr<ICoreWebView2Settings5> s5;
                if (SUCCEEDED(settings.As(&s5))) {
                    s5->put_IsPinchZoomEnabled(TRUE);
                }
            }

            // Match dark/light background before first paint
            ComPtr<ICoreWebView2Controller2> ctrl2;
            if (SUCCEEDED(controller_.As(&ctrl2))) {
                COREWEBVIEW2_COLOR bg = dark_mode ? COREWEBVIEW2_COLOR{255, 14, 16, 23}
                                                  : COREWEBVIEW2_COLOR{255, 245, 247, 251};
                ctrl2->put_DefaultBackgroundColor(bg);
            }
            ComPtr<ICoreWebView2_13> wv13;
            if (SUCCEEDED(webview_.As(&wv13))) {
                ComPtr<ICoreWebView2Profile> prof;
                if (SUCCEEDED(wv13->get_Profile(&prof)) && prof) {
                    prof->put_PreferredColorScheme(
                        dark_mode ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK
                                  : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);
                }
            }

            controller_->put_ZoomFactor(zoom_factor);
            controller_->put_Bounds(last_bounds_);
            controller_->put_IsVisible(pending_visible_ ? TRUE : FALSE);

            // Attach 3-layer AdBlock + lightweight one-shot media script
            adblock.attach_to_webview(env_ref.Get(), webview_.Get(), adblock_enabled, eco_mode);

            // Inject lightweight UserScripts from config_dir/userscripts/*.js
            for (const auto& us : scripts_copy) {
                std::string wrapped = wrap_userscript_for_webview(us, /*emit_ready_guard=*/true);
                webview_->AddScriptToExecuteOnDocumentCreated(utf8_to_wide(wrapped).c_str(), nullptr);
            }

            // Wire core WebView2 events (all guarded by alive_ against post-close callbacks)
            EventRegistrationToken tok{};

            // Explicit Permission Request Prompt (Camera / Microphone / Notifications / Geolocation / Clipboard)
            webview_->add_PermissionRequested(
                Callback<ICoreWebView2PermissionRequestedEventHandler>(
                    [alive, parent_hwnd](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                        if (!*alive) return S_OK;
                        COREWEBVIEW2_PERMISSION_KIND kind{};
                        args->get_PermissionKind(&kind);
                        const wchar_t* perm_label = nullptr;
                        switch (kind) {
                            case COREWEBVIEW2_PERMISSION_KIND_MICROPHONE:
                                perm_label = L"麦克风";
                                break;
                            case COREWEBVIEW2_PERMISSION_KIND_CAMERA:
                                perm_label = L"摄像头";
                                break;
                            case COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION:
                                perm_label = L"地理位置";
                                break;
                            case COREWEBVIEW2_PERMISSION_KIND_NOTIFICATIONS:
                                perm_label = L"发送桌面通知";
                                break;
                            case COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ:
                                perm_label = L"读取剪贴板";
                                break;
                            default:
                                return S_OK; // Let WebView2 handle non-interactive kinds
                        }
                        LPWSTR raw_uri = nullptr;
                        std::wstring site = L"当前网站";
                        if (SUCCEEDED(args->get_Uri(&raw_uri)) && raw_uri) {
                            site = raw_uri;
                            CoTaskMemFree(raw_uri);
                        }
                        std::wstring msg = site + L"\n\n请求访问权限：「" + perm_label + L"」\n是否允许？";
                        int ans = MessageBoxW(parent_hwnd, msg.c_str(), L"ZenLite 站点权限请求",
                                              MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
                        args->put_State(ans == IDYES ? COREWEBVIEW2_PERMISSION_STATE_ALLOW
                                                     : COREWEBVIEW2_PERMISSION_STATE_DENY);
                        return S_OK;
                    }).Get(),
                &tok);

                webview_->add_SourceChanged(
                    Callback<ICoreWebView2SourceChangedEventHandler>(
                        [this, alive, cbs](ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                            if (!*alive) return S_OK;
                            LPWSTR src = nullptr;
                            if (SUCCEEDED(sender->get_Source(&src)) && src) {
                                std::string u = wide_cstr_to_utf8(src);
                                CoTaskMemFree(src);
                                if (!u.empty() && u != "about:blank") {
                                    url = u;
                                    if (!navigating_from_ghost_) {
                                        ghost_history.push(url, title, 0);
                                    }
                                    navigating_from_ghost_ = false;
                                }
                            }
                            if (cbs.on_state_changed) cbs.on_state_changed(id);
                            return S_OK;
                        }).Get(),
                    &tok);

                webview_->add_DocumentTitleChanged(
                    Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
                        [this, alive, cbs](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                            if (!*alive) return S_OK;
                            LPWSTR t = nullptr;
                            if (SUCCEEDED(sender->get_DocumentTitle(&t)) && t) {
                                std::string utf8 = wide_cstr_to_utf8(t);
                                CoTaskMemFree(t);
                                if (!utf8.empty()) {
                                    title = utf8;
                                    ghost_history.update_current_title(title);
                                }
                            }
                            if (cbs.on_state_changed) cbs.on_state_changed(id);
                            return S_OK;
                        }).Get(),
                    &tok);

                webview_->add_NavigationStarting(
                    Callback<ICoreWebView2NavigationStartingEventHandler>(
                        [this, alive, cbs](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) -> HRESULT {
                            if (!*alive) return S_OK;
                            is_loading = true;
                            if (cbs.on_state_changed) cbs.on_state_changed(id);
                            return S_OK;
                        }).Get(),
                    &tok);

                webview_->add_NavigationCompleted(
                    Callback<ICoreWebView2NavigationCompletedEventHandler>(
                        [this, alive, cbs](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                            if (!*alive) return S_OK;
                            is_loading = false;
                            LPWSTR src = nullptr;
                            if (SUCCEEDED(sender->get_Source(&src)) && src) {
                                std::string u = wide_cstr_to_utf8(src);
                                CoTaskMemFree(src);
                                if (!u.empty() && u != "about:blank") url = u;
                            }
                            restore_scroll_if_needed();
                            if (cbs.on_navigation_finished) cbs.on_navigation_finished(id, url, title);
                            if (cbs.on_state_changed) cbs.on_state_changed(id);
                            return S_OK;
                        }).Get(),
                    &tok);

                webview_->add_NewWindowRequested(
                    Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                        [alive, cbs](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                            if (!*alive) return S_OK;
                            LPWSTR uri = nullptr;
                            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                                std::string u = wide_cstr_to_utf8(uri);
                                CoTaskMemFree(uri);
                                if (!u.empty() && cbs.on_new_tab_requested) {
                                    args->put_Handled(TRUE);
                                    cbs.on_new_tab_requested(u);
                                }
                            }
                            return S_OK;
                        }).Get(),
                    &tok);

                webview_->add_ContainsFullScreenElementChanged(
                    Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
                        [alive, cbs](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                            if (!*alive) return S_OK;
                            BOOL fs = FALSE;
                            sender->get_ContainsFullScreenElement(&fs);
                            if (cbs.on_fullscreen_changed) cbs.on_fullscreen_changed(fs != FALSE);
                            return S_OK;
                        }).Get(),
                    &tok);

                // Auto-recover from Renderer/GPU/Browser process crashes (prevents permanent black screen!)
                webview_->add_ProcessFailed(
                    Callback<ICoreWebView2ProcessFailedEventHandler>(
                        [this, alive, cbs](ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                            if (!*alive) return S_OK;
                            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                            args->get_ProcessFailedKind(&kind);
                            if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
                                discard();
                                if (cbs.on_toast) cbs.on_toast("⚠ WebView2 进程已重启，点击标签即可恢复");
                            } else if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_GPU_PROCESS_EXITED) {
                                // Kick D3D compositor swapchain repaint
                                if (controller_ && pending_visible_) {
                                    RECT b = last_bounds_;
                                    if (b.right - b.left > 4) {
                                        RECT nudged = b;
                                        nudged.right -= 1;
                                        controller_->put_Bounds(nudged);
                                        controller_->put_Bounds(b);
                                    }
                                    controller_->NotifyParentWindowPositionChanged();
                                }
                            } else {
                                // Renderer exited or unresponsive -> reload cleanly
                                if (sender && pending_visible_) sender->Reload();
                                if (cbs.on_toast) cbs.on_toast("⚠ 页面渲染进程异常，已自动重新加载");
                            }
                            if (cbs.on_state_changed) cbs.on_state_changed(id);
                            return S_OK;
                        }).Get(),
                    &tok);

                // Audio tracking (ICoreWebView2_8)
                ComPtr<ICoreWebView2_8> wv8;
                if (SUCCEEDED(webview_.As(&wv8))) {
                    wv8->put_IsMuted(muted ? TRUE : FALSE);
                    wv8->add_IsDocumentPlayingAudioChanged(
                        Callback<ICoreWebView2IsDocumentPlayingAudioChangedEventHandler>(
                            [this, alive, cbs](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                                if (!*alive) return S_OK;
                                ComPtr<ICoreWebView2_8> s8;
                                if (SUCCEEDED(sender->QueryInterface(IID_PPV_ARGS(&s8)))) {
                                    BOOL playing = FALSE;
                                    s8->get_IsDocumentPlayingAudio(&playing);
                                    playing_audio = (playing != FALSE);
                                }
                                if (cbs.on_state_changed) cbs.on_state_changed(id);
                                return S_OK;
                            }).Get(),
                        &tok);
                }

                // Sanitized Downloads (ICoreWebView2_4) -> prevents path traversal!
                ComPtr<ICoreWebView2_4> wv4;
                if (SUCCEEDED(webview_.As(&wv4))) {
                    wv4->add_DownloadStarting(
                        Callback<ICoreWebView2DownloadStartingEventHandler>(
                            [this, alive, cbs](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                                if (!*alive) return S_OK;
                                LPWSTR suggested = nullptr;
                                std::string fname = "download.bin";
                                if (SUCCEEDED(args->get_ResultFilePath(&suggested)) && suggested) {
                                    fname = sanitize_download_filename(wide_cstr_to_utf8(suggested));
                                    CoTaskMemFree(suggested);
                                }
                                fs::path dl_dir(get_downloads_dir());
                                std::error_code ec;
                                fs::create_directories(dl_dir, ec);
                                fs::path base(utf8_to_wide(fname));
                                fs::path dest = dl_dir / base;
                                int suffix = 1;
                                while (fs::exists(dest)) {
                                    dest = dl_dir / (base.stem().wstring() + L"_" +
                                                     std::to_wstring(suffix++) + base.extension().wstring());
                                }
                                args->put_ResultFilePath(dest.c_str());
                                // Keep WebView2's built-in lightweight Download Dialog visible (zero extra host RAM)
                                // so the user gets live progress, cancel, "Open file", and "Show in folder".
                                has_active_download = true;
                                std::string dl_name = wide_to_utf8(dest.filename().wstring());
                                std::string dl_path = wide_to_utf8(dest.wstring());
                                if (cbs.on_download_event) cbs.on_download_event(dl_name, dl_path, false, false);
                                if (cbs.on_toast) {
                                    cbs.on_toast("↓ 开始下载: " + dl_name + " → Downloads");
                                }

                                ComPtr<ICoreWebView2DownloadOperation> op;
                                if (SUCCEEDED(args->get_DownloadOperation(&op)) && op) {
                                    EventRegistrationToken dtok{};
                                    op->add_StateChanged(
                                        Callback<ICoreWebView2StateChangedEventHandler>(
                                            [this, alive, cbs, dl_name, dl_path](
                                                ICoreWebView2DownloadOperation* dop, IUnknown*) -> HRESULT {
                                                if (!*alive) return S_OK;
                                                COREWEBVIEW2_DOWNLOAD_STATE st = COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
                                                dop->get_State(&st);
                                                if (st != COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) {
                                                    has_active_download = false;
                                                    bool ok = (st == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED);
                                                    if (cbs.on_download_event) cbs.on_download_event(dl_name, dl_path, ok, !ok);
                                                    if (ok && cbs.on_toast) {
                                                        cbs.on_toast("✓ 下载完成: " + dl_name + " (已存至 Downloads)");
                                                    } else if (st == COREWEBVIEW2_DOWNLOAD_STATE_INTERRUPTED && cbs.on_toast) {
                                                        cbs.on_toast("⚠ 下载已中断或取消: " + dl_name);
                                                    }
                                                }
                                                return S_OK;
                                            }).Get(),
                                        &dtok);
                                }
                                return S_OK;
                            }).Get(),
                        &tok);
                }

                // Forward keyboard shortcuts from inside WebView2 to ShellWindow
                controller_->add_AcceleratorKeyPressed(
                    Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
                        [alive, cbs](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                            if (!*alive) return S_OK;
                            COREWEBVIEW2_KEY_EVENT_KIND kind{};
                            args->get_KeyEventKind(&kind);
                            if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN &&
                                kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) {
                                return S_OK;
                            }
                            UINT vkey = 0;
                            args->get_VirtualKey(&vkey);
                            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
                            if (cbs.on_accelerator && cbs.on_accelerator(vkey, ctrl, shift, alt)) {
                                args->put_Handled(TRUE);
                            }
                            return S_OK;
                        }).Get(),
                    &tok);

                // Navigate to target URL (or restore pending ghost scroll)
                if (const auto* cur = ghost_history.current()) {
                    pending_restore_scroll_y_ = cur->scroll_y;
                }
                std::string target = !pending_nav_url_.empty() ? pending_nav_url_ : url;
                pending_nav_url_.clear();
                webview_->Navigate(utf8_to_wide(target).c_str());

                if (cbs.on_state_changed) cbs.on_state_changed(id);
                return S_OK;
            });

    if (incognito) {
        ComPtr<ICoreWebView2Environment10> env10;
        if (SUCCEEDED(env->QueryInterface(IID_PPV_ARGS(&env10))) && env10) {
            ComPtr<ICoreWebView2ControllerOptions> opts;
            if (SUCCEEDED(env10->CreateCoreWebView2ControllerOptions(&opts)) && opts) {
                opts->put_IsInPrivateModeEnabled(TRUE);
                env10->CreateCoreWebView2ControllerWithOptions(parent_hwnd, opts.Get(), on_ctrl_ready.Get());
                return;
            }
        }
    }
    env->CreateCoreWebView2Controller(parent_hwnd, on_ctrl_ready.Get());
}

void TabHost::set_bounds(RECT bounds) {
    last_bounds_ = bounds;
    if (controller_) controller_->put_Bounds(bounds);
}

void TabHost::set_visible(bool visible) {
    pending_visible_ = visible;
    if (controller_) controller_->put_IsVisible(visible ? TRUE : FALSE);
}

void TabHost::notify_parent_position_changed() {
    if (controller_) controller_->NotifyParentWindowPositionChanged();
}

void TabHost::focus() {
    if (controller_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

bool TabHost::freeze(std::function<void()> on_state_changed) {
    if (!controller_ || !webview_ || state != TabLifecycleState::Active) return false;
    if (pending_visible_ || suspend_in_flight_) return false;
    if (playing_audio && !muted) return false;

    // Trigger immediate V8/Blink GC & cache purge before freezing so frozen RAM stays minimal.
    set_low_memory_target(true);
    capture_scroll_async();
    controller_->put_IsVisible(FALSE);
    pending_visible_ = false;

    ComPtr<ICoreWebView2_3> wv3;
    if (FAILED(webview_.As(&wv3))) return false;

    suspend_in_flight_ = true;
    resume_requested_while_suspending_ = false;

    auto alive = alive_;
    HRESULT hr = wv3->TrySuspend(
        Callback<ICoreWebView2TrySuspendCompletedHandler>(
            [this, alive, cb = std::move(on_state_changed)](HRESULT res, BOOL successful) -> HRESULT {
                if (!*alive) return S_OK;
                suspend_in_flight_ = false;

                // Critical race guard: if user switched back to this tab while TrySuspend
                // was in-flight, immediately resume and repaint instead of leaving it black!
                if (resume_requested_while_suspending_ || pending_visible_) {
                    resume_requested_while_suspending_ = false;
                    if (controller_ && webview_) {
                        state = TabLifecycleState::Frozen; // Force full Resume + repaint kick
                        resume(pending_visible_);
                    }
                    if (cb) cb();
                    return S_OK;
                }

                if (SUCCEEDED(res) && successful && controller_) {
                    state = TabLifecycleState::Frozen;
                    frozen_since_sec = static_cast<int64_t>(std::time(nullptr));
                } else if (controller_ && state == TabLifecycleState::Frozen) {
                    state = TabLifecycleState::Active;
                    frozen_since_sec = 0;
                }
                if (cb) cb();
                return S_OK;
            }).Get());
    if (FAILED(hr)) {
        suspend_in_flight_ = false;
        return false;
    }
    return true;
}

void TabHost::set_tracking_prevention(bool strict) {
    if (!webview_) return;
    ComPtr<ICoreWebView2_13> wv13;
    if (SUCCEEDED(webview_.As(&wv13))) {
        ComPtr<ICoreWebView2Profile> prof;
        if (SUCCEEDED(wv13->get_Profile(&prof)) && prof) {
            ComPtr<ICoreWebView2Profile3> prof3;
            if (SUCCEEDED(prof.As(&prof3))) {
                prof3->put_PreferredTrackingPreventionLevel(
                    strict ? COREWEBVIEW2_TRACKING_PREVENTION_LEVEL_STRICT
                           : COREWEBVIEW2_TRACKING_PREVENTION_LEVEL_BALANCED);
            }
        }
    }
}

void TabHost::resume(bool make_visible) {
    if (!controller_ || !webview_) return;
    pending_visible_ = make_visible;

    if (suspend_in_flight_) {
        resume_requested_while_suspending_ = true;
    }

    bool was_suspended = (state == TabLifecycleState::Frozen);
    ComPtr<ICoreWebView2_3> wv3;
    if (SUCCEEDED(webview_.As(&wv3))) {
        BOOL is_susp = FALSE;
        if (SUCCEEDED(wv3->get_IsSuspended(&is_susp)) && is_susp) {
            was_suspended = true;
            wv3->Resume();
        }
    }

    state = TabLifecycleState::Active;
    frozen_since_sec = 0;

    if (low_memory_target_) {
        set_low_memory_target(false);
    }
    last_active_sec = static_cast<int64_t>(std::time(nullptr));

    // Set visibility AFTER Resume() per Microsoft WebView2 lifecycle docs, then kick D3D compositor
    set_bounds(last_bounds_);
    set_visible(make_visible);
    if (make_visible) {
        if (was_suspended && (last_bounds_.right - last_bounds_.left > 4)) {
            RECT nudged = last_bounds_;
            nudged.right -= 1;
            controller_->put_Bounds(nudged);
            controller_->put_Bounds(last_bounds_);
        }
        controller_->NotifyParentWindowPositionChanged();
    }
}

void TabHost::set_low_memory_target(bool low) {
    if (!webview_ || state == TabLifecycleState::Frozen) return;
    ComPtr<ICoreWebView2_19> wv19;
    if (SUCCEEDED(webview_.As(&wv19))) {
        wv19->put_MemoryUsageTargetLevel(
            low ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
                : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
        low_memory_target_ = low;
    }
}

bool TabHost::discard() {
    if (!controller_ && !webview_) {
        if (url != kNewTabUrl) state = TabLifecycleState::Discarded;
        return false;
    }
    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    webview_.Reset();
    creating_ = false;
    suspend_in_flight_ = false;
    resume_requested_while_suspending_ = false;
    is_loading = false;
    playing_audio = false;
    low_memory_target_ = false;
    estimated_mb = 0.0;
    frozen_since_sec = 0;
    state = (url == kNewTabUrl) ? TabLifecycleState::Ntp : TabLifecycleState::Discarded;
    return true;
}

void TabHost::navigate(const std::string& target_url) {
    url = target_url;
    if (url == kNewTabUrl) {
        discard();
        title = "新标签页";
        ghost_history.clear();
        state = TabLifecycleState::Ntp;
        return;
    }
    if (webview_) {
        if (state == TabLifecycleState::Frozen) resume(pending_visible_);
        webview_->Navigate(utf8_to_wide(url).c_str());
    } else if (creating_) {
        pending_nav_url_ = url;
    }
}

bool TabHost::can_go_back() const {
    if (webview_) {
        BOOL can = FALSE;
        webview_->get_CanGoBack(&can);
        if (can) return true;
    }
    return ghost_history.can_go_back();
}

bool TabHost::can_go_forward() const {
    if (webview_) {
        BOOL can = FALSE;
        webview_->get_CanGoForward(&can);
        if (can) return true;
    }
    return ghost_history.can_go_forward();
}

void TabHost::go_back() {
    if (webview_) {
        BOOL can = FALSE;
        webview_->get_CanGoBack(&can);
        if (can) {
            navigating_from_ghost_ = true;
            ghost_history.step_back();
            webview_->GoBack();
            return;
        }
    }
    if (const auto* item = ghost_history.step_back()) {
        navigating_from_ghost_ = true;
        pending_restore_scroll_y_ = item->scroll_y;
        url = item->url;
        if (webview_) webview_->Navigate(utf8_to_wide(item->url).c_str());
    }
}

void TabHost::go_forward() {
    if (webview_) {
        BOOL can = FALSE;
        webview_->get_CanGoForward(&can);
        if (can) {
            navigating_from_ghost_ = true;
            ghost_history.step_forward();
            webview_->GoForward();
            return;
        }
    }
    if (const auto* item = ghost_history.step_forward()) {
        navigating_from_ghost_ = true;
        pending_restore_scroll_y_ = item->scroll_y;
        url = item->url;
        if (webview_) webview_->Navigate(utf8_to_wide(item->url).c_str());
    }
}

void TabHost::reload_or_stop() {
    if (!webview_) return;
    if (is_loading) webview_->Stop();
    else webview_->Reload();
}

void TabHost::toggle_mute() {
    muted = !muted;
    if (webview_) {
        ComPtr<ICoreWebView2_8> wv8;
        if (SUCCEEDED(webview_.As(&wv8))) {
            wv8->put_IsMuted(muted ? TRUE : FALSE);
        }
    }
}

void TabHost::adjust_zoom(double delta, bool reset) {
    zoom_factor = reset ? 1.0 : std::clamp(zoom_factor + delta, 0.5, 2.5);
    if (controller_) controller_->put_ZoomFactor(zoom_factor);
}

void TabHost::open_devtools() {
    if (webview_) webview_->OpenDevToolsWindow();
}

bool TabHost::open_downloads_dialog() {
    if (!webview_) return false;
    ComPtr<ICoreWebView2_9> wv9;
    if (SUCCEEDED(webview_.As(&wv9))) {
        return SUCCEEDED(wv9->OpenDefaultDownloadDialog());
    }
    return false;
}

std::wstring TabHost::downloads_dir() {
    return get_downloads_dir();
}

void TabHost::find_in_page(const std::string& query, bool backward) {
    if (!webview_ || query.empty()) return;
    std::string js = "window.find(" + json_escape(query) + ", false, " +
                     (backward ? "true" : "false") + ", true);";
    webview_->ExecuteScript(utf8_to_wide(js).c_str(), nullptr);
}

void TabHost::clear_find() {
    if (!webview_) return;
    webview_->ExecuteScript(L"window.getSelection && window.getSelection().removeAllRanges();", nullptr);
}

void TabHost::capture_scroll_async() {
    if (!webview_) return;
    auto alive = alive_;
    webview_->ExecuteScript(
        L"Math.round(window.scrollY || 0).toString()",
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [this, alive](HRESULT hr, LPCWSTR result) -> HRESULT {
                if (!*alive) return S_OK;
                if (SUCCEEDED(hr) && result) {
                    std::string s = wide_cstr_to_utf8(result);
                    s.erase(std::remove(s.begin(), s.end(), '"'), s.end());
                    int y = std::atoi(s.c_str());
                    if (y >= 0) ghost_history.update_current_scroll(y);
                }
                return S_OK;
            }).Get());
}

void TabHost::restore_scroll_if_needed() {
    if (!webview_ || pending_restore_scroll_y_ <= 0) return;
    int y = pending_restore_scroll_y_;
    pending_restore_scroll_y_ = 0;
    std::wstring js = L"window.scrollTo(0, " + std::to_wstring(y) + L");";
    webview_->ExecuteScript(js.c_str(), nullptr);
}

} // namespace zenlite::win
