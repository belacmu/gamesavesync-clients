# Linux handheld shell on SDL2. Also builds on a Mac for testing (`make`, then `GSS_WINDOWED=1 build/gss-handheld`).
CXX      ?= c++
CORE     := $(wildcard ../../core/src/*.cpp)
UISRC    := $(wildcard ../../ui/src/*.cpp)
FLAGS    := -std=c++17 -O2 -Wall -Wextra -I../../ui/include -I../../core/include -I../../ui/src $(shell sdl2-config --cflags)
BUILD    := build

$(BUILD)/gss-handheld: main.cpp ../desktop/platform.cpp $(UISRC) $(CORE) $(wildcard ../../ui/include/gssui/*.hpp)
	@mkdir -p $(BUILD)
	$(CXX) $(FLAGS) main.cpp ../desktop/platform.cpp $(UISRC) $(CORE) -o $@ $(shell sdl2-config --libs) -lcurl -lz -pthread

# the folder-listing check (a broken link must still list); needs only the desktop platform and the core
$(BUILD)/children_test: tests/children_test.cpp ../desktop/platform.cpp $(CORE)
	@mkdir -p $(BUILD)
	$(CXX) -std=c++17 -O1 -I../desktop -I../../core/include tests/children_test.cpp ../desktop/platform.cpp $(CORE) -o $@ -lcurl -lz -pthread

.PHONY: clean
clean:
	rm -rf $(BUILD)
