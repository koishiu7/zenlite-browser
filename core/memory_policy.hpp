#pragma once

#include "tab_model.hpp"

#include <cstdint>
#include <vector>

namespace zenlite {

enum class PressureLevel {
    Normal = 0,   // L0: idle T0->T1->T2 and LRU budget only
    Mild = 1,     // L1: freeze all eligible background T0 tabs
    Moderate = 2, // L2: discard oldest half of background tabs + freeze rest
    Critical = 3  // L3: discard ALL eligible background tabs + trim host working set
};

struct MemoryPolicySnapshot {
    double browser_mb = 0.0;
    double sys_used_percent = 0.0;
    double sys_available_mb = 0.0;
    double sys_commit_percent = 0.0;
    bool os_low_memory_event = false;
    int64_t now_sec = 0;
    int64_t last_web_activity_sec = 0; // Timestamp when last live (T0/T1) tab existed
};

struct TabPolicyInput {
    int id = 0;
    int workspace_id = 0;
    TabLifecycleState state = TabLifecycleState::Ntp;
    bool is_active = false;
    bool pinned = false;
    bool playing_audio = false;
    bool muted = false;
    bool has_active_download = false;
    bool has_unsaved_form = false;
    int64_t last_active_sec = 0;
    int64_t frozen_since_sec = 0;
    double estimated_mb = 0.0;
};

struct MemoryPolicyConfig {
    double browser_budget_mb = 800.0;
    int max_live_tabs = 6;        // Max T0 + T1 tabs (0 = unlimited)
    int freeze_idle_sec = 60;     // T0 -> T1 idle threshold (0 = off)
    int discard_frozen_sec = 900; // T1 -> T2 idle threshold (0 = off)
    int engine_stop_idle_sec = 600; // T3 engine stop after all tabs are NTP/T2 (0 = off)
    bool discard_pinned = false;
    bool sys_oom_guard = true;

    static MemoryPolicyConfig windows_extreme() {
        return {450.0, 3, 30, 300, 120, false, true};
    }
    static MemoryPolicyConfig windows_balanced() {
        return {800.0, 6, 60, 900, 600, false, true};
    }
    static MemoryPolicyConfig windows_relaxed() {
        return {1400.0, 0, 300, 1800, 0, false, true};
    }

    static MemoryPolicyConfig linux_extreme() {
        return {280.0, 3, 120, 0, 0, true, true};
    }
    static MemoryPolicyConfig linux_balanced() {
        return {520.0, 5, 300, 0, 0, true, true};
    }
    static MemoryPolicyConfig linux_relaxed() {
        return {900.0, 0, 600, 0, 0, false, true};
    }
};

enum class PolicyActionKind {
    FreezeTab,          // T0 -> T1 (TrySuspend)
    SetLowMemoryTarget, // Keep script/audio alive, drop memory target to LOW
    DiscardTab,         // T0/T1 -> T2 (Controller::Close / WebView destroy)
    StopEngine,         // T3: tear down idle browser engine completely (0 processes)
    TrimHostWorkingSet  // EmptyWorkingSet / malloc_trim on host process
};

struct PolicyAction {
    PolicyActionKind kind = PolicyActionKind::FreezeTab;
    int tab_id = -1;
};

struct PolicyDecision {
    PressureLevel level = PressureLevel::Normal;
    std::vector<PolicyAction> actions;
};

// Pure, deterministic memory watchdog evaluator shared across platforms and unit tests.
PolicyDecision evaluate_memory_policy(const MemoryPolicySnapshot& snap,
                                      const std::vector<TabPolicyInput>& tabs,
                                      const MemoryPolicyConfig& cfg);

} // namespace zenlite
