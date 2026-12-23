TARGET = olearia
SRC_DIR = src

# Uncomment if you use LGPL-licensed DaisySP modules (e.g. ReverbSc)
# USE_DAISYSP_LGPL = 1

CPP_SOURCES = $(wildcard $(SRC_DIR)/*.cpp $(SRC_DIR)/*/*.cpp)
C_INCLUDES += -I$(SRC_DIR)

LIBDAISY_DIR = ./lib/libDaisy
DAISYSP_DIR = ./lib/DaisySP
DAISYSP_LGPL_DIR = $(DAISYSP_DIR)/DaisySP-LGPL
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

.PHONY: libs clean-libs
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
