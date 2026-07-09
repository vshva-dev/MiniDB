#pragma once
#include <string>
#include <vector>
#include <variant>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace minidb {

// ---- Column types supported by the engine ----
enum class ColumnType : uint8_t {
    INT = 0,
    TEXT = 1
};

inline std::string columnTypeName(ColumnType t) {
    switch (t) {
        case ColumnType::INT: return "INT";
        case ColumnType::TEXT: return "TEXT";
    }
    return "UNKNOWN";
}

inline ColumnType columnTypeFromName(const std::string& name) {
    if (name == "INT" || name == "INTEGER") return ColumnType::INT;
    if (name == "TEXT" || name == "VARCHAR" || name == "STRING") return ColumnType::TEXT;
    throw std::runtime_error("Unknown column type: " + name);
}

// A Value is either a 64-bit integer or a text string.
// Fixed max text length keeps row serialization simple & fixed-size,
// which is what lets us do fixed-offset paged storage.
constexpr size_t MAX_TEXT_LEN = 64; // bytes, including implicit trimming

struct Value {
    ColumnType type;
    int64_t intVal = 0;
    std::string textVal; // truncated to MAX_TEXT_LEN on write

    Value() : type(ColumnType::INT), intVal(0) {}
    static Value makeInt(int64_t v) {
        Value val; val.type = ColumnType::INT; val.intVal = v; return val;
    }
    static Value makeText(const std::string& s) {
        Value val; val.type = ColumnType::TEXT;
        val.textVal = s.substr(0, MAX_TEXT_LEN);
        return val;
    }

    std::string toString() const {
        if (type == ColumnType::INT) return std::to_string(intVal);
        return textVal;
    }

    bool operator==(const Value& o) const {
        if (type != o.type) return false;
        if (type == ColumnType::INT) return intVal == o.intVal;
        return textVal == o.textVal;
    }
    bool operator<(const Value& o) const {
        if (type == ColumnType::INT) return intVal < o.intVal;
        return textVal < o.textVal;
    }
    bool operator<=(const Value& o) const { return *this < o || *this == o; }
    bool operator>(const Value& o) const { return !(*this <= o); }
    bool operator>=(const Value& o) const { return !(*this < o); }
};

struct ColumnDef {
    std::string name;
    ColumnType type;
};

struct Schema {
    std::string tableName;
    std::vector<ColumnDef> columns;

    int columnIndex(const std::string& name) const {
        for (size_t i = 0; i < columns.size(); i++)
            if (columns[i].name == name) return (int)i;
        return -1;
    }

    // Fixed serialized size of one row for this schema.
    size_t rowSize() const {
        size_t sz = 1; // 1 byte tombstone/valid flag
        for (auto& c : columns) {
            sz += (c.type == ColumnType::INT) ? sizeof(int64_t) : MAX_TEXT_LEN;
        }
        return sz;
    }
};

// A Row is an ordered list of Values matching a Schema's columns.
using Row = std::vector<Value>;

} // namespace minidb
