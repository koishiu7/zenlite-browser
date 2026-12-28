#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace zenlite {

// Four-tier tab lifecycle shared conceptually across ZenLite platforms.
enum class TabLifecycleState {
    Ntp = 0,       // Native New Tab Page (0 engine processes)
    Active = 1,    // T0: live WebView visible or awake in background
    Frozen = 2,    // T1: WebView suspended via TrySuspend (instant resume, paged out)
    Discarded = 3  // T2: WebView destroyed (0 renderer RAM; reloads on wake)
};

struct GhostHistoryItem {
    std::string url;
    std::string title;
    int scroll_y = 0;
};

// Host-maintained Back/Forward history stack so T2 discarded tabs retain
// navigation history even on engines without session-state serialization (WebView2).
class GhostHistoryStack {
public:
    static constexpr size_t kMaxEntries = 64;

    void push(const std::string& url, const std::string& title = "", int scroll_y = 0) {
        if (url.empty()) return;
        if (index_ >= 0 && static_cast<size_t>(index_) < items_.size() &&
            items_[static_cast<size_t>(index_)].url == url) {
            if (!title.empty()) items_[static_cast<size_t>(index_)].title = title;
            if (scroll_y >= 0) items_[static_cast<size_t>(index_)].scroll_y = scroll_y;
            return;
        }
        if (index_ + 1 < static_cast<int>(items_.size())) {
            items_.resize(static_cast<size_t>(index_ + 1));
        }
        items_.push_back({url, title, scroll_y});
        if (items_.size() > kMaxEntries) {
            items_.erase(items_.begin());
        }
        index_ = static_cast<int>(items_.size()) - 1;
    }

    void update_current_title(const std::string& title) {
        if (index_ >= 0 && static_cast<size_t>(index_) < items_.size() && !title.empty()) {
            items_[static_cast<size_t>(index_)].title = title;
        }
    }

    void update_current_scroll(int scroll_y) {
        if (index_ >= 0 && static_cast<size_t>(index_) < items_.size()) {
            items_[static_cast<size_t>(index_)].scroll_y = scroll_y;
        }
    }

    bool can_go_back() const { return index_ > 0; }
    bool can_go_forward() const { return index_ >= 0 && index_ + 1 < static_cast<int>(items_.size()); }

    const GhostHistoryItem* step_back() {
        if (!can_go_back()) return nullptr;
        --index_;
        return &items_[static_cast<size_t>(index_)];
    }

    const GhostHistoryItem* step_forward() {
        if (!can_go_forward()) return nullptr;
        ++index_;
        return &items_[static_cast<size_t>(index_)];
    }

    const GhostHistoryItem* current() const {
        if (index_ < 0 || static_cast<size_t>(index_) >= items_.size()) return nullptr;
        return &items_[static_cast<size_t>(index_)];
    }

    void clear() {
        items_.clear();
        index_ = -1;
    }

    size_t size() const { return items_.size(); }
    int current_index() const { return index_; }

private:
    std::vector<GhostHistoryItem> items_;
    int index_ = -1;
};

} // namespace zenlite
