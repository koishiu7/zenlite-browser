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

    double total_pss_mb() const { return static_cast<double>(total_pss_kb) / 1024.0; }
    double total_rss_mb() const { return static_cast<double>(total_rss_kb) / 1024.0; }
    double ui_pss_mb() const { return static_cast<double>(ui_pss_kb) / 1024.0; }
    double web_pss_mb() const { return static_cast<double>(web_pss_kb) / 1024.0; }
};

// Reads accurate Linux /proc/<pid>/smaps_rollup (PSS/RSS) for this process
// and all descendant WebKit processes (WebProcess, NetworkProcess, GPUProcess).
MemorySnapshot sample_memory_usage();

// Returns freed glibc heap pages back to the OS kernel immediately.
void trim_heap_memory();

// Formats MB nicely (e.g. "48 MB" or "1.2 GB")
std::string format_memory_mb(double mb);

} // namespace zenlite
