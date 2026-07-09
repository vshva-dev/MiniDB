CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Iinclude
BUILD_DIR := build

.PHONY: all clean test bench run

all: $(BUILD_DIR)/minidb $(BUILD_DIR)/benchmark

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/minidb: src/main.cpp include/*.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) src/main.cpp -o $(BUILD_DIR)/minidb

$(BUILD_DIR)/benchmark: benchmark/benchmark.cpp include/*.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) benchmark/benchmark.cpp -o $(BUILD_DIR)/benchmark

$(BUILD_DIR)/tests: tests/tests.cpp include/*.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/tests.cpp -o $(BUILD_DIR)/tests

test: $(BUILD_DIR)/tests
	./$(BUILD_DIR)/tests

bench: $(BUILD_DIR)/benchmark
	./$(BUILD_DIR)/benchmark

run: $(BUILD_DIR)/minidb
	./$(BUILD_DIR)/minidb

clean:
	rm -rf $(BUILD_DIR) *.db *.db.catalog
