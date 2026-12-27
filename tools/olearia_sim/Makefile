ROOT_DIR    := ../..
BUILD_DIR   := $(ROOT_DIR)/build/sim
CXX         := c++
CXXFLAGS    := -O2 -std=c++14 -Wall -Wextra -Wno-unused-parameter -DOLEARIA_SIM_HOST -DTEST \
               -I$(ROOT_DIR)/sdk -I$(ROOT_DIR)/src \
               -isystem $(ROOT_DIR)/lib/DaisySP/Source \
               -isystem $(ROOT_DIR)/lib/DaisySP/Source/Utility

DAISYSP_SRCS     := $(wildcard $(ROOT_DIR)/lib/DaisySP/Source/*/*.cpp)
DAISYSP_OBJ_DIR  := $(BUILD_DIR)/daisysp_obj
DAISYSP_OBJS     := $(patsubst $(ROOT_DIR)/lib/DaisySP/Source/%.cpp,$(DAISYSP_OBJ_DIR)/%.o,$(DAISYSP_SRCS))
DAISYSP_LIB      := $(BUILD_DIR)/libdaisysp_sim.a
DAISYSP_CXXFLAGS := -O2 -std=c++14 -DTEST -Wno-unknown-attributes \
                    -isystem $(ROOT_DIR)/lib/DaisySP/Source \
                    -isystem $(ROOT_DIR)/lib/DaisySP/Source/Utility

APPLET_DIRS  := $(wildcard $(ROOT_DIR)/applets/*)
APPLET_MAINS := $(wildcard $(addsuffix /main.cpp,$(APPLET_DIRS)))
APPLET_NAMES := $(notdir $(patsubst %/main.cpp,%,$(APPLET_MAINS)))
SIM_BINS     := $(addprefix $(BUILD_DIR)/sim_,$(APPLET_NAMES))

OLR_FILES    := $(wildcard $(ROOT_DIR)/build/applets/*.olr)

.PHONY: all test clean

all: $(DAISYSP_LIB) $(SIM_BINS) $(BUILD_DIR)/verify_olr

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(DAISYSP_OBJ_DIR)/%.o: $(ROOT_DIR)/lib/DaisySP/Source/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(DAISYSP_CXXFLAGS) -c $< -o $@

$(DAISYSP_LIB): $(DAISYSP_OBJS) | $(BUILD_DIR)
	ar rcs $@ $^

$(BUILD_DIR)/sim_host.o: sim_host.cpp $(ROOT_DIR)/sdk/olearia_sdk.h $(ROOT_DIR)/sdk/olearia_applet.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/sim_%: $(ROOT_DIR)/applets/%/main.cpp $(BUILD_DIR)/sim_host.o $(DAISYSP_LIB) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -I$(ROOT_DIR)/applets/$* $< $(BUILD_DIR)/sim_host.o -L$(BUILD_DIR) -ldaisysp_sim -o $@

$(BUILD_DIR)/verify_olr: verify_olr.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

test: all
	@for name in $(APPLET_NAMES) ""; do \
		[ -z "$$name" ] && continue; \
		$(BUILD_DIR)/sim_$$name --oled --pgm $(BUILD_DIR)/$$name.pgm || exit 1; \
	done
ifneq ($(OLR_FILES),)
	$(BUILD_DIR)/verify_olr $(OLR_FILES)
else
	@echo "NOTE: no .olr files in $(ROOT_DIR)/build/applets/ (skipping verify_olr)"
endif

clean:
	rm -rf $(BUILD_DIR)
