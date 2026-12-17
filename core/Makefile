# Core library and tests. Plain make, no other tools needed.
CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Wpedantic -Iinclude
SRC      := $(wildcard src/*.cpp)
TESTSRC  := $(wildcard tests/*.cpp) $(wildcard testsupport/*.cpp)
BUILD    := build

.PHONY: test clean
test: $(BUILD)/tests
	./$(BUILD)/tests

$(BUILD)/tests: $(SRC) $(TESTSRC) $(wildcard include/gss/*.hpp) $(wildcard tests/*.hpp) $(wildcard testsupport/*.hpp)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -fsanitize=address,undefined $(SRC) $(TESTSRC) -o $@ -lz

clean:
	rm -rf $(BUILD)

# Memory use of the core for real saves (macOS only: uses malloc_size).
.PHONY: membudget
membudget:
	@mkdir -p $(BUILD)
	rm -rf /tmp/gss-membudget
	$(CXX) $(CXXFLAGS) $(SRC) testsupport/*.cpp ../shells/desktop/platform.cpp tools/membudget.cpp -o $(BUILD)/membudget -lz -lcurl
	./$(BUILD)/membudget

# Memory of the Carryover adapter on a Switch-format device with a real-size farm (macOS only).
.PHONY: membudget-carryover
membudget-carryover:
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(SRC) testsupport/*.cpp ../shells/desktop/platform.cpp tools/carryover_membudget.cpp -o $(BUILD)/carryover_membudget -lz -lcurl
	./$(BUILD)/carryover_membudget

# The real Drive client and real curl over real sockets, against a local fake Google (wire/).
# The zstd decoder against the real library (needs Homebrew's zstd; the targets themselves do not).
.PHONY: zstddiff
zstddiff:
	@mkdir -p $(BUILD)
	$(CXX) -std=c++17 -O1 -g -Wall -Wextra -Iinclude -I$$(brew --prefix zstd)/include -fsanitize=address,undefined src/zstd.cpp tools/zstd_diff.cpp -L$$(brew --prefix zstd)/lib -lzstd -o $(BUILD)/zstddiff
	./$(BUILD)/zstddiff $(ZSTD_FILES)

.PHONY: wire
wire:
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(SRC) testsupport/fakedrive.cpp testsupport/memory.cpp wire/httpserver.cpp wire/wire_test.cpp ../shells/desktop/platform.cpp -o $(BUILD)/wire -lz -lcurl -lpthread
	./$(BUILD)/wire
