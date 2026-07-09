#pragma once
#include "types.h"
#include "pager.h"
#include "table_storage.h"
#include "btree.h"
#include <unordered_map>
#include <memory>
#include <fstream>
#include <sstream>

namespace minidb {

// One entry per table: its schema, its data-page chain, and (optionally)
// a B+ tree index on a chosen key column (we index "id" if present, since
// that's this project's primary use case -- see stage 4/8).
struct TableEntry {
    Schema schema;
    uint32_t firstPageId;
    std::string indexedColumn; // empty if no index
    uint32_t btreeRootPageId = Pager::INVALID_PAGE;
    std::unique_ptr<TableStorage> storage;
    std::unique_ptr<BTree> index;
};

// The Catalog is the generalized-schema layer (stage 8): rather than one
// hardcoded Row/table, it supports arbitrary tables with arbitrary
// column sets, each backed by its own page chain and optional index.
// Catalog metadata (table -> schema/pageIds) is persisted as a small
// human-readable text file alongside the .db file, since it changes
// rarely and doesn't need paged binary storage.
class Catalog {
public:
    Catalog(Pager& pager, std::string catalogPath)
        : pager_(pager), catalogPath_(std::move(catalogPath)) {
        load();
    }

    ~Catalog() { save(); }

    bool hasTable(const std::string& name) const {
        return tables_.find(name) != tables_.end();
    }

    TableEntry& getTable(const std::string& name) {
        auto it = tables_.find(name);
        if (it == tables_.end()) throw std::runtime_error("No such table: " + name);
        return *it->second;
    }

    // Creates a new table with its own data-page chain, and a B+ tree
    // index on `id` if the schema has an integer column named "id"
    // (or an explicitly declared primary key column).
    void createTable(const Schema& schema, const std::string& primaryKeyHint) {
        if (hasTable(schema.tableName))
            throw std::runtime_error("Table already exists: " + schema.tableName);

        auto entry = std::make_unique<TableEntry>();
        entry->schema = schema;
        entry->firstPageId = TableStorage::createFirstPage(pager_);
        entry->storage = std::make_unique<TableStorage>(pager_, schema, entry->firstPageId);

        std::string pkCol = !primaryKeyHint.empty() ? primaryKeyHint : "id";
        int idx = schema.columnIndex(pkCol);
        if (idx >= 0 && schema.columns[idx].type == ColumnType::INT) {
            entry->indexedColumn = pkCol;
            entry->btreeRootPageId = BTree::createEmpty(pager_);
            entry->index = std::make_unique<BTree>(pager_, entry->btreeRootPageId);
        }

        tables_[schema.tableName] = std::move(entry);
        save();
    }

    std::vector<std::string> tableNames() const {
        std::vector<std::string> names;
        for (auto& [name, _] : tables_) names.push_back(name);
        return names;
    }

    void saveNow() { save(); }

private:
    Pager& pager_;
    std::string catalogPath_;
    std::unordered_map<std::string, std::unique_ptr<TableEntry>> tables_;

    // Format (plain text, one table per block):
    //   TABLE <name> <firstPageId> <indexedColumn|-> <btreeRootPageId|-1>
    //   COLS <count>
    //   <colName> <colType>
    //   ...
    void save() {
        std::ofstream out(catalogPath_, std::ios::trunc);
        if (!out.is_open()) return; // best-effort; don't crash on shutdown
        for (auto& [name, entry] : tables_) {
            // The B+ tree root can change (root split) after inserts, so
            // always pull the current root from the live index before
            // writing it out -- otherwise the catalog goes stale.
            if (entry->index) entry->btreeRootPageId = entry->index->rootPageId();
            out << "TABLE " << name << " " << entry->firstPageId << " "
                << (entry->indexedColumn.empty() ? "-" : entry->indexedColumn) << " "
                << (int64_t)(entry->index ? entry->btreeRootPageId : (uint32_t)-1) << "\n";
            out << "COLS " << entry->schema.columns.size() << "\n";
            for (auto& col : entry->schema.columns) {
                out << col.name << " " << columnTypeName(col.type) << "\n";
            }
        }
    }

    void load() {
        std::ifstream in(catalogPath_);
        if (!in.is_open()) return; // no catalog yet -- fresh database
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            std::istringstream iss(line);
            std::string tag;
            iss >> tag;
            if (tag != "TABLE") continue;
            auto entry = std::make_unique<TableEntry>();
            std::string name, indexedColStr;
            int64_t btreeRootRaw;
            iss >> name >> entry->firstPageId >> indexedColStr >> btreeRootRaw;
            entry->indexedColumn = (indexedColStr == "-") ? "" : indexedColStr;
            entry->btreeRootPageId = (uint32_t)btreeRootRaw;

            std::string colsTag;
            size_t numCols;
            std::getline(in, line);
            std::istringstream colsLine(line);
            colsLine >> colsTag >> numCols;

            Schema schema;
            schema.tableName = name;
            for (size_t i = 0; i < numCols; i++) {
                std::getline(in, line);
                std::istringstream colLine(line);
                std::string colName, colType;
                colLine >> colName >> colType;
                schema.columns.push_back({colName, columnTypeFromName(colType)});
            }
            entry->schema = schema;
            entry->storage = std::make_unique<TableStorage>(pager_, schema, entry->firstPageId);
            if (!entry->indexedColumn.empty() && entry->btreeRootPageId != (uint32_t)-1) {
                entry->index = std::make_unique<BTree>(pager_, entry->btreeRootPageId);
            }
            tables_[name] = std::move(entry);
        }
    }
};

} // namespace minidb
