# The virtual Switch: the real background job, adapters and shared app, running on the Mac against a strict libnx stand-in
# and the fake Google server. `make sim` runs every scenario (each in its own process).
CXX      ?= clang++
ROOT     := ../..
CXXFLAGS := -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -pthread -DGSS_SIM -DGSS_HEADLESS -DGSS_NO_CURL \
            -Iinclude -I$(ROOT)/core/include -I$(ROOT)/ui/include -I../switch-common -I../common -I$(ROOT)/core/wire -I. -DSIM_RECIPES=\"$(abspath $(ROOT))/recipes/draft\"
BUILD    := build
CORESRC  := $(wildcard $(ROOT)/core/src/*.cpp)
UISRC    := $(addprefix $(ROOT)/ui/src/,app.cpp model.cpp services.cpp autosync.cpp updater.cpp carryover_ui.cpp play.cpp)
OBJS     := $(patsubst $(ROOT)/%.cpp,$(BUILD)/%.o,$(CORESRC) $(UISRC)) \
            $(BUILD)/adapters.o $(BUILD)/log.o $(BUILD)/sslhttp.o $(BUILD)/job.o $(BUILD)/vs_world.o \
            $(BUILD)/httpserver.o $(BUILD)/fakedrive.o $(BUILD)/memory.o $(BUILD)/sim_test.o

.PHONY: sim clean
sim: $(BUILD)/sim
	./$(BUILD)/sim

$(BUILD)/sim: $(OBJS)
	$(CXX) $(CXXFLAGS) $^ -o $@ -lz

HDRS := $(wildcard include/*.h) $(wildcard *.hpp) $(wildcard *.h) $(wildcard ../switch-common/*.hpp) $(wildcard ../common/*.hpp) $(wildcard $(ROOT)/core/include/gss/*.hpp) $(wildcard $(ROOT)/ui/include/gssui/*.hpp) $(wildcard $(ROOT)/ui/src/*.hpp)

$(BUILD)/%.o: $(ROOT)/%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/adapters.o: ../switch-common/adapters.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/log.o: ../switch-common/log.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/sslhttp.o: ../switch-common/sslhttp.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -include vs_net.h -c $< -o $@
$(BUILD)/job.o: ../switch-sysmodule/source/main.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -Dmain=job_main -c $< -o $@
$(BUILD)/vs_world.o: vs_world.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/httpserver.o: $(ROOT)/core/wire/httpserver.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/fakedrive.o: $(ROOT)/core/testsupport/fakedrive.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/memory.o: $(ROOT)/core/testsupport/memory.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/sim_test.o: sim_test.cpp $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)
