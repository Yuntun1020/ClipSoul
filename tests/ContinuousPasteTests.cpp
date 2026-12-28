#include "TestHarness.h"

#include "ClipSoul/ContinuousPaste.h"

#include <string>
#include <utility>
#include <vector>

namespace {
ClipSoul::HistoryItem Item(int64_t id, std::wstring text) {
    ClipSoul::HistoryItem item;
    item.id = id;
    item.kind = ClipSoul::ClipboardKind::Text;
    item.text = std::move(text);
    item.content_hash = item.text;
    return item;
}
} // namespace

TEST_CASE(ContinuousPasteRestartsAfterCopyWithoutReopeningPopup) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> original{
        Item(10, L"old first"), Item(20, L"old second"),
        Item(30, L"old third"), Item(40, L"old fourth"),
    };
    REQUIRE_EQ(cursor.NextFromSelection(original, 10)->id, 10);
    REQUIRE_EQ(cursor.NextFromSelection(original, 10)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(original, 10)->id, 30);

    auto updated = original;
    updated.insert(updated.begin(), Item(50, L"new copy"));
    cursor.RestartFromCopy(L"new copy");

    // The hidden popup keeps its old selection throughout this sequence.
    REQUIRE_EQ(cursor.NextFromSelection(updated, 10)->id, 50);
    REQUIRE_EQ(cursor.NextFromSelection(updated, 10)->id, 10);
    REQUIRE_EQ(cursor.NextFromSelection(updated, 10)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(updated, 10)->id, 30);
}

TEST_CASE(ContinuousPasteRestartsWhenCopiedRecordKeepsItsId) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"), Item(20, L"second"), Item(30, L"third"),
    };
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 10);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 20);

    // Re-copying an existing entry updates it in place rather than allocating a new ID.
    cursor.RestartFromCopy(L"first");
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 10);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 20);
    cursor.RestartFromCopy(L"first");
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 10);
}

TEST_CASE(ContinuousPasteUsesMostRecentCopyBeforeNextPaste) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(30, L"newest"), Item(20, L"previous copy"), Item(10, L"old"),
    };
    cursor.RestartFromCopy(L"previous copy");
    cursor.RestartFromCopy(L"newest");
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 30);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 10);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 30);
}

TEST_CASE(ContinuousPasteStartsAtCopiedHistoryEntryAfterPinnedFavorites) {
    ClipSoul::ContinuousPasteCursor cursor;
    auto favorite = Item(10, L"new copy");
    favorite.is_pinned = true;
    favorite.is_favorite = true;
    const std::vector<ClipSoul::HistoryItem> items{
        favorite, Item(20, L"new copy"), Item(30, L"older"),
    };
    cursor.RestartFromCopy(L"new copy");
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, 30);
}

TEST_CASE(ContinuousPasteAllowsPopupSelectionAfterCopySessionReset) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"new copy"), Item(20, L"second"), Item(30, L"third"),
    };
    cursor.RestartFromCopy(L"new copy");
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, 10);

    // Opening the popup resets the cursor and makes its explicit selection authoritative again.
    cursor.Reset();
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, 30);
}

TEST_CASE(ContinuousPasteFallsBackWhenCopiedRecordIsNoLongerAvailable) {
    ClipSoul::ContinuousPasteCursor cursor;
    cursor.RestartFromCopy(L"removed copy");
    REQUIRE(!cursor.NextFromSelection({}, 30).has_value());

    const std::vector<ClipSoul::HistoryItem> items{Item(20, L"first"), Item(30, L"second")};
    REQUIRE_EQ(cursor.NextFromSelection(items, 30)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection(items, 30)->id, 30);

    cursor.RestartFromCopy(L"second");
    REQUIRE_EQ(cursor.Next(items)->id, 30);
    REQUIRE_EQ(cursor.Next(items)->id, 20);
}

TEST_CASE(ContinuousPasteHandlesDeletedLastItemAndShorterHistory) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{Item(10, L"a"), Item(20, L"b"), Item(30, L"c")};
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, 20);
    REQUIRE_EQ(cursor.NextFromSelection({items.front()}, 20)->id, 10);
}

TEST_CASE(ContinuousPasteCursorCyclesThroughHistoryOrder) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };

    REQUIRE_EQ(cursor.Next(items)->id, static_cast<int64_t>(10));
    REQUIRE_EQ(cursor.Next(items)->id, static_cast<int64_t>(20));
    REQUIRE_EQ(cursor.Next(items)->id, static_cast<int64_t>(30));
    REQUIRE_EQ(cursor.Next(items)->id, static_cast<int64_t>(10));
}

TEST_CASE(ContinuousPasteCursorRestartsWhenListShrinksPastCursor) {
    ClipSoul::ContinuousPasteCursor cursor;
    REQUIRE_EQ(cursor.Next({Item(10, L"first"), Item(20, L"second")})->id, static_cast<int64_t>(10));
    REQUIRE_EQ(cursor.Next({Item(10, L"first"), Item(20, L"second")})->id, static_cast<int64_t>(20));

    REQUIRE_EQ(cursor.Next({Item(99, L"new first")})->id, static_cast<int64_t>(99));
    REQUIRE(!cursor.Next({}).has_value());
}

TEST_CASE(ContinuousPasteStartsFromSelectedRecordThenMovesForward) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };

    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, static_cast<int64_t>(20));
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, static_cast<int64_t>(30));
    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, static_cast<int64_t>(10));
}

TEST_CASE(ContinuousPasteReseedsWhenSelectedRecordChanges) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };

    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, static_cast<int64_t>(10));
    REQUIRE_EQ(cursor.NextFromSelection(items, 30)->id, static_cast<int64_t>(30));
    REQUIRE_EQ(cursor.NextFromSelection(items, 30)->id, static_cast<int64_t>(10));
}

TEST_CASE(ContinuousPasteFollowsLastPastedIdWhenListOrderRefreshes) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };
    const std::vector<ClipSoul::HistoryItem> refreshed{
        Item(40, L"new"),
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };

    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, static_cast<int64_t>(20));
    REQUIRE_EQ(cursor.NextFromSelection(refreshed, 20)->id, static_cast<int64_t>(30));
}

TEST_CASE(ContinuousPasteKeepsAdvancingWhenSelectionAlreadySeeded) {
    ClipSoul::ContinuousPasteCursor cursor;
    const std::vector<ClipSoul::HistoryItem> items{
        Item(10, L"first"),
        Item(20, L"second"),
        Item(30, L"third"),
    };

    REQUIRE_EQ(cursor.NextFromSelection(items, 20)->id, static_cast<int64_t>(20));
    REQUIRE_EQ(cursor.NextFromSelection(items, 30)->id, static_cast<int64_t>(30));
    REQUIRE_EQ(cursor.NextFromSelection(items, 10)->id, static_cast<int64_t>(10));
}
