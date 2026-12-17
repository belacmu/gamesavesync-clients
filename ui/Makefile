# The shared interface layer. Plain make.
CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Iinclude -I../core/include
UISRC    := $(wildcard src/*.cpp)
CORESRC  := $(wildcard ../core/src/*.cpp)
BUILD    := build

# Every source file is compiled once per flavour (and in parallel: -j), then the test programs only link. Before this, each test program compiled all
# of the interface and core sources again, one after the other.
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
HDRS     := $(wildcard include/gssui/*.hpp) $(wildcard src/*.hpp) $(wildcard ../core/include/gss/*.hpp) $(wildcard ../core/testsupport/*.hpp) $(wildcard ../core/wire/*.hpp) $(wildcard tests/*.hpp) $(wildcard third_party/*.h)
SANITIZE := -fsanitize=address,undefined
HEADSRC  := src/app.cpp src/model.cpp src/services.cpp src/autosync.cpp src/updater.cpp src/carryover_ui.cpp src/play.cpp

# name of a source file under a flavour's folder: "../core/src/x.cpp" -> build/<flavour>/core/src/x.o
obj = $(patsubst %.cpp,$(BUILD)/$(1)/%.o,$(subst ../,up/,$(2)))
SHARED_SRC := $(UISRC) $(CORESRC) ../core/testsupport/memory.cpp
ASAN_OBJS  := $(call obj,asan,$(SHARED_SRC))
PLAIN_OBJS := $(call obj,plain,$(SHARED_SRC))
HEAD_OBJS  := $(call obj,head,$(HEADSRC) $(CORESRC) ../core/testsupport/memory.cpp tests/headless_main.cpp)

$(BUILD)/asan/%.o: %.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SANITIZE) -pthread -c $< -o $@
$(BUILD)/plain/%.o: %.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -pthread -c $< -o $@
$(BUILD)/head/%.o: %.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DGSS_HEADLESS -pthread -c $< -o $@
# "../" in a source path becomes "up/" under build/<flavour>/, so the objects stay inside build/.
$(BUILD)/asan/up/%.o: ../%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SANITIZE) -pthread -c $< -o $@
$(BUILD)/plain/up/%.o: ../%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -pthread -c $< -o $@
$(BUILD)/head/up/%.o: ../%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DGSS_HEADLESS -pthread -c $< -o $@

.PHONY: smoke clean
smoke: $(BUILD)/smoke
	./$(BUILD)/smoke $(BUILD)/smoke.bmp && sips -s format png $(BUILD)/smoke.bmp --out $(BUILD)/smoke.png >/dev/null

$(BUILD)/smoke: $(call obj,plain,$(UISRC)) $(BUILD)/plain/tests/smoke.o
	$(CXX) $(CXXFLAGS) $^ -o $@

clean:
	rm -rf $(BUILD)

# Headless screenshots of every screen, at the Switch/Mac size and the handheld size.
.PHONY: shots
shots: $(BUILD)/screens
	@mkdir -p $(BUILD)/shots
	./$(BUILD)/screens $(BUILD)/shots
	@for f in $(BUILD)/shots/*.bmp; do sips -s format png $$f --out $${f%.bmp}.png >/dev/null; done
	@ls $(BUILD)/shots/*.png | wc -l

$(BUILD)/screens: $(PLAIN_OBJS) $(BUILD)/plain/tests/screens.o
	$(CXX) $(CXXFLAGS) -pthread $^ -o $@ -lz

# Behaviour tests for automatic sync (simulated time).
.PHONY: test
test: $(BUILD)/autosync
	./$(BUILD)/autosync

$(BUILD)/autosync: $(ASAN_OBJS) $(BUILD)/asan/tests/autosync.o
	$(CXX) $(CXXFLAGS) $(SANITIZE) -pthread $^ -o $@ -lz

# Playing a game from the app: the session (sync before, lock, start, wait, upload, release), unattended sessions, a game that cannot start.
.PHONY: playtest
playtest: $(BUILD)/playtests
	./$(BUILD)/playtests

$(BUILD)/playtests: $(ASAN_OBJS) $(BUILD)/asan/tests/playtests.o
	$(CXX) $(CXXFLAGS) $(SANITIZE) -pthread $^ -o $@ -lz

# Screenshots of the "add a Switch game" flow, for looking at (build/flow/<variant>/*.bmp).
.PHONY: flowshots
flowshots: $(BUILD)/flowshots
	mkdir -p $(BUILD)/flow/lib $(BUILD)/flow/nolib $(BUILD)/flow/small $(BUILD)/flow/homebrew
	./$(BUILD)/flowshots $(BUILD)/flow

$(BUILD)/flowshots: $(PLAIN_OBJS) $(BUILD)/plain/tests/flowshots.o
	$(CXX) $(CXXFLAGS) -pthread $^ -o $@ -lz

# The headless build (no screens, no fonts, no drawing): what the Switch background job links. Checks that it links without the UI files.
.PHONY: headless
headless: $(HEAD_OBJS)
	$(CXX) $(CXXFLAGS) -DGSS_HEADLESS -pthread $^ -o $(BUILD)/headless -lz
	@ls -la $(BUILD)/headless | awk '{print "headless binary:", $$5, "bytes"}'
	./$(BUILD)/headless

# Golden screens at every shipped screen size, text-fit check, and controller-only random walks.
.PHONY: uitest
uitest: $(BUILD)/uitests
	./$(BUILD)/uitests tests/golden.txt $(BUILD)/ui-shots

$(BUILD)/uitests: $(ASAN_OBJS) $(BUILD)/asan/up/core/testsupport/fakedrive.o $(BUILD)/asan/tests/uitests.o
	$(CXX) $(CXXFLAGS) $(SANITIZE) -pthread $^ -o $@ -lz

# The picture code (decoding, shrinking, drawing, stand-in posters).
.PHONY: arttest
arttest: $(BUILD)/arttests
	./$(BUILD)/arttests

$(BUILD)/arttests: src/art.cpp src/canvas.cpp src/fontdata.cpp tests/arttests.cpp tests/testimages.hpp src/art.hpp $(wildcard include/gssui/*.hpp) third_party/stb_image.h
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -fsanitize=address,undefined -Isrc src/art.cpp src/canvas.cpp src/fontdata.cpp tests/arttests.cpp -o $@
