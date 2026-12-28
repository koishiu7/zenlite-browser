#include "memory_policy.hpp"

#include <algorithm>
#include <unordered_set>

namespace zenlite {

namespace {

bool is_audible_bg(const TabPolicyInput& t) {
    return t.playing_audio && !t.muted;
}

bool can_freeze(const TabPolicyInput& t) {
    if (t.is_active || t.state != TabLifecycleState::Active) return false;
    if (is_audible_bg(t)) return false;
    if (t.has_active_download) return false;
    return true;
}

bool can_discard(const TabPolicyInput& t, const MemoryPolicyConfig& cfg, bool urgent) {
    if (t.is_active) return false;
    if (t.state != TabLifecycleState::Active && t.state != TabLifecycleState::Frozen) return false;
    if (is_audible_bg(t)) return false;
    if (t.has_active_download) return false;
    if (!urgent && t.has_unsaved_form) return false;
    if (!urgent && t.pinned && !cfg.discard_pinned) return false;
    return true;
}

PressureLevel classify_pressure(const MemoryPolicySnapshot& snap, const MemoryPolicyConfig& cfg) {
    if (cfg.sys_oom_guard) {
        if (snap.os_low_memory_event ||
            snap.sys_used_percent >= 94.0 ||
            snap.sys_commit_percent >= 95.0 ||
            (snap.sys_available_mb > 0.0 && snap.sys_available_mb < 512.0)) {
            return PressureLevel::Critical;
        }
        if (snap.sys_used_percent >= 90.0 || snap.sys_commit_percent >= 92.0) {
            return PressureLevel::Moderate;
        }
    }

    if (cfg.browser_budget_mb > 0.0 && snap.browser_mb > cfg.browser_budget_mb) {
        return PressureLevel::Moderate;
    }

    if ((cfg.sys_oom_guard && snap.sys_used_percent >= 85.0) ||
        (cfg.browser_budget_mb > 0.0 && snap.browser_mb >= cfg.browser_budget_mb * 0.90)) {
        return PressureLevel::Mild;
    }

    return PressureLevel::Normal;
}

} // namespace

PolicyDecision evaluate_memory_policy(const MemoryPolicySnapshot& snap,
                                      const std::vector<TabPolicyInput>& tabs,
                                      const MemoryPolicyConfig& cfg) {
    PolicyDecision out;
    out.level = classify_pressure(snap, cfg);

    std::unordered_set<int> scheduled_discard;
    std::unordered_set<int> scheduled_freeze;

    int live_count = 0;
    for (const auto& t : tabs) {
        if (t.state == TabLifecycleState::Active || t.state == TabLifecycleState::Frozen) {
            ++live_count;
        }
    }

    // T3 Engine Stop: zero live WebViews for engine_stop_idle_sec
    if (live_count == 0 && cfg.engine_stop_idle_sec > 0 &&
        snap.last_web_activity_sec > 0 &&
        snap.now_sec - snap.last_web_activity_sec >= cfg.engine_stop_idle_sec) {
        out.actions.push_back({PolicyActionKind::StopEngine, -1});
        out.actions.push_back({PolicyActionKind::TrimHostWorkingSet, -1});
        return out;
    }

    auto collect_discard_candidates = [&](bool urgent) {
        std::vector<const TabPolicyInput*> cands;
        for (const auto& t : tabs) {
            if (can_discard(t, cfg, urgent) && !scheduled_discard.count(t.id)) {
                cands.push_back(&t);
            }
        }
        // Evict already-frozen tabs first, then oldest-active (and largest RAM on ties)
        std::sort(cands.begin(), cands.end(), [](const TabPolicyInput* a, const TabPolicyInput* b) {
            bool af = (a->state == TabLifecycleState::Frozen);
            bool bf = (b->state == TabLifecycleState::Frozen);
            if (af != bf) return af > bf;
            if (a->last_active_sec != b->last_active_sec) return a->last_active_sec < b->last_active_sec;
            return a->estimated_mb > b->estimated_mb;
        });
        return cands;
    };

    if (out.level == PressureLevel::Critical) {
        auto cands = collect_discard_candidates(/*urgent=*/true);
        for (const TabPolicyInput* t : cands) {
            scheduled_discard.insert(t->id);
            out.actions.push_back({PolicyActionKind::DiscardTab, t->id});
        }
        // Audible background tabs cannot be frozen/discarded -> lower memory target instead
        for (const auto& t : tabs) {
            if (!t.is_active && t.state == TabLifecycleState::Active && is_audible_bg(t)) {
                out.actions.push_back({PolicyActionKind::SetLowMemoryTarget, t.id});
            }
        }
        out.actions.push_back({PolicyActionKind::TrimHostWorkingSet, -1});
        return out;
    }

    if (out.level == PressureLevel::Moderate) {
        auto cands = collect_discard_candidates(/*urgent=*/false);
        size_t to_discard = cands.empty() ? 0 : std::max<size_t>(1, (cands.size() + 1) / 2);
        for (size_t i = 0; i < cands.size() && i < to_discard; ++i) {
            scheduled_discard.insert(cands[i]->id);
            out.actions.push_back({PolicyActionKind::DiscardTab, cands[i]->id});
        }
        for (const auto& t : tabs) {
            if (scheduled_discard.count(t.id)) continue;
            if (can_freeze(t)) {
                scheduled_freeze.insert(t.id);
                out.actions.push_back({PolicyActionKind::FreezeTab, t.id});
            } else if (!t.is_active && t.state == TabLifecycleState::Active && is_audible_bg(t)) {
                out.actions.push_back({PolicyActionKind::SetLowMemoryTarget, t.id});
            }
        }
        out.actions.push_back({PolicyActionKind::TrimHostWorkingSet, -1});
        return out;
    }

    if (out.level == PressureLevel::Mild) {
        for (const auto& t : tabs) {
            // 15s grace period so rapid A<->B tab switching never triggers freeze/resume thrash
            if (can_freeze(t) && (snap.now_sec - t.last_active_sec >= 15)) {
                scheduled_freeze.insert(t.id);
                out.actions.push_back({PolicyActionKind::FreezeTab, t.id});
            } else if (!t.is_active && t.state == TabLifecycleState::Active && is_audible_bg(t)) {
                out.actions.push_back({PolicyActionKind::SetLowMemoryTarget, t.id});
            }
        }
    }

    // L0 / L1 standard rules:
    // 1. Discard tabs frozen longer than discard_frozen_sec
    if (cfg.discard_frozen_sec > 0) {
        for (const auto& t : tabs) {
            if (t.state == TabLifecycleState::Frozen && can_discard(t, cfg, false) &&
                !scheduled_discard.count(t.id)) {
                int64_t ref_ts = (t.frozen_since_sec > 0) ? t.frozen_since_sec : t.last_active_sec;
                if (snap.now_sec - ref_ts >= cfg.discard_frozen_sec) {
                    scheduled_discard.insert(t.id);
                    out.actions.push_back({PolicyActionKind::DiscardTab, t.id});
                }
            }
        }
    }

    // 2. Enforce max_live_tabs LRU budget
    int remaining_live = live_count - static_cast<int>(scheduled_discard.size());
    if (cfg.max_live_tabs > 0 && remaining_live > cfg.max_live_tabs) {
        auto cands = collect_discard_candidates(/*urgent=*/false);
        int excess = remaining_live - cfg.max_live_tabs;
        for (const TabPolicyInput* t : cands) {
            if (excess <= 0) break;
            scheduled_discard.insert(t->id);
            out.actions.push_back({PolicyActionKind::DiscardTab, t->id});
            --excess;
        }
    }

    // 3. Freeze background active tabs idle >= freeze_idle_sec
    if (cfg.freeze_idle_sec > 0) {
        for (const auto& t : tabs) {
            if (scheduled_discard.count(t.id) || scheduled_freeze.count(t.id)) continue;
            if (can_freeze(t) && (snap.now_sec - t.last_active_sec >= cfg.freeze_idle_sec)) {
                scheduled_freeze.insert(t.id);
                out.actions.push_back({PolicyActionKind::FreezeTab, t.id});
            }
        }
    }

    return out;
}

} // namespace zenlite
