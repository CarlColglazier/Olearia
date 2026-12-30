TARGET = olearia
SRC_DIR = src

# Host OS runs from AXI SRAM (0x24000000, 256 KB) via Daisy Bootloader,
# leaving 0x24040000 (224 KB) and RAM_D2 0x30008000 (256 KB) for SD-loaded .olr applets.
APP_TYPE = BOOT_SRAM
LDSCRIPT = ./host/STM32H750IB_olearia_host.lds
USE_FATFS = 1

# Uncomment if you use LGPL-licensed DaisySP modules
# USE_DAISYSP_LGPL = 1

CPP_SOURCES = $(wildcard $(SRC_DIR)/*.cpp $(SRC_DIR)/*/*.cpp)
C_INCLUDES += -I$(SRC_DIR) -Isdk
LDFLAGS += -Wl,--wrap=HardFault_Handler

LIBDAISY_DIR = ./lib/libDaisy
DAISYSP_DIR = ./lib/DaisySP
DAISYSP_LGPL_DIR = $(DAISYSP_DIR)/DaisySP-LGPL
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

APPLET_DIRS = $(wildcard applets/*)

.PHONY: libs clean-libs applets clean-applets sim sim-wav test-host run-usb sync-sd hil-test clean-all

libs:
	$(MAKE) -j -C $(LIBDAISY_DIR)
	$(MAKE) -j -C $(DAISYSP_DIR) build/libdaisysp.a CPP_STD="-std=gnu++14 -Wno-error=unused-but-set-variable"
ifeq ($(USE_DAISYSP_LGPL),1)
	$(MAKE) -j -C $(DAISYSP_LGPL_DIR) CPP_STD="-std=gnu++14 -Wno-error=unused-but-set-variable"
endif

clean-libs:
	$(MAKE) -C $(LIBDAISY_DIR) clean
	$(MAKE) -C $(DAISYSP_DIR) clean
ifeq ($(USE_DAISYSP_LGPL),1)
	$(MAKE) -C $(DAISYSP_LGPL_DIR) clean
endif

applets:
	@for dir in $(APPLET_DIRS); do \
		if [ -f "$$dir/Makefile" ]; then \
			$(MAKE) -C "$$dir" || exit 1; \
		fi; \
	done

clean-applets:
	@for dir in $(APPLET_DIRS); do \
		if [ -f "$$dir/Makefile" ]; then \
			$(MAKE) -C "$$dir" clean; \
		fi; \
	done

sim:
	$(MAKE) -C tools/olearia_sim test

sim-wav:
	python3 tools/sim_wav_audit.py

test-host:
	$(MAKE) -C tools/host_tests test

APPLET ?= chaos
USB_PORT ?= auto
run-usb:
	$(MAKE) -C applets/$(APPLET)
	uv run --offline --with pyserial python3 tools/olearia_usb.py --port $(USB_PORT) --upload build/applets/$(APPLET).olr

sync-sd: applets
	uv run --offline --with pyserial python3 tools/olearia_usb.py --port $(USB_PORT) --sync-sd build/applets

hil-test:
	uv run --offline --with pyserial python3 tools/olearia_usb.py --port $(USB_PORT) --hil-test

clean-all: clean clean-applets
	$(MAKE) -C tools/olearia_sim clean
	$(MAKE) -C tools/host_tests clean
