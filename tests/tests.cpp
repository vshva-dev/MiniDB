// Consolidated test suite for minidb, covering every stage:
//   1. In-memory-style insert/select via the executor
//   2. Disk persistence across process restarts
//   3. Paged storage (multi-page chains)
//   4. B+ tree insert/search/range-scan/split-on-overflow
//   5. Delete & update (tombstoning, slot reuse)
//   6/7. SQL tokenizer -> parser -> executor
//   8. Generalized schema (multiple tables, arbitrary columns)
//
// Run with: make test
#include "pager.h"
#include "catalog.h"
#include "tokenizer.h"
#include "parser.h"
#include "executor.h"
#include "table_storage.h"
#include "btree.h"
#include <iostream>
#include <cassert>
#include <cstdio>

using namespace minidb;

static int testsRun = 0;
static int testsPassed = 0;

#define CHECK(cond, msg) do { \
    testsRun++; \
    if (cond) { testsPassed++; } \
    else { std::cout << "  [FAIL] " << msg << " (line " << __LINE__ << ")\n"; } \
} while (0)

static QueryResult run(Executor& ex, const std::string& sql) {
    Tokenizer tok(sql);
    Parser parser(tok.tokenize());
    Statement stmt = parser.parseStatement();
    return ex.execute(stmt);
}

void test_storage_and_btree_core() {
    std::cout << "-- test_storage_and_btree_core --\n";
    remove("/tmp/minidb_test_core.db");
    Pager pager("/tmp/minidb_test_core.db");

    Schema schema;
    schema.tableName = "t";
    schema.columns = {{"id", ColumnType::INT}, {"name", ColumnType::TEXT}};
    uint32_t firstPage = TableStorage::createFirstPage(pager);
    TableStorage table(pager, schema, firstPage);
    uint32_t btreeRoot = BTree::createEmpty(pager);
    BTree btree(pager, btreeRoot);

    const int N = 2000;
    for (int i = 0; i < N; i++) {
        Row row = {Value::makeInt(i), Value::makeText("n" + std::to_string(i))};
        RowId rid = table.insert(row);
        btree.insert(i, rid);
    }

    bool allFound = true;
    for (int i = 0; i < N; i++) {
        auto rid = btree.search(i);
        if (!rid.has_value()) { allFound = false; break; }
        Row r;
        if (!table.get(*rid, r) || r[0].intVal != i) { allFound = false; break; }
    }
    CHECK(allFound, "all 2000 inserted keys found via B+ tree search");

    int rangeCount = 0;
    btree.rangeScan(500, 599, [&](int64_t, RowId) { rangeCount++; });
    CHECK(rangeCount == 100, "range scan [500,599] returns exactly 100 rows");

    auto ridToDelete = btree.search(1000);
    CHECK(ridToDelete.has_value(), "key 1000 exists before delete");
    table.remove(*ridToDelete);
    btree.remove(1000);
    CHECK(!btree.search(1000).has_value(), "key 1000 gone from index after delete");

    int scanCount = 0;
    table.scan([&](RowId, const Row&) { scanCount++; });
    CHECK(scanCount == N - 1, "linear scan count reflects the deletion");
}

void test_sql_end_to_end() {
    std::cout << "-- test_sql_end_to_end --\n";
    remove("/tmp/minidb_test_sql.db");
    remove("/tmp/minidb_test_sql.db.catalog");
    Pager pager("/tmp/minidb_test_sql.db");
    Catalog catalog(pager, "/tmp/minidb_test_sql.db.catalog");
    Executor ex(catalog);

    auto r1 = run(ex, "CREATE TABLE users (id INT PRIMARY KEY, name TEXT, age INT)");
    CHECK(r1.ok, "CREATE TABLE succeeds");

    for (int i = 0; i < 300; i++) {
        auto r = run(ex, "INSERT INTO users (id, name, age) VALUES (" + std::to_string(i) +
                          ", 'user" + std::to_string(i) + "', " + std::to_string(20 + i % 50) + ")");
        CHECK(r.ok, "insert row " + std::to_string(i) + " succeeds");
    }

    auto rEq = run(ex, "SELECT * FROM users WHERE id = 150");
    CHECK(rEq.rows.size() == 1, "point query returns exactly 1 row");
    CHECK(rEq.usedIndex, "point query on id uses the index");
    CHECK(rEq.rows[0][1].textVal == "user150", "point query returns correct row");

    auto rRange = run(ex, "SELECT * FROM users WHERE id >= 10 AND id <= 20");
    CHECK(rRange.rows.size() == 11, "range query returns 11 rows");
    CHECK(rRange.usedIndex, "range query on id uses the index");

    auto rFull = run(ex, "SELECT * FROM users WHERE age = 25");
    CHECK(!rFull.usedIndex, "query on non-indexed column falls back to full scan");

    auto rUpd = run(ex, "UPDATE users SET name = 'renamed' WHERE id = 42");
    CHECK(rUpd.ok, "update succeeds");
    auto rCheck = run(ex, "SELECT * FROM users WHERE id = 42");
    CHECK(rCheck.rows[0][1].textVal == "renamed", "update took effect");

    auto rDel = run(ex, "DELETE FROM users WHERE id = 42");
    CHECK(rDel.ok, "delete succeeds");
    auto rGone = run(ex, "SELECT * FROM users WHERE id = 42");
    CHECK(rGone.rows.empty(), "deleted row no longer found");

    auto rAll = run(ex, "SELECT * FROM users");
    CHECK(rAll.rows.size() == 299, "full table scan reflects the deletion (300-1=299)");
}

void test_persistence_across_restart() {
    std::cout << "-- test_persistence_across_restart --\n";
    std::string db = "/tmp/minidb_test_persist.db";
    std::string cat = db + ".catalog";
    remove(db.c_str());
    remove(cat.c_str());
    {
        Pager pager(db);
        Catalog catalog(pager, cat);
        Executor ex(catalog);
        run(ex, "CREATE TABLE items (id INT PRIMARY KEY, label TEXT)");
        for (int i = 0; i < 400; i++)
            run(ex, "INSERT INTO items (id, label) VALUES (" + std::to_string(i) + ", 'L" + std::to_string(i) + "')");
    } // destructors flush pager + catalog to disk
    {
        Pager pager(db);
        Catalog catalog(pager, cat);
        Executor ex(catalog);
        auto r = run(ex, "SELECT * FROM items WHERE id = 200");
        CHECK(r.rows.size() == 1, "reopened db finds row by index");
        CHECK(r.usedIndex, "reopened db's index still works");
        CHECK(r.rows[0][1].textVal == "L200", "reopened db's row data is correct");

        auto rAll = run(ex, "SELECT * FROM items");
        CHECK(rAll.rows.size() == 400, "reopened db has all 400 rows");
    }
}

void test_generalized_schema_multi_table() {
    std::cout << "-- test_generalized_schema_multi_table --\n";
    remove("/tmp/minidb_test_multi.db");
    remove("/tmp/minidb_test_multi.db.catalog");
    Pager pager("/tmp/minidb_test_multi.db");
    Catalog catalog(pager, "/tmp/minidb_test_multi.db.catalog");
    Executor ex(catalog);

    run(ex, "CREATE TABLE products (id INT PRIMARY KEY, sku TEXT, price INT)");
    run(ex, "CREATE TABLE customers (id INT PRIMARY KEY, email TEXT)");

    run(ex, "INSERT INTO products (id, sku, price) VALUES (1, 'WIDGET-A', 999)");
    run(ex, "INSERT INTO customers (id, email) VALUES (1, 'alice@example.com')");

    auto rProd = run(ex, "SELECT * FROM products WHERE id = 1");
    CHECK(rProd.rows.size() == 1 && rProd.rows[0][1].textVal == "WIDGET-A", "products table independent and correct");

    auto rCust = run(ex, "SELECT * FROM customers WHERE id = 1");
    CHECK(rCust.rows.size() == 1 && rCust.rows[0][1].textVal == "alice@example.com", "customers table independent and correct");
}

int main() {
    test_storage_and_btree_core();
    test_sql_end_to_end();
    test_persistence_across_restart();
    test_generalized_schema_multi_table();

    std::cout << "\n" << testsPassed << "/" << testsRun << " checks passed.\n";
    return (testsPassed == testsRun) ? 0 : 1;
}
