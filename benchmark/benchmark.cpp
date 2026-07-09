// Benchmark harness (stage 10): compares B+ tree index lookups vs. a
// full linear scan at 10K / 100K / 1M rows, and reports timings so the
// README can show concrete numbers instead of vague claims.
#include "pager.h"
#include "table_storage.h"
#include "btree.h"
#include "types.h"
#include <iostream>
#include <iomanip>
#include <chrono>
#include <random>
#include <vector>
#include <algorithm>

using namespace minidb;
using Clock = std::chrono::high_resolution_clock;

struct BenchResult {
    size_t n;
    double insertMs;
    double indexLookupMs;   // total time for all lookups via B+ tree
    double linearScanMs;    // total time for all lookups via full linear scan
    double indexLookupUs;   // average per-lookup, microseconds
    double linearScanUs;
};

static double elapsedMs(Clock::time_point start, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

BenchResult runBenchmark(size_t n, size_t numLookups) {
    
    std::string dbPath = "benchmark/minidb_bench_" + std::to_string(n) + ".db";
    remove(dbPath.c_str());

    Pager pager(dbPath, /*cacheCapacity=*/16384);
    Schema schema;
    schema.tableName = "bench";
    schema.columns = {{"id", ColumnType::INT}, {"payload", ColumnType::TEXT}};

    uint32_t firstPage = TableStorage::createFirstPage(pager);
    TableStorage table(pager, schema, firstPage);
    uint32_t btreeRoot = BTree::createEmpty(pager);
    BTree btree(pager, btreeRoot);

    // Insert n rows with shuffled ids (so the B+ tree isn't trivially
    // built in sorted order only, which would be an easy case).
    std::vector<int64_t> ids(n);
    for (size_t i = 0; i < n; i++) ids[i] = (int64_t)i;
    std::mt19937 rng(42);
    std::shuffle(ids.begin(), ids.end(), rng);

    // We still need to remember RowId per id for the linear-scan baseline
    // to compare fairly (linear scan finds it by scanning row data itself,
    // not using any id->RowId shortcut).
    auto t0 = Clock::now();
    for (int64_t id : ids) {
        Row row = {Value::makeInt(id), Value::makeText("payload_" + std::to_string(id))};
        RowId rid = table.insert(row);
        btree.insert(id, rid);
    }
    pager.flushAll();
    auto t1 = Clock::now();

    // Pick random ids to look up (mix of hits across the full key range).
    std::vector<int64_t> lookupIds(numLookups);
    std::uniform_int_distribution<int64_t> dist(0, (int64_t)n - 1);
    for (size_t i = 0; i < numLookups; i++) lookupIds[i] = dist(rng);

    // --- B+ tree indexed lookup ---
    volatile int64_t sinkIndex = 0; // prevent optimizing away the loop
    auto t2 = Clock::now();
    for (int64_t id : lookupIds) {
        auto rid = btree.search(id);
        if (rid.has_value()) {
            Row r;
            table.get(*rid, r);
            sinkIndex += r[0].intVal;
        }
    }
    auto t3 = Clock::now();

    // --- Linear scan lookup (the "slow path" baseline) ---
    volatile int64_t sinkScan = 0;
    auto t4 = Clock::now();
    for (int64_t id : lookupIds) {
        bool found = false;
        table.scan([&](RowId /*rid*/, const Row& row) {
            if (found) return;
            if (row[0].intVal == id) {
                sinkScan += row[0].intVal;
                found = true;
            }
        });
    }
    auto t5 = Clock::now();

    BenchResult res;
    res.n = n;
    res.insertMs = elapsedMs(t0, t1);
    res.indexLookupMs = elapsedMs(t2, t3);
    res.linearScanMs = elapsedMs(t4, t5);
    res.indexLookupUs = (res.indexLookupMs * 1000.0) / numLookups;
    res.linearScanUs = (res.linearScanMs * 1000.0) / numLookups;
    return res;
}

int main(int argc, char** argv) {
    std::cout << "minidb benchmark: B+ tree index scan vs. full linear scan\n";
    std::cout << "=============================================================\n\n";

    // 1M-row linear scan is intentionally slow (that's the whole point of
    // the benchmark), so use fewer lookups at that scale to keep total
    // runtime reasonable while still being statistically meaningful.
    std::vector<std::pair<size_t, size_t>> configs = {
        {10000, 2000},
        {100000, 1000},
        {1000000, 200},
    };

    if (argc > 1 && std::string(argv[1]) == "--quick") {
        configs = {{1000, 200}, {10000, 200}};
    }

    std::vector<BenchResult> results;
    for (auto& [n, lookups] : configs) {
        std::cout << "Running n=" << n << " (" << lookups << " lookups)...\n" << std::flush;
        results.push_back(runBenchmark(n, lookups));
    }

    std::cout << "\n";
    std::cout << std::left
               << std::setw(12) << "Rows"
               << std::setw(14) << "Insert(ms)"
               << std::setw(18) << "B+Tree(us/op)"
               << std::setw(18) << "LinearScan(us/op)"
               << std::setw(12) << "Speedup"
               << "\n";
    std::cout << std::string(74, '-') << "\n";
    for (auto& r : results) {
        double speedup = r.linearScanUs / std::max(r.indexLookupUs, 0.0001);
        std::cout << std::left
                   << std::setw(12) << r.n
                   << std::setw(14) << std::fixed << std::setprecision(1) << r.insertMs
                   << std::setw(18) << std::fixed << std::setprecision(2) << r.indexLookupUs
                   << std::setw(18) << std::fixed << std::setprecision(2) << r.linearScanUs
                   << std::setw(12) << std::fixed << std::setprecision(1) << (std::to_string(speedup) + "x")
                   << "\n";
    }
    std::cout << "\nB+ tree lookup is O(log n); linear scan is O(n) -- the gap widens as rows grow.\n";
    return 0;
}
