# Makefile for the "Claude" NumWorks N0120 external app.
# Structure mirrors numworks/epsilon-sample-app-c (BSD-3-Clause).
#
#   make build   -> output/app.nwa   (install via my.numworks.com or `make run`)
#                  Includes the "Take photo" (vision) screen by default, for
#                  the Stamp-S3Bat + Cam3660 bridge.
#   make CAMERA=0 build -> without the camera screen (e.g. a Pico without
#                  the ArduCAM option; see docs/camera.md)
#   make run     -> build + install over USB with nwlink
#   make clean
#
# Requires: arm-none-eabi-gcc and Node.js (nwlink is fetched by npx).

Q ?= @
CC = arm-none-eabi-gcc
BUILD_DIR = output

# nwlink@0.0.16 crashes on Node >= 21 (it assigns the now read-only global
# `navigator`). tools/nwlink-shim.js redefines that global, then runs nwlink's
# CLI. `make NWLINK='npx --yes -- nwlink@0.0.16'` restores the stock invocation
# on an older Node. The shim first ensures the package is cached via npx.
NWLINK ?= npx --yes -- nwlink@1.0.0
LINK_GC = 1
LTO = 1

define object_for
$(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(basename $(1))))
endef

src = $(addprefix src/,\
  main.c \
  ui.c \
  uart.c \
  link.c \
)

# Shared protocol/target headers live one level up.
SHARED = ../shared

CFLAGS = -std=c11
CFLAGS += $(shell $(NWLINK) eadk-cflags-device)
CFLAGS += -I$(SHARED)
CFLAGS += -Os -Wall -Wextra
CFLAGS += -ggdb
CAMERA ?= 1
ifeq ($(CAMERA),1)
CFLAGS += -DCAMERA=1
endif
LDFLAGS = -Wl,--relocatable
LDFLAGS += -nostartfiles
LDFLAGS += --specs=nano.specs

ifeq ($(LINK_GC),1)
CFLAGS += -fdata-sections -ffunction-sections
LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level
LDFLAGS += -Wl,--gc-sections
endif

ifeq ($(LTO),1)
CFLAGS += -flto -fno-fat-lto-objects
CFLAGS += -fwhole-program
CFLAGS += -fvisibility=internal
LDFLAGS += -flinker-output=nolto-rel
endif

.PHONY: build
build: $(BUILD_DIR)/app.nwa

.PHONY: run
run: $(BUILD_DIR)/app.nwa
	@echo "INSTALL $<"
	$(Q) $(NWLINK) install-nwa $<

$(BUILD_DIR)/app.nwa: $(call object_for,$(src)) $(BUILD_DIR)/icon.o
	@echo "LD      $@"
	$(Q) $(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@

$(addprefix $(BUILD_DIR)/,%.o): %.c | $(BUILD_DIR)
	@echo "CC      $<"
	$(Q) $(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/icon.o: src/icon.png
	@echo "ICON    $<"
	$(Q) $(NWLINK) png-icon-o $< $@

.PRECIOUS: $(BUILD_DIR)
$(BUILD_DIR):
	$(Q) mkdir -p $@/src

.PHONY: clean
clean:
	@echo "CLEAN"
	$(Q) rm -rf $(BUILD_DIR)
