#pragma once
#include "pager.h"
#include "table_storage.h"
#include <cstdint>
#include <vector>
#include <optional>
#include <functional>
#include <algorithm>

namespace minidb {

// A B+ tree index keyed on int64_t (used for the `id` column), with
// leaf entries pointing at RowId (page+slot) in the table's data pages.
//
// Node layout (fits in one Page body):
//   Internal: [isLeaf=0][numKeys][keys...][childPageIds...]  (numKeys+1 children)
//   Leaf:     [isLeaf=1][numKeys][keys...][RowIds...][nextLeafPageId]
//
// Splits propagate upward on overflow; this is a classic textbook
// B+ tree, order chosen so a node fits in one 4KB page.
class BTree {
public:
    BTree(Pager& pager, uint32_t rootPageId)
        : pager_(pager), rootPageId_(rootPageId) {
        computeOrder();
    }

    uint32_t rootPageId() const { return rootPageId_; }

    static uint32_t createEmpty(Pager& pager) {
        uint32_t rootId = pager.allocatePage();
        Page& root = pager.fetchPage(rootId);
        root.header()->type = PageType::BTREE_LEAF;
        root.header()->pageId = rootId;
        NodeView view(root, true);
        view.setNumKeys(0);
        view.setNextLeaf(Pager::INVALID_PAGE);
        pager.markDirty(rootId);
        return rootId;
    }

    // Insert key -> rowId. If key already exists, updates its RowId (upsert).
    void insert(int64_t key, RowId rowId) {
        SplitResult split = insertRec(rootPageId_, key, rowId);
        if (split.didSplit) {
            // Root split -- create a new root (tree grows one level).
            uint32_t newRootId = pager_.allocatePage();
            Page& newRoot = pager_.fetchPage(newRootId);
            newRoot.header()->type = PageType::BTREE_INTERNAL;
            newRoot.header()->pageId = newRootId;
            NodeView view(newRoot, false);
            view.setNumKeys(1);
            view.setKey(0, split.upKey);
            view.setChild(0, rootPageId_);
            view.setChild(1, split.newPageId);
            pager_.markDirty(newRootId);
            rootPageId_ = newRootId;
        }
    }

    // Point lookup.
    std::optional<RowId> search(int64_t key) {
        uint32_t pageId = rootPageId_;
        while (true) {
            Page& page = pager_.fetchPage(pageId);
            NodeView view(page, page.header()->type == PageType::BTREE_LEAF);
            if (view.isLeaf) {
                for (uint32_t i = 0; i < view.numKeys(); i++) {
                    if (view.key(i) == key) return view.rowId(i);
                }
                return std::nullopt;
            } else {
                uint32_t idx = view.upperBound(key);
                pageId = view.child(idx);
            }
        }
    }

    // Range scan [lo, hi] inclusive; nullopt bound = unbounded on that side.
    void rangeScan(std::optional<int64_t> lo, std::optional<int64_t> hi,
                   const std::function<void(int64_t, RowId)>& visitor) {
        uint32_t pageId = rootPageId_;
        // Descend to the leftmost leaf that could contain lo.
        while (true) {
            Page& page = pager_.fetchPage(pageId);
            NodeView view(page, page.header()->type == PageType::BTREE_LEAF);
            if (view.isLeaf) break;
            uint32_t idx = lo.has_value() ? view.upperBound(*lo) : 0;
            pageId = view.child(idx);
        }
        // Walk leaves via next-pointers.
        while (pageId != Pager::INVALID_PAGE) {
            Page& page = pager_.fetchPage(pageId);
            NodeView view(page, true);
            for (uint32_t i = 0; i < view.numKeys(); i++) {
                int64_t k = view.key(i);
                if (lo.has_value() && k < *lo) continue;
                if (hi.has_value() && k > *hi) return;
                visitor(k, view.rowId(i));
            }
            pageId = view.nextLeaf();
        }
    }

    // Remove a key from the index (does not touch table storage).
    bool remove(int64_t key) {
        return removeRec(rootPageId_, key);
    }

private:
    struct SplitResult {
        bool didSplit = false;
        int64_t upKey = 0;
        uint32_t newPageId = 0;
    };

    // Thin view over a page's body interpreting it as a B+ tree node.
    struct NodeView {
        Page& page;
        bool isLeaf;
        explicit NodeView(Page& p, bool leaf) : page(p), isLeaf(leaf) {}

        uint32_t numKeys() const { return page.header()->numSlots; }
        void setNumKeys(uint32_t n) { page.header()->numSlots = n; }

        // Layout offsets within body:
        // header field @0: numKeys (stored in PageHeader.numSlots)
        // keys[] starts at body offset 0
        static constexpr size_t keysOffset() { return 0; }

        int64_t key(uint32_t i) const {
            int64_t k;
            std::memcpy(&k, page.body() + keysOffset() + i * sizeof(int64_t), sizeof(int64_t));
            return k;
        }
        void setKey(uint32_t i, int64_t k) {
            std::memcpy(page.body() + keysOffset() + i * sizeof(int64_t), &k, sizeof(int64_t));
        }

        uint32_t child(uint32_t i) const {
            uint32_t c;
            std::memcpy(&c, page.body() + keysAreaBytes() + i * sizeof(uint32_t), sizeof(uint32_t));
            return c;
        }
        void setChild(uint32_t i, uint32_t c) {
            std::memcpy(page.body() + keysAreaBytes() + i * sizeof(uint32_t), &c, sizeof(uint32_t));
        }

        RowId rowId(uint32_t i) const {
            RowId r;
            std::memcpy(&r, page.body() + keysAreaBytes() + i * sizeof(RowId), sizeof(RowId));
            return r;
        }
        void setRowId(uint32_t i, RowId r) {
            std::memcpy(page.body() + keysAreaBytes() + i * sizeof(RowId), &r, sizeof(RowId));
        }

        uint32_t nextLeaf() const {
            uint32_t n;
            std::memcpy(&n, page.body() + keysAreaBytes() + maxEntries() * sizeof(RowId), sizeof(uint32_t));
            return n;
        }
        void setNextLeaf(uint32_t n) {
            std::memcpy(page.body() + keysAreaBytes() + maxEntries() * sizeof(RowId), &n, sizeof(uint32_t));
        }

        // fixed capacity constants matching BTree::CAPACITY (see below) --
        // kept in sync via static constants to avoid passing order everywhere.
        static constexpr uint32_t maxEntries();
        static constexpr size_t keysAreaBytes();

        // Binary search: index of first key > target (upper bound), used to
        // choose the child pointer / range-scan starting leaf.
        uint32_t upperBound(int64_t target) const {
            uint32_t lo = 0, hi = numKeys();
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (key(mid) <= target) lo = mid + 1; else hi = mid;
            }
            return lo;
        }
        // index of first key >= target (lower bound)
        uint32_t lowerBound(int64_t target) const {
            uint32_t lo = 0, hi = numKeys();
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (key(mid) < target) lo = mid + 1; else hi = mid;
            }
            return lo;
        }
    };

    // Fixed order chosen so that ORDER keys + (ORDER+1) children/RowIds
    // fit comfortably inside one page body. Computed once; kept generous
    // but conservative so both leaf and internal layouts fit.
    //
    // IMPORTANT: nodes must have room for ORDER+1 keys/entries *temporarily*
    // -- a node overflows to ORDER+1 entries for a brief moment right before
    // it gets split back down to <= ORDER, so all capacity math (array
    // sizing / byte offsets) is done in terms of CAPACITY = ORDER + 1, not
    // ORDER, to avoid the overflow entry colliding with adjacent arrays.
    static constexpr uint32_t ORDER = 100; // max *stable* keys per node (post-split)
    static constexpr uint32_t CAPACITY = ORDER + 1; // slots reserved in the layout

    void computeOrder() {
        // Sanity check at runtime that our fixed ORDER fits in a page.
        size_t leafBytes = CAPACITY * sizeof(int64_t) + CAPACITY * sizeof(RowId) + sizeof(uint32_t);
        size_t internalBytes = CAPACITY * sizeof(int64_t) + (CAPACITY + 1) * sizeof(uint32_t);
        if (leafBytes > Page::bodySize() || internalBytes > Page::bodySize()) {
            throw std::runtime_error("BTree ORDER too large for page size");
        }
    }

    SplitResult insertRec(uint32_t pageId, int64_t key, RowId rowId) {
        Page& page = pager_.fetchPage(pageId);
        bool leaf = page.header()->type == PageType::BTREE_LEAF;
        NodeView view(page, leaf);

        if (leaf) {
            uint32_t idx = view.lowerBound(key);
            if (idx < view.numKeys() && view.key(idx) == key) {
                // Upsert existing key.
                view.setRowId(idx, rowId);
                pager_.markDirty(pageId);
                return {};
            }
            // Shift right to make room, then insert.
            uint32_t n = view.numKeys();
            for (uint32_t i = n; i > idx; i--) {
                view.setKey(i, view.key(i - 1));
                view.setRowId(i, view.rowId(i - 1));
            }
            view.setKey(idx, key);
            view.setRowId(idx, rowId);
            view.setNumKeys(n + 1);
            pager_.markDirty(pageId);

            if (view.numKeys() <= ORDER) return {};

            // Overflow: split leaf.
            return splitLeaf(pageId, view);
        } else {
            uint32_t idx = view.upperBound(key);
            uint32_t childId = view.child(idx);
            SplitResult childSplit = insertRec(childId, key, rowId);
            if (!childSplit.didSplit) return {};

            // Insert the new separator key + child pointer into this internal node.
            Page& pageAgain = pager_.fetchPage(pageId);
            NodeView v2(pageAgain, false);
            uint32_t n = v2.numKeys();
            for (uint32_t i = n; i > idx; i--) {
                v2.setKey(i, v2.key(i - 1));
                v2.setChild(i + 1, v2.child(i));
            }
            v2.setKey(idx, childSplit.upKey);
            v2.setChild(idx + 1, childSplit.newPageId);
            v2.setNumKeys(n + 1);
            pager_.markDirty(pageId);

            if (v2.numKeys() <= ORDER) return {};
            return splitInternal(pageId, v2);
        }
    }

    SplitResult splitLeaf(uint32_t pageId, NodeView& view) {
        uint32_t n = view.numKeys();
        uint32_t mid = n / 2;

        uint32_t newPageId = pager_.allocatePage();
        Page& newPage = pager_.fetchPage(newPageId);
        newPage.header()->type = PageType::BTREE_LEAF;
        newPage.header()->pageId = newPageId;
        NodeView newView(newPage, true);

        // Move entries [mid, n) into new leaf.
        uint32_t moveCount = n - mid;
        for (uint32_t i = 0; i < moveCount; i++) {
            newView.setKey(i, view.key(mid + i));
            newView.setRowId(i, view.rowId(mid + i));
        }
        newView.setNumKeys(moveCount);
        newView.setNextLeaf(view.nextLeaf());

        view.setNumKeys(mid);
        view.setNextLeaf(newPageId);

        pager_.markDirty(pageId);
        pager_.markDirty(newPageId);

        SplitResult r;
        r.didSplit = true;
        r.upKey = newView.key(0); // first key of right leaf is the separator
        r.newPageId = newPageId;
        return r;
    }

    SplitResult splitInternal(uint32_t pageId, NodeView& view) {
        uint32_t n = view.numKeys();
        uint32_t mid = n / 2;
        int64_t upKey = view.key(mid); // this key moves UP, not copied

        uint32_t newPageId = pager_.allocatePage();
        Page& newPage = pager_.fetchPage(newPageId);
        newPage.header()->type = PageType::BTREE_INTERNAL;
        newPage.header()->pageId = newPageId;
        NodeView newView(newPage, false);

        uint32_t rightCount = n - mid - 1;
        for (uint32_t i = 0; i < rightCount; i++) {
            newView.setKey(i, view.key(mid + 1 + i));
        }
        for (uint32_t i = 0; i <= rightCount; i++) {
            newView.setChild(i, view.child(mid + 1 + i));
        }
        newView.setNumKeys(rightCount);

        view.setNumKeys(mid);

        pager_.markDirty(pageId);
        pager_.markDirty(newPageId);

        SplitResult r;
        r.didSplit = true;
        r.upKey = upKey;
        r.newPageId = newPageId;
        return r;
    }

    // Simplified delete: removes the key from its leaf. Does NOT rebalance
    // (no borrow/merge across siblings) -- acceptable for this project's
    // scope since we tombstone at the storage layer; the index just needs
    // to stop pointing at removed rows. Underfull nodes are fine correctness-
    // wise, they just cost a bit of extra space until a future insert reuses it.
    bool removeRec(uint32_t pageId, int64_t key) {
        Page& page = pager_.fetchPage(pageId);
        bool leaf = page.header()->type == PageType::BTREE_LEAF;
        NodeView view(page, leaf);
        if (leaf) {
            uint32_t idx = view.lowerBound(key);
            if (idx >= view.numKeys() || view.key(idx) != key) return false;
            uint32_t n = view.numKeys();
            for (uint32_t i = idx; i + 1 < n; i++) {
                view.setKey(i, view.key(i + 1));
                view.setRowId(i, view.rowId(i + 1));
            }
            view.setNumKeys(n - 1);
            pager_.markDirty(pageId);
            return true;
        } else {
            uint32_t idx = view.upperBound(key);
            uint32_t childId = view.child(idx);
            return removeRec(childId, key);
        }
    }

    Pager& pager_;
    uint32_t rootPageId_;
};

// --- out-of-line constexpr helpers needing ORDER, defined after class ---
constexpr uint32_t BTree::NodeView::maxEntries() { return BTree::CAPACITY; }
constexpr size_t BTree::NodeView::keysAreaBytes() { return BTree::CAPACITY * sizeof(int64_t); }

} // namespace minidb
