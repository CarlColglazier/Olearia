# Shared Makefile fragment for building standalone Olearia (.olr) applets.
#
# Expected variables from applet Makefile:
#   APPLET_NAME      := reverb
#   CPP_SOURCES      := main.cpp
#   ROOT_DIR         := ../..
#   USE_DAISYSP      := 1   (optional, MIT)
#   USE_DAISYSP_LGPL := 1   (optional, LGPL v2.1 - applies only to this .olr)

SDK_DIR          := $(ROOT_DIR)/sdk
DAISYSP_DIR      := $(ROOT_DIR)/lib/DaisySP
DAISYSP_LGPL_DIR := $(DAISYSP_DIR)/DaisySP-LGPL
BUILD_DIR        := $(ROOT_DIR)/build/applets/$(APPLET_NAME)
OUT_DIR          := $(ROOT_DIR)/build/applets

CC               := arm-none-eabi-gcc
CXX              := arm-none-eabi-g++
OBJCOPY          := arm-none-eabi-objcopy
PYTHON           ?= python3

MCU              := -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard

INCLUDES         := -I$(SDK_DIR) -I$(ROOT_DIR)/src $(EXTRA_INCLUDES)
ifeq ($(USE_DAISYSP),1)
INCLUDES         += -isystem $(DAISYSP_DIR)/Source
endif
ifeq ($(USE_DAISYSP_LGPL),1)
INCLUDES         += -isystem $(DAISYSP_LGPL_DIR)/Source
endif

CFLAGS           := $(MCU) $(INCLUDES) -O2 -Wall -Wextra \
                    -fdata-sections -ffunction-sections -fstack-usage -std=gnu11

CXXFLAGS         := $(MCU) $(INCLUDES) -O2 -Wall -Wextra -Wno-unused-parameter \
                    -fdata-sections -ffunction-sections -fstack-usage \
                    -fno-exceptions -fno-rtti -fno-unwind-tables \
                    -fno-threadsafe-statics -fno-use-cxa-atexit -std=gnu++14

# Trap accidental heap allocations at link time (no __wrap_* provided => link error)
HEAP_GUARD_FLAGS := -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc \
                    -Wl,--wrap=free -Wl,--wrap=_sbrk

LDFLAGS          := $(MCU) -T$(SDK_DIR)/olearia_applet.lds \
                    -nostartfiles --specs=nano.specs --specs=nosys.specs \
                    -Wl,--gc-sections -Wl,-u,g_olearia_header \
                    $(HEAP_GUARD_FLAGS) \
                    -Wl,-Map=$(BUILD_DIR)/$(APPLET_NAME).map

LIBS             :=
ifeq ($(USE_DAISYSP_LGPL),1)
LDFLAGS          += -L$(DAISYSP_LGPL_DIR)/build
LIBS             += -ldaisysp-lgpl
endif
ifeq ($(USE_DAISYSP),1)
LDFLAGS          += -L$(DAISYSP_DIR)/build
LIBS             += -ldaisysp
endif
LIBS             += -lm -lc -lgcc

OBJECTS          := $(addprefix $(BUILD_DIR)/,$(notdir $(CPP_SOURCES:.cpp=.o))) \
                    $(BUILD_DIR)/olearia_applet_rt.o
vpath %.cpp $(sort $(dir $(CPP_SOURCES)))

.PHONY: all clean

all: $(OUT_DIR)/$(APPLET_NAME).olr

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/olearia_applet_rt.o: $(SDK_DIR)/olearia_applet_rt.c | $(BUILD_DIR)
	$(CC) -c $(CFLAGS) $< -o $@

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) -c $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/$(APPLET_NAME).elf: $(OBJECTS) $(SDK_DIR)/olearia_applet.lds
	$(CXX) $(OBJECTS) $(LDFLAGS) $(LIBS) -o $@

$(BUILD_DIR)/$(APPLET_NAME).bin: $(BUILD_DIR)/$(APPLET_NAME).elf
	$(OBJCOPY) -O binary -S $< $@

$(OUT_DIR)/$(APPLET_NAME).olr: $(BUILD_DIR)/$(APPLET_NAME).bin $(BUILD_DIR)/$(APPLET_NAME).elf $(SDK_DIR)/olearia_pack.py
	$(PYTHON) $(SDK_DIR)/olearia_pack.py $< $@ --elf $(BUILD_DIR)/$(APPLET_NAME).elf --su-dir $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR) $(OUT_DIR)/$(APPLET_NAME).olr
