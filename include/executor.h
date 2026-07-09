#pragma once
#include "ast.h"
#include "catalog.h"
#include <iostream>
#include <iomanip>
#include <sstream>

namespace minidb {

struct QueryResult {
    bool ok = true;
    std::string message;                 // status message (e.g. "1 row inserted")
    std::vector<std::string> columnNames; // for SELECT
    std::vector<Row> rows;                // for SELECT
    bool usedIndex = false;               // for diagnostics/benchmarking: did we index-scan or full-scan?
};

// Stage 7: the executor is the "brain" that connects parsed SQL to actual
// storage + index operations. For any WHERE clause on the table's indexed
// column with an equality or range-compatible operator, it chooses an
// index scan; otherwise it falls back to a full linear scan.
class Executor {
public:
    explicit Executor(Catalog& catalog) : catalog_(catalog) {}

    QueryResult execute(const Statement& stmt) {
        switch (stmt.type) {
            case StmtType::CREATE_TABLE: return execCreateTable(stmt.createTable);
            case StmtType::INSERT: return execInsert(stmt.insert);
            case StmtType::SELECT: return execSelect(stmt.select);
            case StmtType::DELETE: return execDelete(stmt.del);
            case StmtType::UPDATE: return execUpdate(stmt.update);
        }
        QueryResult r; r.ok = false; r.message = "Unknown statement type";
        return r;
    }

private:
    Catalog& catalog_;

    static bool compare(const Value& a, CompareOp op, const Value& b) {
        switch (op) {
            case CompareOp::EQ:  return a == b;
            case CompareOp::NEQ: return !(a == b);
            case CompareOp::LT:  return a < b;
            case CompareOp::LTE: return a <= b;
            case CompareOp::GT:  return a > b;
            case CompareOp::GTE: return a >= b;
        }
        return false;
    }

    static bool rowMatches(const Schema& schema, const Row& row, const std::vector<Condition>& conds) {
        for (auto& c : conds) {
            int idx = schema.columnIndex(c.column);
            if (idx < 0) throw std::runtime_error("No such column: " + c.column);
            if (!compare(row[idx], c.op, c.literal)) return false;
        }
        return true;
    }

    // If there's exactly one condition on the indexed column, and it's an
    // operator the B+ tree can serve directly, return the [lo, hi] bounds
    // for an index range scan. Otherwise return false (caller falls back
    // to full scan).
    static bool tryGetIndexBounds(const TableEntry& entry, const std::vector<Condition>& conds,
                                   std::optional<int64_t>& lo, std::optional<int64_t>& hi,
                                   const Condition*& eqCond) {
        if (entry.indexedColumn.empty()) return false;
        eqCond = nullptr;
        bool foundIndexCond = false;
        for (auto& c : conds) {
            if (c.column != entry.indexedColumn) continue;
            if (c.literal.type != ColumnType::INT) continue;
            int64_t v = c.literal.intVal;
            switch (c.op) {
                case CompareOp::EQ:  lo = v; hi = v; eqCond = &c; foundIndexCond = true; break;
                case CompareOp::GT:  lo = v + 1; foundIndexCond = true; break;
                case CompareOp::GTE: lo = v; foundIndexCond = true; break;
                case CompareOp::LT:  hi = v - 1; foundIndexCond = true; break;
                case CompareOp::LTE: hi = v; foundIndexCond = true; break;
                default: break; // NEQ isn't index-friendly
            }
        }
        return foundIndexCond;
    }

    QueryResult execCreateTable(const CreateTableStmt& stmt) {
        Schema schema;
        schema.tableName = stmt.tableName;
        schema.columns = stmt.columns;
        catalog_.createTable(schema, stmt.primaryKeyColumn);
        QueryResult r;
        r.message = "Table '" + stmt.tableName + "' created.";
        return r;
    }

    QueryResult execInsert(const InsertStmt& stmt) {
        TableEntry& entry = catalog_.getTable(stmt.tableName);
        const Schema& schema = entry.schema;

        Row row(schema.columns.size());
        if (stmt.columns.empty()) {
            if (stmt.values.size() != schema.columns.size())
                throw std::runtime_error("Column count mismatch in INSERT");
            row = stmt.values;
        } else {
            if (stmt.columns.size() != stmt.values.size())
                throw std::runtime_error("Column/value count mismatch in INSERT");
            // default-initialize by type
            for (size_t i = 0; i < schema.columns.size(); i++) {
                row[i] = (schema.columns[i].type == ColumnType::INT)
                              ? Value::makeInt(0) : Value::makeText("");
            }
            for (size_t i = 0; i < stmt.columns.size(); i++) {
                int idx = schema.columnIndex(stmt.columns[i]);
                if (idx < 0) throw std::runtime_error("No such column: " + stmt.columns[i]);
                row[idx] = stmt.values[i];
            }
        }

        RowId rid = entry.storage->insert(row);
        if (entry.index && !entry.indexedColumn.empty()) {
            int idx = schema.columnIndex(entry.indexedColumn);
            entry.index->insert(row[idx].intVal, rid);
        }
        QueryResult r;
        r.message = "1 row inserted.";
        return r;
    }

    QueryResult execSelect(const SelectStmt& stmt) {
        TableEntry& entry = catalog_.getTable(stmt.tableName);
        const Schema& schema = entry.schema;

        std::vector<int> projIdx;
        std::vector<std::string> colNames;
        if (stmt.columns.empty()) {
            for (size_t i = 0; i < schema.columns.size(); i++) {
                projIdx.push_back((int)i);
                colNames.push_back(schema.columns[i].name);
            }
        } else {
            for (auto& cname : stmt.columns) {
                int idx = schema.columnIndex(cname);
                if (idx < 0) throw std::runtime_error("No such column: " + cname);
                projIdx.push_back(idx);
                colNames.push_back(cname);
            }
        }

        QueryResult result;
        result.columnNames = colNames;

        std::optional<int64_t> lo, hi;
        const Condition* eqCond = nullptr;
        bool useIndex = entry.index && tryGetIndexBounds(entry, stmt.whereConds, lo, hi, eqCond);

        auto emit = [&](const Row& row) {
            if (!rowMatches(schema, row, stmt.whereConds)) return;
            Row projected;
            for (int idx : projIdx) projected.push_back(row[idx]);
            result.rows.push_back(std::move(projected));
        };

        if (useIndex) {
            result.usedIndex = true;
            entry.index->rangeScan(lo, hi, [&](int64_t /*key*/, RowId rid) {
                Row row;
                if (entry.storage->get(rid, row)) emit(row);
            });
        } else {
            entry.storage->scan([&](RowId /*rid*/, const Row& row) { emit(row); });
        }

        result.message = std::to_string(result.rows.size()) + " row(s) returned"
                          + (useIndex ? " [index scan]" : " [full scan]") + ".";
        return result;
    }

    QueryResult execDelete(const DeleteStmt& stmt) {
        TableEntry& entry = catalog_.getTable(stmt.tableName);
        const Schema& schema = entry.schema;

        std::vector<RowId> toDelete;
        std::vector<int64_t> keysToDelete;
        int indexedColIdx = entry.indexedColumn.empty() ? -1 : schema.columnIndex(entry.indexedColumn);

        std::optional<int64_t> lo, hi;
        const Condition* eqCond = nullptr;
        bool useIndex = entry.index && tryGetIndexBounds(entry, stmt.whereConds, lo, hi, eqCond);

        auto consider = [&](RowId rid, const Row& row) {
            if (!rowMatches(schema, row, stmt.whereConds)) return;
            toDelete.push_back(rid);
            if (indexedColIdx >= 0) keysToDelete.push_back(row[indexedColIdx].intVal);
        };

        if (useIndex) {
            entry.index->rangeScan(lo, hi, [&](int64_t /*key*/, RowId rid) {
                Row row;
                if (entry.storage->get(rid, row)) consider(rid, row);
            });
        } else {
            entry.storage->scan([&](RowId rid, const Row& row) { consider(rid, row); });
        }

        for (auto rid : toDelete) entry.storage->remove(rid);
        if (entry.index) for (auto k : keysToDelete) entry.index->remove(k);

        QueryResult r;
        r.message = std::to_string(toDelete.size()) + " row(s) deleted"
                    + (useIndex ? " [index scan]" : " [full scan]") + ".";
        return r;
    }

    QueryResult execUpdate(const UpdateStmt& stmt) {
        TableEntry& entry = catalog_.getTable(stmt.tableName);
        const Schema& schema = entry.schema;
        int indexedColIdx = entry.indexedColumn.empty() ? -1 : schema.columnIndex(entry.indexedColumn);

        std::vector<std::pair<RowId, Row>> toUpdate;
        std::vector<int64_t> oldKeysForUpdated; // parallel to toUpdate, only meaningful if indexedColIdx >= 0

        std::optional<int64_t> lo, hi;
        const Condition* eqCond = nullptr;
        bool useIndex = entry.index && tryGetIndexBounds(entry, stmt.whereConds, lo, hi, eqCond);

        auto consider = [&](RowId rid, const Row& row) {
            if (!rowMatches(schema, row, stmt.whereConds)) return;
            Row updated = row;
            for (auto& [col, val] : stmt.assignments) {
                int idx = schema.columnIndex(col);
                if (idx < 0) throw std::runtime_error("No such column: " + col);
                updated[idx] = val;
            }
            if (indexedColIdx >= 0) oldKeysForUpdated.push_back(row[indexedColIdx].intVal);
            toUpdate.push_back({rid, updated});
        };

        if (useIndex) {
            entry.index->rangeScan(lo, hi, [&](int64_t /*key*/, RowId rid) {
                Row row;
                if (entry.storage->get(rid, row)) consider(rid, row);
            });
        } else {
            entry.storage->scan([&](RowId rid, const Row& row) { consider(rid, row); });
        }

        for (auto& [rid, newRow] : toUpdate) {
            entry.storage->update(rid, newRow);
        }
        // If the indexed column's value changed, its index entry must move:
        // remove the stale old-key entry, then (up)insert the new key. Doing
        // an insert alone would leave two entries pointing at the same row
        // whenever the key actually changed.
        if (indexedColIdx >= 0 && entry.index) {
            for (size_t i = 0; i < toUpdate.size(); i++) {
                auto& [rid, newRow] = toUpdate[i];
                int64_t oldKey = oldKeysForUpdated[i];
                int64_t newKey = newRow[indexedColIdx].intVal;
                if (newKey != oldKey) entry.index->remove(oldKey);
                entry.index->insert(newKey, rid);
            }
        }

        QueryResult r;
        r.message = std::to_string(toUpdate.size()) + " row(s) updated"
                    + (useIndex ? " [index scan]" : " [full scan]") + ".";
        return r;
    }
};

// Pretty-print a QueryResult as a simple text table.
inline void printResult(const QueryResult& r) {
    if (!r.ok) {
        std::cout << "Error: " << r.message << "\n";
        return;
    }
    if (!r.columnNames.empty()) {
        for (auto& c : r.columnNames) std::cout << std::left << std::setw(16) << c;
        std::cout << "\n";
        for (size_t i = 0; i < r.columnNames.size(); i++) std::cout << std::string(15, '-') << " ";
        std::cout << "\n";
        for (auto& row : r.rows) {
            for (auto& v : row) std::cout << std::left << std::setw(16) << v.toString();
            std::cout << "\n";
        }
    }
    std::cout << r.message << "\n";
}

} // namespace minidb
