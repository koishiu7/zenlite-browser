#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zenlite::win {

struct WinMemorySnapshot {
    double host_mb = 0.0;
    double webview_mb = 0.0;
    double total_browser_mb = 0.0;
    int webview_process_count = 0;

    double sys_total_mb = 0.0;
    double sys_available_mb = 0.0;
    double sys_used_percent = 0.0;
    double sys_commit_percent = 0.0;
    bool low_memory_event = false;

    // Per-PID Private Working Set (or PrivateUsage fallback) in MB
    std::unordered_map<DWORD, double> pid_mb;
};

class MemorySamplerWin {
public:
    MemorySamplerWin();
    ~MemorySamplerWin();

    MemorySamplerWin(const MemorySamplerWin&) = delete;
    MemorySamplerWin& operator=(const MemorySamplerWin&) = delete;

    // Samples host process + given WebView2 child PIDs + GlobalMemoryStatusEx + LowMemory notification.
    // Safe to run on a worker thread.
    WinMemorySnapshot sample(const std::vector<DWORD>& webview_pids) const;

    // Returns OS LowMemoryResourceNotification handle (may be nullptr if unavailable).
    HANDLE low_memory_handle() const { return low_mem_handle_; }

    // Checks non-blocking whether Windows currently signals low memory pressure.
    bool is_os_low_memory() const;

    // Trims host process working set (EmptyWorkingSet).
    static void trim_host_working_set();

    // Trims host + WebView2 child process working sets (EmptyWorkingSet) to reclaim clean/stale pages immediately.
    static void trim_working_sets(const std::vector<DWORD>& webview_pids);

private:
    HANDLE low_mem_handle_ = nullptr;
    static double query_process_mb(DWORD pid);
};

} // namespace zenlite::win
