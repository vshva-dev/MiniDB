#include "pager.h"
#include "catalog.h"
#include "tokenizer.h"
#include "parser.h"
#include "executor.h"
#include <iostream>
#include <string>

using namespace minidb;

static void printBanner() {
    std::cout <<
        "minidb -- a tiny SQL database engine in C++\n"
        "Type SQL statements ending in ';' (or press Enter for single-line statements).\n"
        "Supported: CREATE TABLE, INSERT INTO, SELECT, UPDATE, DELETE FROM\n"
        "Type 'exit' or 'quit' to leave, '.tables' to list tables.\n\n";
}

int main(int argc, char** argv) {
    std::string dbFile = argc > 1 ? argv[1] : "minidb_data.db";
    std::string catalogFile = dbFile + ".catalog";

    printBanner();
    std::cout << "Using database file: " << dbFile << "\n\n";

    Pager pager(dbFile);
    Catalog catalog(pager, catalogFile);
    Executor executor(catalog);

    std::string line;
    std::string buffer;

    while (true) {
        std::cout << (buffer.empty() ? "minidb> " : "     -> ");
        if (!std::getline(std::cin, line)) break;

        std::string trimmed = line;
        // trim leading/trailing whitespace for command checks
        size_t start = trimmed.find_first_not_of(" \t\r\n");
        size_t end = trimmed.find_last_not_of(" \t\r\n");
        trimmed = (start == std::string::npos) ? "" : trimmed.substr(start, end - start + 1);

        if (buffer.empty() && (trimmed == "exit" || trimmed == "quit")) break;
        if (buffer.empty() && trimmed == ".tables") {
            for (auto& name : catalog.tableNames()) std::cout << "  " << name << "\n";
            continue;
        }
        if (trimmed.empty()) continue;

        buffer += line + " ";
        if (trimmed.back() != ';') continue; // keep accumulating until we see a semicolon

        try {
            Tokenizer tok(buffer);
            Parser parser(tok.tokenize());
            Statement stmt = parser.parseStatement();
            QueryResult result = executor.execute(stmt);
            printResult(result);
            catalog.saveNow(); // keep catalog metadata (e.g. B+ tree root) in sync after every statement
            pager.flushAll();  // flush data pages so state is durable without a WAL
        } catch (const std::exception& e) {
            std::cout << "Error: " << e.what() << "\n";
        }
        buffer.clear();
    }

    std::cout << "\nGoodbye.\n";
    return 0;
}
