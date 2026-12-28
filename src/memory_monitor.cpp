#include "memory_monitor.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <malloc.h>
#include <queue>
#include <sstream>
#include <unordered_set>
#include <unistd.h>
#include <vector>

namespace zenlite {

namespace {

bool read_proc_mem(pid_t pid, uint64_t& pss_kb, uint64_t& rss_kb) {
    pss_kb = 0;
    rss_kb = 0;

    // Prefer smaps_rollup for accurate Proportional Set Size (PSS)
    std::string rollup_path = "/proc/" + std::to_string(pid) + "/smaps_rollup";
    std::ifstream rollup(rollup_path);
    if (rollup.is_open()) {
        std::string line;
        bool got_pss = false;
        bool got_rss = false;
        while (std::getline(rollup, line)) {
            if (line.rfind("Pss:", 0) == 0) {
                std::istringstream iss(line.substr(4));
                iss >> pss_kb;
                got_pss = true;
            } else if (line.rfind("Rss:", 0) == 0) {
                std::istringstream iss(line.substr(4));
                iss >> rss_kb;
                got_rss = true;
            }
            if (got_pss && got_rss) {
                return true;
            }
        }
        if (got_pss || got_rss) {
            if (!got_pss) pss_kb = rss_kb;
            return true;
        }
    }

    // Fallback to /proc/<pid>/statm (resident pages)
    std::string statm_path = "/proc/" + std::to_string(pid) + "/statm";
    std::ifstream statm(statm_path);
    if (statm.is_open()) {
        uint64_t size_pages = 0, res_pages = 0;
        if (statm >> size_pages >> res_pages) {
            long page_kb = sysconf(_SC_PAGESIZE) / 1024;
            if (page_kb <= 0) page_kb = 4;
            rss_kb = res_pages * static_cast<uint64_t>(page_kb);
            pss_kb = rss_kb;
            return true;
        }
    }
    return false;
}

void read_system_meminfo(uint64_t& total_kb, uint64_t& available_kb) {
    total_kb = 0;
    available_kb = 0;

    std::ifstream f("/proc/meminfo");
    if (!f.is_open()) return;

    uint64_t mem_free = 0;
    uint64_t buffers = 0;
    uint64_t cached = 0;
    bool got_avail = false;

    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("MemTotal:", 0) == 0) {
            std::istringstream iss(line.substr(9));
            iss >> total_kb;
        } else if (line.rfind("MemAvailable:", 0) == 0) {
            std::istringstream iss(line.substr(13));
            iss >> available_kb;
            got_avail = true;
        } else if (line.rfind("MemFree:", 0) == 0) {
            std::istringstream iss(line.substr(8));
            iss >> mem_free;
        } else if (line.rfind("Buffers:", 0) == 0) {
            std::istringstream iss(line.substr(8));
            iss >> buffers;
        } else if (line.rfind("Cached:", 0) == 0) {
            std::istringstream iss(line.substr(7));
            iss >> cached;
        }
        if (total_kb > 0 && got_avail) {
            return;
        }
    }

    if (!got_avail) {
        available_kb = mem_free + buffers + cached;
    }
}

void collect_children(pid_t parent_pid, std::vector<pid_t>& out) {
    std::string task_dir = "/proc/" + std::to_string(parent_pid) + "/task";
    DIR* dir = opendir(task_dir.c_str());
    if (!dir) return;

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string children_path = task_dir + "/" + ent->d_name + "/children";
        std::ifstream cf(children_path);
        pid_t child = 0;
        while (cf >> child) {
            if (child > 0) {
                out.push_back(child);
            }
        }
    }
    closedir(dir);
}

} // namespace

MemorySnapshot sample_memory_usage() {
    MemorySnapshot snap;
    pid_t self_pid = getpid();

    read_proc_mem(self_pid, snap.ui_pss_kb, snap.ui_rss_kb);
    read_system_meminfo(snap.sys_total_kb, snap.sys_available_kb);

    std::unordered_set<pid_t> visited;
    std::queue<pid_t> q;
    visited.insert(self_pid);
    q.push(self_pid);

    while (!q.empty()) {
        pid_t cur = q.front();
        q.pop();

        std::vector<pid_t> kids;
        collect_children(cur, kids);
        for (pid_t kid : kids) {
            if (visited.insert(kid).second) {
                q.push(kid);
                uint64_t pss = 0, rss = 0;
                if (read_proc_mem(kid, pss, rss)) {
                    snap.web_pss_kb += pss;
                    snap.web_rss_kb += rss;
                    snap.child_process_count++;
                }
            }
        }
    }

    snap.total_pss_kb = snap.ui_pss_kb + snap.web_pss_kb;
    snap.total_rss_kb = snap.ui_rss_kb + snap.web_rss_kb;
    return snap;
}

void trim_heap_memory() {
    malloc_trim(0);
}

std::string format_memory_mb(double mb) {
    char buf[64];
    if (mb >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
    }
    return std::string(buf);
}

} // namespace zenlite
