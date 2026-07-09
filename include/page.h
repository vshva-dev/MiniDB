#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include <array>

namespace minidb {

constexpr size_t PAGE_SIZE = 4096;

// Every page on disk starts with this header so we know what kind
// of page it is when we read it back (data page vs B+ tree node, etc).
enum class PageType : uint8_t {
    FREE = 0,
    DATA = 1,
    BTREE_INTERNAL = 2,
    BTREE_LEAF = 3,
    META = 4
};

#pragma pack(push, 1)
struct PageHeader {
    PageType type;
    uint32_t pageId;
    uint32_t numSlots;   // how many records/entries are stored in this page
    uint32_t nextFreePage; // for the free-list (reclaiming deleted pages)
};
#pragma pack(pop)

// Raw fixed-size page buffer. Everything that touches disk moves
// data in units of this struct.
struct Page {
    std::array<uint8_t, PAGE_SIZE> data{};

    PageHeader* header() {
        return reinterpret_cast<PageHeader*>(data.data());
    }
    const PageHeader* header() const {
        return reinterpret_cast<const PageHeader*>(data.data());
    }
    uint8_t* body() { return data.data() + sizeof(PageHeader); }
    const uint8_t* body() const { return data.data() + sizeof(PageHeader); }
    static constexpr size_t bodySize() { return PAGE_SIZE - sizeof(PageHeader); }
};

} // namespace minidb
