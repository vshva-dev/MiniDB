#pragma once
#include "types.h"
#include <string>
#include <vector>
#include <memory>

namespace minidb {

enum class StmtType {
    CREATE_TABLE, INSERT, SELECT, DELETE, UPDATE
};

enum class CompareOp { EQ, NEQ, LT, LTE, GT, GTE };

// A single WHERE clause condition: column OP literal.
// (Only conjunctions of simple comparisons are supported -- enough for
// this project's scope; combined with AND.)
struct Condition {
    std::string column;
    CompareOp op;
    Value literal;
};

struct CreateTableStmt {
    std::string tableName;
    std::vector<ColumnDef> columns;
    std::string primaryKeyColumn; // empty if none declared; defaults to "id" if present
};

struct InsertStmt {
    std::string tableName;
    std::vector<std::string> columns; // may be empty -> means "all columns in schema order"
    std::vector<Value> values;
};

struct SelectStmt {
    std::string tableName;
    std::vector<std::string> columns; // empty (or {"*"}) -> all columns
    std::vector<Condition> whereConds; // ANDed together
};

struct DeleteStmt {
    std::string tableName;
    std::vector<Condition> whereConds;
};

struct UpdateStmt {
    std::string tableName;
    std::vector<std::pair<std::string, Value>> assignments;
    std::vector<Condition> whereConds;
};

struct Statement {
    StmtType type;
    CreateTableStmt createTable;
    InsertStmt insert;
    SelectStmt select;
    DeleteStmt del;
    UpdateStmt update;
};

} // namespace minidb
