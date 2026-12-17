# Desktop shell (Mac, Linux, Knulli). Plain make.
CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -g -Wall -Wextra -I../../core/include
CORE     := $(wildcard ../../core/src/*.cpp)
LIBS     ?= -lcurl -lz
BUILD    := build

$(BUILD)/gss: main.cpp platform.cpp platform.hpp ../common/zlibcodec.hpp $(CORE) $(wildcard ../../core/include/gss/*.hpp)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) main.cpp platform.cpp $(CORE) -o $@ $(LIBS)

.PHONY: clean
clean:
	rm -rf $(BUILD)
