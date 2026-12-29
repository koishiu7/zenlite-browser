#include "memory_sampler_win.hpp"

#include <psapi.h>
#include <unordered_set>

namespace zenlite::win {

namespace {

// ABI-compatible definition of PROCESS_MEMORY_COUNTERS_EX2 (Win10/11 22H2+ Sep 2023 CU).
// Defined locally so compilation succeeds on any Windows SDK revision with graceful runtime fallback.
struct ZenProcessMemoryCountersEx2 {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivateUsage;
    SIZE_T PrivateWorkingSetSize;
    ULONG64 SharedCommitUsage;
};

} // namespace

MemorySamplerWin::MemorySamplerWin() {
    low_mem_handle_ = CreateMemoryResourceNotification(LowMemoryResourceNotification);
}

MemorySamplerWin::~MemorySamplerWin() {
    if (low_mem_handle_) {
        CloseHandle(low_mem_handle_);
        low_mem_handle_ = nullptr;
    }
}

bool MemorySamplerWin::is_os_low_memory() const {
    if (!low_mem_handle_) return false;
    BOOL low = FALSE;
    if (QueryMemoryResourceNotification(low_mem_handle_, &low)) {
        return low != FALSE;
    }
    return false;
}

double MemorySamplerWin::query_process_mb(DWORD pid) {
    HANDLE h = (pid == GetCurrentProcessId())
                   ? GetCurrentProcess()
                   : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!h) {
        h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    }
    if (!h) return 0.0;

    double mb = 0.0;
    ZenProcessMemoryCountersEx2 ex2{};
    ex2.cb = sizeof(ex2);
    if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&ex2), sizeof(ex2)) &&
        ex2.PrivateWorkingSetSize > 0) {
        mb = static_cast<double>(ex2.PrivateWorkingSetSize) / (1024.0 * 1024.0);
    } else {
        PROCESS_MEMORY_COUNTERS_EX ex{};
        ex.cb = sizeof(ex);
        if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&ex), sizeof(ex))) {
            SIZE_T bytes = (ex.PrivateUsage > 0) ? ex.PrivateUsage : ex.WorkingSetSize;
            mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        }
    }

    if (pid != GetCurrentProcessId()) {
        CloseHandle(h);
    }
    return mb;
}

WinMemorySnapshot MemorySamplerWin::sample(const std::vector<DWORD>& webview_pids) const {
    WinMemorySnapshot snap;
    DWORD self_pid = GetCurrentProcessId();
    snap.host_mb = query_process_mb(self_pid);
    snap.pid_mb[self_pid] = snap.host_mb;

    std::unordered_set<DWORD> seen;
    seen.insert(self_pid);
    for (DWORD pid : webview_pids) {
        if (pid == 0 || !seen.insert(pid).second) continue;
        double mb = query_process_mb(pid);
        if (mb > 0.0) {
            snap.pid_mb[pid] = mb;
            snap.webview_mb += mb;
            snap.webview_process_count++;
        }
    }
    snap.total_browser_mb = snap.host_mb + snap.webview_mb;

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        snap.sys_total_mb = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0);
        snap.sys_available_mb = static_cast<double>(ms.ullAvailPhys) / (1024.0 * 1024.0);
        snap.sys_used_percent = static_cast<double>(ms.dwMemoryLoad);
        if (ms.ullTotalPageFile > 0) {
            uint64_t committed = (ms.ullTotalPageFile > ms.ullAvailPageFile)
                                     ? (ms.ullTotalPageFile - ms.ullAvailPageFile)
                                     : 0;
            snap.sys_commit_percent =
                (static_cast<double>(committed) * 100.0) / static_cast<double>(ms.ullTotalPageFile);
        }
    }
    snap.low_memory_event = is_os_low_memory();
    return snap;
}

void MemorySamplerWin::trim_host_working_set() {
    K32EmptyWorkingSet(GetCurrentProcess());
}

void MemorySamplerWin::trim_working_sets(const std::vector<DWORD>& webview_pids) {
    K32EmptyWorkingSet(GetCurrentProcess());
    DWORD self_pid = GetCurrentProcessId();
    std::unordered_set<DWORD> seen;
    seen.insert(self_pid);
    for (DWORD pid : webview_pids) {
        if (pid == 0 || !seen.insert(pid).second) continue;
        HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            K32EmptyWorkingSet(h);
            CloseHandle(h);
        }
    }
}

} // namespace zenlite::win
