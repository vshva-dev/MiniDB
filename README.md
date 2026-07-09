# minidb

A small SQL database engine written from scratch in C++17 — paged disk storage,
a B+ tree index, a hand-rolled SQL tokenizer/parser, and a query executor that
picks index scans over full scans when it can.

Built as a resume/portfolio project to demonstrate systems fundamentals: binary
serialization, page-based storage management, tree data structures on disk,
and a minimal query engine end to end.

## Why this exists

Most "toy database" projects stop at an in-memory hash map. This one goes
further: rows live in fixed-size 4KB pages on disk, a page cache keeps only a
bounded working set in memory (so it doesn't just load the whole file into
RAM), and a real B+ tree index makes lookups `O(log n)` instead of `O(n)` —
with numbers to prove it (see [Benchmarks](#benchmarks)).

## Architecture

```
                         ┌─────────────────────┐
                         │        REPL         │   src/main.cpp
                         │  (reads SQL, prints  │
                         │   results, loops)    │
                         └──────────┬──────────┘
                                    │ SQL text
                                    ▼
                         ┌─────────────────────┐
                         │      Tokenizer       │   tokenizer.h
                         │  SQL text -> tokens  │
                         └──────────┬──────────┘
                                    │ token stream
                                    ▼
                         ┌─────────────────────┐
                         │        Parser        │   parser.h + ast.h
                         │  tokens -> Statement  │
                         │         (AST)         │
                         └──────────┬──────────┘
                                    │ Statement
                                    ▼
                         ┌─────────────────────┐
                         │       Executor        │   executor.h
                         │  chooses index scan   │
                         │  vs. full table scan   │
                         └──────┬───────┬───────┘
                                │       │
                    ┌───────────┘       └───────────┐
                    ▼                                ▼
         ┌─────────────────────┐          ┌─────────────────────┐
         │       Catalog        │          │       B+ Tree        │  btree.h
         │  table name -> schema │  ◄────► │  key -> RowId index  │
         │  + storage + index    │          │  insert/search/range │
         └──────────┬───────────┘          │  scan/delete/split   │
                    │                       └──────────┬──────────┘
                    ▼                                  │
         ┌─────────────────────┐                       │
         │    TableStorage      │  table_storage.h      │
         │  row <-> byte layout │                       │
         │  slotted page chain  │                       │
         └──────────┬───────────┘                       │
                    │                                   │
                    └───────────────┬───────────────────┘
                                    ▼
                         ┌─────────────────────┐
                         │        Pager          │   pager.h
                         │  fixed 4KB pages,      │
                         │  LRU page cache,       │
                         │  free-list reuse       │
                         └──────────┬───────────┘
                                    ▼
                              [ .db file on disk ]
```

Both `TableStorage` (row data) and `BTree` (the index) are just different
interpretations of pages handed out by the same `Pager` — the pager doesn't
know or care whether a page holds table rows or B+ tree nodes.

## What's implemented

| Stage | What it does |
|---|---|
| 1. REPL | Reads SQL from stdin, tokenizes/parses/executes, prints a formatted result table |
| 2. Disk persistence | Every table's rows are serialized to a fixed byte layout and written to a real `.db` file; a database reopened later has all its data and schema back |
| 3. Paged storage | Rows are packed into fixed-size 4KB pages; a bounded LRU page cache means the whole file is never loaded into RAM at once |
| 4. B+ tree index | Every table with an `id INT` column (or an explicit `PRIMARY KEY`) gets a B+ tree index: `O(log n)` insert/search/range-scan, with node splitting on overflow |
| 5. Delete & update | Deletes tombstone a row's slot; a later insert reuses that slot instead of growing the file forever |
| 6. SQL tokenizer + parser | Hand-written recursive-descent parser for `CREATE TABLE`, `INSERT INTO ... VALUES`, `SELECT ... FROM ... WHERE`, `UPDATE ... SET ... WHERE`, `DELETE FROM ... WHERE` |
| 7. Query executor | Chooses an index range-scan when the `WHERE` clause constrains the indexed column, otherwise falls back to a full linear scan |
| 8. Generalized schema | Any number of tables, each with its own arbitrary set of `INT`/`TEXT` columns — nothing is hardcoded to one table shape |
| 10. Benchmark + polish | `benchmark/benchmark.cpp` measures B+ tree vs. linear scan lookup time at 10K/100K/1M rows |

**Intentionally skipped:** stage 9 (write-ahead log). It's the one piece
labeled *stretch* in the original project plan, and it's the most complex to
get right (ordering guarantees, replay-on-crash-recovery). Instead, data is
flushed to disk at safe checkpoints (after every REPL statement, and on
clean shutdown) — durable in the common case, but a crash between flushes can
lose the most recent writes. That's the direct, honest cost of not having a
WAL, and it's called out explicitly rather than glossed over.

## Building and running

Requires a C++17 compiler (g++ or clang++) and `make`.

```bash
make            # builds build/minidb and build/benchmark
make test       # builds and runs the test suite
make run        # starts the interactive REPL
make bench      # runs the benchmark (10K / 100K / 1M rows)
```

### REPL example

```
$ ./build/minidb mydata.db
minidb> CREATE TABLE users (id INT PRIMARY KEY, name TEXT, age INT);
Table 'users' created.
minidb> INSERT INTO users (id, name, age) VALUES (1, 'Alice', 30);
1 row inserted.
minidb> SELECT * FROM users WHERE id = 1;
id              name            age
--------------- --------------- ---------------
1               Alice           30
1 row(s) returned [index scan].
minidb> SELECT * FROM users WHERE age = 30;
id              name            age
--------------- --------------- ---------------
1               Alice           30
1 row(s) returned [full scan].
```

Notice the `[index scan]` vs `[full scan]` tag — the executor reports which
path it took, so you can see the query planner's choice directly instead of
having to trust it blindly.

Closing and reopening `mydata.db` later picks up right where you left off —
schema, rows, and the B+ tree index are all restored from disk.

## Benchmarks

Run with `make bench`. These numbers are from an actual run on this machine —
not projected or estimated:

| Rows | Insert (ms) | B+ tree lookup (µs/op) | Linear scan (µs/op) | Speedup |
|---|---|---|---|---|
| 10,000 | 13.7 | 0.37 | 518.56 | ~1,400x |
| 100,000 | 70.2 | 0.50 | 5,244.92 | ~10,500x |
| 1,000,000 | 974.5 | 4.82 | 97,750.05 | ~20,270x |

The B+ tree's lookup cost grows logarithmically (0.37µs → 4.82µs, roughly
13x, for a 100x increase in rows); the linear scan's cost grows linearly
(518µs → 97,750µs, roughly 190x). That gap is the entire reason indexes
exist, and it's visible directly in the numbers rather than asserted.

## Project layout

```
minidb/
├── include/
│   ├── types.h          -- Value/Schema/ColumnType (the generalized schema)
│   ├── page.h            -- fixed 4KB page layout + header
│   ├── pager.h            -- disk I/O, LRU page cache, free-list
│   ├── row_serde.h         -- row <-> fixed-byte-layout (de)serialization
│   ├── table_storage.h      -- slotted page chain per table
│   ├── btree.h                -- B+ tree index (insert/search/range/delete/split)
│   ├── catalog.h                -- table registry, persisted schema metadata
│   ├── tokenizer.h                -- SQL text -> tokens
│   ├── ast.h                       -- parsed statement types
│   ├── parser.h                     -- tokens -> AST
│   └── executor.h                    -- AST -> storage/index operations
├── src/main.cpp          -- REPL entry point
├── benchmark/benchmark.cpp -- B+ tree vs. linear scan benchmark
├── tests/tests.cpp          -- test suite (323 checks across all stages)
└── Makefile
```

## Design notes / tradeoffs worth mentioning in an interview

- **Fixed-width rows.** Every row for a schema serializes to the same number
  of bytes (`TEXT` columns are fixed at 64 bytes, padded/truncated). This is
  what makes slot-based paging simple — no need to track variable-length
  offsets within a page — at the cost of wasting space on short strings and
  capping string length.
- **B+ tree node capacity.** Nodes reserve room for `ORDER + 1` entries, not
  `ORDER`, because a node briefly holds one entry over capacity in the
  instant before it gets split back down. Missing this is a one-byte-off
  bug that silently corrupts the first entry in a leaf — worth knowing since
  it's an easy trap to fall into implementing this from scratch.
- **No fsync-per-write.** Pages are written to the OS page cache immediately
  but only explicitly flushed at checkpoints, not after every single write.
  Flushing on every write is safe but turns bulk inserts into a slow,
  effectively-synchronous operation; this project favors realistic bulk
  insert performance and documents the durability tradeoff instead of paying
  for it silently.
- **Index delete has no rebalancing.** Removing a key from the B+ tree
  removes it from its leaf but doesn't borrow from or merge with sibling
  nodes when a node goes underfull. Underfull nodes are correct, just not
  space-optimal — an acceptable simplification given the delete-heavy
  rebalancing logic is one of the more mechanical, less illustrative parts
  of a B+ tree implementation.
