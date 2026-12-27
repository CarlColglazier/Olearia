ROOT_DIR  := ../..
BUILD_DIR := $(ROOT_DIR)/build/host_tests
CXX       := c++
CXXFLAGS  := -O2 -std=c++14 -Wall -Wextra -Werror -DOLEARIA_HOST_TEST \
             -I$(ROOT_DIR)/sdk -I$(ROOT_DIR)/src

.PHONY: all test clean

all: $(BUILD_DIR)/test_host

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/test_host: test_host.cpp \
                        $(ROOT_DIR)/src/host/SdramArena.hpp \
                        $(ROOT_DIR)/src/host/LivingTape.hpp \
                        $(ROOT_DIR)/src/host/Crc32.hpp \
                        $(ROOT_DIR)/src/host/SceneDeck.hpp \
                        $(ROOT_DIR)/src/host/HostSidecars.hpp \
                        $(ROOT_DIR)/sdk/olearia_sdk.h \
                        $(ROOT_DIR)/sdk/olearia_applet.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) test_host.cpp -o $@

test: all
	$(BUILD_DIR)/test_host

clean:
	rm -rf $(BUILD_DIR)
