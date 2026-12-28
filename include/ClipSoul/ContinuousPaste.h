#pragma once

#include "ClipSoul/HistoryStore.h"

#include <optional>
#include <string>
#include <vector>

namespace ClipSoul {

class ContinuousPasteCursor {
public:
    std::optional<HistoryItem> Next(const std::vector<HistoryItem>& items);
    std::optional<HistoryItem> NextFromSelection(const std::vector<HistoryItem>& items,
                                                 std::optional<int64_t> selected_id);
    // A new external copy starts a new sequence. Ignore the hidden popup's stale selection
    // until Reset() is called when the user opens the popup to choose a starting row.
    void RestartFromCopy(std::wstring content_hash);
    void Reset();

private:
    size_t next_index_ = 0;
    std::optional<int64_t> active_anchor_id_;
    std::optional<int64_t> last_returned_id_;
    std::optional<std::wstring> copied_content_hash_;
};

} // namespace ClipSoul
