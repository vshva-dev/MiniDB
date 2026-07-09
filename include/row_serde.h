#pragma once
#include "types.h"
#include <cstring>

namespace minidb {

// Serializes/deserializes a Row to/from a fixed-size byte buffer,
// laid out according to the table's Schema. Layout is:
//   [1 byte: valid flag] [col0 bytes] [col1 bytes] ...
// INT columns are 8 bytes (int64_t), TEXT columns are MAX_TEXT_LEN
// bytes (null-padded). This fixed-offset layout is what lets us
// pack many rows into a page and index into them directly.
class RowSerde {
public:
    static void serialize(const Schema& schema, const Row& row, uint8_t* buf, bool valid = true) {
        buf[0] = valid ? 1 : 0;
        size_t offset = 1;
        for (size_t i = 0; i < schema.columns.size(); i++) {
            const auto& col = schema.columns[i];
            const Value& v = row[i];
            if (col.type == ColumnType::INT) {
                int64_t iv = v.intVal;
                std::memcpy(buf + offset, &iv, sizeof(int64_t));
                offset += sizeof(int64_t);
            } else {
                std::memset(buf + offset, 0, MAX_TEXT_LEN);
                std::memcpy(buf + offset, v.textVal.data(),
                            std::min(v.textVal.size(), MAX_TEXT_LEN));
                offset += MAX_TEXT_LEN;
            }
        }
    }

    static bool isValid(const uint8_t* buf) {
        return buf[0] != 0;
    }

    static Row deserialize(const Schema& schema, const uint8_t* buf) {
        Row row;
        row.reserve(schema.columns.size());
        size_t offset = 1;
        for (const auto& col : schema.columns) {
            if (col.type == ColumnType::INT) {
                int64_t iv;
                std::memcpy(&iv, buf + offset, sizeof(int64_t));
                row.push_back(Value::makeInt(iv));
                offset += sizeof(int64_t);
            } else {
                char tmp[MAX_TEXT_LEN + 1] = {0};
                std::memcpy(tmp, buf + offset, MAX_TEXT_LEN);
                row.push_back(Value::makeText(std::string(tmp)));
                offset += MAX_TEXT_LEN;
            }
        }
        return row;
    }
};

} // namespace minidb
