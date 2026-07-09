#pragma once
#include "pager.h"
#include "row_serde.h"
#include "types.h"
#include <vector>
#include <functional>

namespace minidb {

// A RowId identifies exactly where a row physically lives:
// which page, and which slot within that page.
struct RowId {
    uint32_t pageId;
    uint32_t slot;
    bool operator==(const RowId& o) const { return pageId == o.pageId && slot == o.slot; }
};

#pragma pack(push, 1)
struct DataPageExtra {
    uint32_t nextPage; // next data page in this table's chain (Pager::INVALID_PAGE if none)
};
#pragma pack(pop)

// TableStorage owns a chain of DATA pages for one table and knows how
// to pack/unpack fixed-size rows into fixed-size slots within each page.
// This is stage 3 (paged storage) + supports stage 5 (delete/update via
// tombstoning individual slots and a per-page free-slot scan for reuse).
class TableStorage {
public:
    TableStorage(Pager& pager, Schema schema, uint32_t firstPageId)
        : pager_(pager), schema_(std::move(schema)), firstPageId_(firstPageId) {
        rowSize_ = schema_.rowSize();
        slotsPerPage_ = (Page::bodySize() - sizeof(DataPageExtra)) / rowSize_;
        if (slotsPerPage_ == 0)
            throw std::runtime_error("Row too large to fit in a page");
        // Best-effort hint for where to resume scanning for free slots. This
        // is NOT persisted across restarts (kept simple on purpose); after a
        // reopen it just falls back to walking from firstPageId_ once, which
        // re-establishes a good hint after the very next insert.
        lastPageHint_ = firstPageId_;
    }

    // Allocates and correctly initializes a brand-new first data page for
    // a table (header fields AND the extra/chain region). Always prefer
    // this over manually allocating+fetching a page for a new table.
    static uint32_t createFirstPage(Pager& pager) {
        uint32_t id = pager.allocatePage();
        Page& page = pager.fetchPage(id);
        page.header()->type = PageType::DATA;
        page.header()->pageId = id;
        page.header()->numSlots = 0;
        reinterpret_cast<DataPageExtra*>(page.body())->nextPage = Pager::INVALID_PAGE;
        pager.markDirty(id);
        return id;
    }

    uint32_t firstPageId() const { return firstPageId_; }
    const Schema& schema() const { return schema_; }

    // Insert a row, returning its RowId. Reuses tombstoned slots first.
    //
    // Starts scanning from `lastPageHint_` (the most recently used page)
    // rather than always from firstPageId_ -- walking the whole chain from
    // the head on every insert would make bulk inserts O(n^2) once the
    // table spans many pages. The hint is just an optimization: if it
    // turns out stale (e.g. right after reopening the database) we still
    // walk forward correctly, we just pay for one linear pass until the
    // hint catches back up.
    //
    // Tradeoff: because we only ever scan forward from the hint, a slot
    // freed by a delete() on an EARLIER page (before the hint) won't be
    // reused until the hint naturally lands back on that page -- which,
    // since pages are only ever appended, means it stays unreclaimed for
    // this table's lifetime. This favors fast bulk inserts over perfectly
    // tight space reuse; a production engine would keep a proper free-page
    // list per table instead of a single forward hint.
    RowId insert(const Row& row) {
        uint32_t pageId = lastPageHint_;
        while (true) {
            Page& page = pager_.fetchPage(pageId);
            // Try to find a free slot (empty or tombstoned) in this page.
            for (uint32_t slot = 0; slot < slotsPerPage_; slot++) {
                uint8_t* slotPtr = slotPointer(page, slot);
                if (page.header()->numSlots <= slot || !RowSerde::isValid(slotPtr)) {
                    RowSerde::serialize(schema_, row, slotPtr, true);
                    if (page.header()->numSlots <= slot)
                        page.header()->numSlots = slot + 1;
                    pager_.markDirty(pageId);
                    lastPageHint_ = pageId;
                    return RowId{pageId, slot};
                }
            }
            // Page full -- move to next page in chain, or allocate one.
            DataPageExtra* extra = extraPtr(page);
            if (extra->nextPage == Pager::INVALID_PAGE) {
                uint32_t newPageId = pager_.allocatePage();
                Page& newPage = pager_.fetchPage(newPageId);
                newPage.header()->type = PageType::DATA;
                newPage.header()->pageId = newPageId;
                newPage.header()->numSlots = 0;
                extraPtr(newPage)->nextPage = Pager::INVALID_PAGE;
                pager_.markDirty(newPageId);

                // re-fetch page (cache may have moved memory) and link it
                Page& pageAgain = pager_.fetchPage(pageId);
                extraPtr(pageAgain)->nextPage = newPageId;
                pager_.markDirty(pageId);

                pageId = newPageId;
            } else {
                pageId = extra->nextPage;
            }
        }
    }

    bool remove(RowId id) {
        Page& page = pager_.fetchPage(id.pageId);
        if (id.slot >= page.header()->numSlots) return false;
        uint8_t* slotPtr = slotPointer(page, id.slot);
        if (!RowSerde::isValid(slotPtr)) return false;
        slotPtr[0] = 0; // tombstone
        pager_.markDirty(id.pageId);
        return true;
    }

    bool update(RowId id, const Row& newRow) {
        Page& page = pager_.fetchPage(id.pageId);
        if (id.slot >= page.header()->numSlots) return false;
        uint8_t* slotPtr = slotPointer(page, id.slot);
        if (!RowSerde::isValid(slotPtr)) return false;
        RowSerde::serialize(schema_, newRow, slotPtr, true);
        pager_.markDirty(id.pageId);
        return true;
    }

    // Get a row by RowId; returns false if tombstoned/invalid.
    bool get(RowId id, Row& out) const {
        Page& page = pager_.fetchPage(id.pageId);
        if (id.slot >= page.header()->numSlots) return false;
        const uint8_t* slotPtr = slotPointer(page, id.slot);
        if (!RowSerde::isValid(slotPtr)) return false;
        out = RowSerde::deserialize(schema_, slotPtr);
        return true;
    }

    // Full linear scan over every valid row in the table (used for
    // full-table scans and as the "slow path" baseline vs. B+ tree).
    void scan(const std::function<void(RowId, const Row&)>& visitor) const {
        uint32_t pageId = firstPageId_;
        while (pageId != Pager::INVALID_PAGE) {
            Page& page = pager_.fetchPage(pageId);
            uint32_t slots = page.header()->numSlots;
            for (uint32_t slot = 0; slot < slots; slot++) {
                const uint8_t* slotPtr = slotPointer(page, slot);
                if (RowSerde::isValid(slotPtr)) {
                    Row row = RowSerde::deserialize(schema_, slotPtr);
                    visitor(RowId{pageId, slot}, row);
                }
            }
            pageId = extraPtr(page)->nextPage;
        }
    }

private:
    uint8_t* slotPointer(Page& page, uint32_t slot) {
        return page.body() + sizeof(DataPageExtra) + slot * rowSize_;
    }
    const uint8_t* slotPointer(const Page& page, uint32_t slot) const {
        return page.body() + sizeof(DataPageExtra) + slot * rowSize_;
    }
    DataPageExtra* extraPtr(Page& page) {
        return reinterpret_cast<DataPageExtra*>(page.body());
    }
    const DataPageExtra* extraPtr(const Page& page) const {
        return reinterpret_cast<const DataPageExtra*>(page.body());
    }

    Pager& pager_;
    Schema schema_;
    uint32_t firstPageId_;
    size_t rowSize_;
    size_t slotsPerPage_;
    uint32_t lastPageHint_;
};

} // namespace minidb
