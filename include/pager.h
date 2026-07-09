#pragma once
#include "page.h"
#include <fstream>
#include <unordered_map>
#include <list>
#include <string>
#include <memory>
#include <stdexcept>
#include <iostream>

namespace minidb {

// The Pager is the only thing that talks to the actual file on disk.
// Everything above it (data pages, B+ tree) works purely in terms of
// page IDs and never seeks/reads/writes bytes directly.
//
// This is "stage 3": rather than loading the whole file into RAM,
// we keep a bounded LRU cache of pages and fault pages in/out from disk.
class Pager {
public:
    explicit Pager(const std::string& filename, size_t cacheCapacity = 128)
        : filename_(filename), capacity_(cacheCapacity) {
        // Open for read+write; create if it doesn't exist.
        file_.open(filename_, std::ios::in | std::ios::out | std::ios::binary);
        if (!file_.is_open()) {
            // Create new file.
            std::ofstream create(filename_, std::ios::binary);
            create.close();
            file_.open(filename_, std::ios::in | std::ios::out | std::ios::binary);
            if (!file_.is_open())
                throw std::runtime_error("Could not open/create db file: " + filename_);
        }
        file_.seekg(0, std::ios::end);
        std::streampos size = file_.tellg();
        numPages_ = static_cast<uint32_t>(size / PAGE_SIZE);
    }

    ~Pager() {
        flushAll();
        if (file_.is_open()) file_.close();
    }

    uint32_t numPages() const { return numPages_; }

    // Allocate a brand-new page (either from the free-list or by
    // growing the file), returning its page id.
    uint32_t allocatePage() {
        if (freeListHead_ != INVALID_PAGE) {
            uint32_t reused = freeListHead_;
            Page& p = fetchPage(reused);
            freeListHead_ = p.header()->nextFreePage;
            p.header()->nextFreePage = INVALID_PAGE;
            return reused;
        }
        uint32_t id = numPages_++;
        Page blank;
        blank.header()->pageId = id;
        blank.header()->type = PageType::FREE;
        blank.header()->numSlots = 0;
        blank.header()->nextFreePage = INVALID_PAGE;
        writePageToDisk(id, blank);
        return id;
    }

    // Return a page to the free-list so its space can be reused
    // (stage 5: reclaiming space instead of growing the file forever).
    void freePage(uint32_t pageId) {
        Page& p = fetchPage(pageId);
        p.header()->type = PageType::FREE;
        p.header()->numSlots = 0;
        p.header()->nextFreePage = freeListHead_;
        freeListHead_ = pageId;
        markDirty(pageId);
    }

    // Fetch a page into the cache (if not already there) and return a reference.
    Page& fetchPage(uint32_t pageId) {
        auto it = cache_.find(pageId);
        if (it != cache_.end()) {
            touch(pageId);
            return *it->second.page;
        }
        // Load from disk.
        auto page = std::make_unique<Page>();
        readPageFromDisk(pageId, *page);
        Page* raw = page.get();
        cache_[pageId] = CacheEntry{std::move(page), false, {}};
        lruList_.push_front(pageId);
        cache_[pageId].lruIt = lruList_.begin();
        evictIfNeeded();
        return *raw;
    }

    void markDirty(uint32_t pageId) {
        auto it = cache_.find(pageId);
        if (it != cache_.end()) it->second.dirty = true;
        touch(pageId);
    }

    void flushAll() {
        for (auto& [id, entry] : cache_) {
            if (entry.dirty) {
                writePageToDisk(id, *entry.page);
                entry.dirty = false;
            }
        }
        file_.flush();
    }

    // Persist free-list head + numPages via a reserved meta page (page 0).
    void writeMeta(uint32_t rootPageId, uint32_t metaVersion = 1) {
        Page& meta = fetchPage(0);
        meta.header()->type = PageType::META;
        meta.header()->pageId = 0;
        meta.header()->numSlots = metaVersion;
        MetaBody* mb = reinterpret_cast<MetaBody*>(meta.body());
        mb->rootPageId = rootPageId;
        mb->freeListHead = freeListHead_;
        markDirty(0);
        flushAll();
    }

    // returns rootPageId, or INVALID_PAGE if no meta yet
    uint32_t readMeta() {
        if (numPages_ == 0) return INVALID_PAGE;
        Page& meta = fetchPage(0);
        if (meta.header()->type != PageType::META) return INVALID_PAGE;
        MetaBody* mb = reinterpret_cast<MetaBody*>(meta.body());
        freeListHead_ = mb->freeListHead;
        return mb->rootPageId;
    }

    static constexpr uint32_t INVALID_PAGE = 0xFFFFFFFF;

private:
    struct MetaBody {
        uint32_t rootPageId;
        uint32_t freeListHead;
    };

    struct CacheEntry {
        std::unique_ptr<Page> page;
        bool dirty;
        std::list<uint32_t>::iterator lruIt;
    };

    void touch(uint32_t pageId) {
        auto it = cache_.find(pageId);
        if (it == cache_.end()) return;
        lruList_.erase(it->second.lruIt);
        lruList_.push_front(pageId);
        it->second.lruIt = lruList_.begin();
    }

    void evictIfNeeded() {
        while (cache_.size() > capacity_) {
            uint32_t victim = lruList_.back();
            auto it = cache_.find(victim);
            if (it != cache_.end()) {
                if (it->second.dirty) {
                    writePageToDisk(victim, *it->second.page);
                }
                cache_.erase(it);
            }
            lruList_.pop_back();
        }
    }

    void readPageFromDisk(uint32_t pageId, Page& page) {
        if (pageId >= numPages_) {
            // New page beyond current EOF; return zeroed page.
            page = Page{};
            page.header()->pageId = pageId;
            return;
        }
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(pageId) * PAGE_SIZE, std::ios::beg);
        file_.read(reinterpret_cast<char*>(page.data.data()), PAGE_SIZE);
        if (!file_) {
            // Short read (e.g. sparse growth) -- treat as blank page.
            page = Page{};
            page.header()->pageId = pageId;
        }
    }

    void writePageToDisk(uint32_t pageId, const Page& page) {
        file_.clear();
        file_.seekp(static_cast<std::streamoff>(pageId) * PAGE_SIZE, std::ios::beg);
        file_.write(reinterpret_cast<const char*>(page.data.data()), PAGE_SIZE);
        // Note: no flush() here on purpose. Flushing every single page write
        // is extremely slow for bulk inserts (each flush is effectively a
        // sync-like round trip). Instead we rely on explicit flushAll() calls
        // at natural checkpoints (end of REPL statement, destructor, or
        // whenever the caller wants a durability guarantee). Since this
        // project intentionally skips the write-ahead log (stretch stage 9),
        // a crash between writes and the next flushAll() can lose recent
        // pages -- that tradeoff is the direct, honest cost of not having a WAL.
        if (pageId >= numPages_) numPages_ = pageId + 1;
    }

    std::string filename_;
    std::fstream file_;
    uint32_t numPages_ = 0;
    size_t capacity_;
    uint32_t freeListHead_ = INVALID_PAGE;

    std::unordered_map<uint32_t, CacheEntry> cache_;
    std::list<uint32_t> lruList_; // front = most recently used
};

} // namespace minidb
