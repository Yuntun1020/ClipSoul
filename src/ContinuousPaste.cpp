#include "ClipSoul/ContinuousPaste.h"

#include <algorithm>
#include <utility>

namespace ClipSoul {

std::optional<HistoryItem> ContinuousPasteCursor::Next(const std::vector<HistoryItem>& items) {
    return NextFromSelection(items, std::nullopt);
}

std::optional<HistoryItem> ContinuousPasteCursor::NextFromSelection(const std::vector<HistoryItem>& items,
                                                                    std::optional<int64_t> selected_id) {
    if (items.empty()) {
        next_index_ = 0;
        active_anchor_id_.reset();
        last_returned_id_.reset();
        return std::nullopt;
    }

    if (copied_content_hash_) {
        selected_id.reset();
        if (!last_returned_id_) {
            // Pinned/favorite rows may precede the freshly copied history entry.
            const auto found = std::find_if(items.begin(), items.end(), [this](const HistoryItem& item) {
                return !item.is_favorite && item.content_hash == *copied_content_hash_;
            });
            next_index_ = found == items.end() ? 0 : static_cast<size_t>(std::distance(items.begin(), found));
        }
    }

    if (selected_id && active_anchor_id_ != selected_id) {
        const auto found = std::find_if(items.begin(), items.end(), [selected_id](const HistoryItem& item) {
            return item.id == *selected_id;
        });
        next_index_ = found == items.end() ? 0 : static_cast<size_t>(std::distance(items.begin(), found));
        active_anchor_id_ = selected_id;
    } else if (last_returned_id_) {
        const auto found = std::find_if(items.begin(), items.end(), [this](const HistoryItem& item) {
            return item.id == *last_returned_id_;
        });
        if (found != items.end()) {
            next_index_ = (static_cast<size_t>(std::distance(items.begin(), found)) + 1) % items.size();
        }
    }
    // The last pasted row may have been deleted while the history shrank.
    if (next_index_ >= items.size()) {
        next_index_ = 0;
    }

    auto item = items[next_index_];
    next_index_ = (next_index_ + 1) % items.size();
    last_returned_id_ = item.id;
    return item;
}

void ContinuousPasteCursor::RestartFromCopy(std::wstring content_hash) {
    Reset();
    copied_content_hash_ = std::move(content_hash);
}

void ContinuousPasteCursor::Reset() {
    next_index_ = 0;
    active_anchor_id_.reset();
    last_returned_id_.reset();
    copied_content_hash_.reset();
}

} // namespace ClipSoul
