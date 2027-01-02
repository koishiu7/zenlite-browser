#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include "shell_window.hpp"
#include "win_utils.hpp"
#include "../core/utils.hpp"

#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {

std::string get_profiles_base_dir() {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw) {
        std::wstring ws(raw);
        CoTaskMemFree(raw);
        return (fs::path(ws) / L"ZenLite" / L"Profiles").string();
    }
    return (fs::temp_directory_path() / "ZenLiteProfiles").string();
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool new_instance = false;
    bool incognito = false;
    std::string profile_name;
    std::string initial_url;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--new-instance") {
                new_instance = true;
            } else if (arg == L"--incognito" || arg == L"--private") {
                incognito = true;
                new_instance = true;
            } else if (arg.rfind(L"--profile=", 0) == 0) {
                profile_name = zenlite::sanitize_download_filename(zenlite::win::wide_to_utf8(arg.substr(10)));
                new_instance = true;
            } else if (initial_url.empty() && !arg.empty() && arg[0] != L'-') {
                initial_url = zenlite::win::wide_to_utf8(arg);
            }
        }
        LocalFree(argv);
    }

    HANDLE single_mutex = nullptr;
    if (!new_instance) {
        single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\ZenLiteBrowserSingleInstance");
        if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(zenlite::win::ShellWindow::kWindowClass, nullptr);
            if (existing) {
                if (!initial_url.empty()) {
                    COPYDATASTRUCT cds{};
                    cds.dwData = zenlite::win::kCopyDataOpenUrl;
                    cds.cbData = static_cast<DWORD>(initial_url.size() + 1);
                    cds.lpData = const_cast<char*>(initial_url.c_str());
                    SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
                } else {
                    if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
                    SetForegroundWindow(existing);
                }
            }
            CloseHandle(single_mutex);
            if (SUCCEEDED(com_hr)) CoUninitialize();
            return 0;
        }
    }

    // Isolate WebView2 & session storage for --new-instance / --profile=<name>
    std::string profile_root;
    bool persist_session = true;
    bool cleanup_on_exit = false;
    if (incognito) {
        profile_root = (fs::path(get_profiles_base_dir()) / ("incognito_" + std::to_string(GetCurrentProcessId()))).string();
        persist_session = false;
        cleanup_on_exit = true;
    } else if (!profile_name.empty()) {
        profile_root = (fs::path(get_profiles_base_dir()) / profile_name).string();
        persist_session = true;
    } else if (new_instance) {
        profile_root = (fs::path(get_profiles_base_dir()) / ("inst_" + std::to_string(GetCurrentProcessId()))).string();
        persist_session = false;
        cleanup_on_exit = true;
    }

    int exit_code = 0;
    {
        zenlite::win::ShellWindow win(hInstance, profile_root, persist_session, cleanup_on_exit, incognito);
        if (win.create(initial_url)) {
            win.show(nCmdShow);
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            exit_code = static_cast<int>(msg.wParam);
        } else {
            exit_code = 1;
        }
    }

    if (single_mutex) CloseHandle(single_mutex);
    if (SUCCEEDED(com_hr)) CoUninitialize();
    return exit_code;
}
