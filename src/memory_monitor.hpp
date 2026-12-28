#pragma once

#include <cstdint>
#include <string>

namespace zenlite {

struct MemorySnapshot {
    uint64_t ui_pss_kb = 0;
    uint64_t ui_rss_kb = 0;
    uint64_t web_pss_kb = 0;
    uint64_t web_rss_kb = 0;
    uint64_t total_pss_kb = 0;
    uint64_t total_rss_kb = 0;
    int child_process_count = 0;

    // System-wide RAM telemetry from /proc/meminfo for OOM protection
    uint64_t sys_total_kb = 0;
    uint64_t sys_available_kb = 0;

    double total_pss_mb() const { return static_cast<double>(total_pss_kb) / 1024.0; }
    double total_rss_mb() const { return static_cast<double>(total_rss_kb) / 1024.0; }
    double ui_pss_mb() const { return static_cast<double>(ui_pss_kb) / 1024.0; }
    double web_pss_mb() const { return static_cast<double>(web_pss_kb) / 1024.0; }
    double sys_total_mb() const { return static_cast<double>(sys_total_kb) / 1024.0; }
    double sys_available_mb() const { return static_cast<double>(sys_available_kb) / 1024.0; }
    double sys_used_percent() const {
        if (sys_total_kb == 0) return 0.0;
        uint64_t used = (sys_total_kb > sys_available_kb) ? (sys_total_kb - sys_available_kb) : 0;
        return (static_cast<double>(used) * 100.0) / static_cast<double>(sys_total_kb);
    }
};

// Reads accurate Linux /proc/<pid>/smaps_rollup (PSS/RSS) for this process
// and all descendant WebKit processes (WebProcess, NetworkProcess, GPUProcess),
// plus /proc/meminfo system RAM availability. Safe to call from a worker thread.
MemorySnapshot sample_memory_usage();

// Returns freed glibc heap pages back to the OS kernel immediately.
void trim_heap_memory();

// Formats MB nicely (e.g. "48 MB" or "1.20 GB")
std::string format_memory_mb(double mb);

} // namespace zenlite
