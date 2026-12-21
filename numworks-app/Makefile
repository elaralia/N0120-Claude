# Makefile for the "Claude" NumWorks N0120 external app.
# Structure mirrors numworks/epsilon-sample-app-c (BSD-3-Clause).
#
#   make build   -> output/app.nwa   (install via my.numworks.com or `make run`)
#                  Includes the "Take photo" (vision) screen by default, for
#                  the Stamp-S3Bat + Cam3660 bridge.
#   make CAMERA=0 build -> without the camera screen (e.g. a Pico without
#                  the ArduCAM option; see docs/camera.md)
#   make run     -> build + install over USB with nwlink, with the Reboot,
#                  Photos and xkcd apps from ../reboot-app, ../photos-app and
#                  ../xkcd-app if built
#                  (nwlink replaces every installed app)
#   make BIG_TEXT=0 build -> start with normal-size text (the menu's "Text
#                  size" item switches at run time; default is 2x)
#   make SINGLE_WIRE=1 build -> for a single-wire bootloader (docs/single-wire.md)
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
  net.c \
  claude_msg.c \
  setup.c \
)

# Shared protocol/target headers live one level up.
SHARED = ../shared

CFLAGS = -std=c11
CFLAGS += $(shell $(NWLINK) eadk-cflags-device)
CFLAGS += -I$(SHARED)
CFLAGS += -Os -Wall -Wextra
CFLAGS += -ggdb
# SINGLE_WIRE=1: wiring to assume if the USART must be rebuilt from scratch
# after sleep and nothing else says which (see src/uart.c).
SINGLE_WIRE ?= 0
# BIG_TEXT=1 (default): text at twice the size (22x8 characters); the menu's
# "Text size" item switches it at run time. BIG_TEXT=0 starts at normal size.
BIG_TEXT ?= 1
CFLAGS += -DUI_DEFAULT_SCALE=$(if $(filter 1,$(BIG_TEXT)),2,1)
CFLAGS += -DUART_SINGLE_WIRE_DEFAULT=$(SINGLE_WIRE)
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

# stamp-setup.txt (Wi-Fi networks, certificates) goes into the app; the script
# touches the header only when it changes.
ifeq ($(filter clean,$(MAKECMDGOALS)),)
SETUP_MADE := $(shell python3 tools/stamp_setup.py stamp-setup.txt src/stamp_setup.h 1>&2 || echo failed)
ifneq ($(SETUP_MADE),)
$(error fix stamp-setup.txt first)
endif
endif
# setup.o is small: always rebuilt, as the header may have gone.
.PHONY: FORCE
FORCE:
$(BUILD_DIR)/src/setup.o: FORCE
$(call object_for,$(src)): $(wildcard src/*.h ../shared/*.h)

.PHONY: build
build: $(BUILD_DIR)/app.nwa

# nwlink replaces every installed app, so the Reboot (../reboot-app), Photos
# (../photos-app) and xkcd (../xkcd-app) apps are installed alongside when they
# have been built.
OTHER_NWA = $(wildcard ../reboot-app/output/app.nwa ../photos-app/output/app.nwa ../xkcd-app/output/app.nwa)

# Link the app as the installer does, which finds C library calls that the
# calculator lacks.
.PHONY: check
check: $(BUILD_DIR)/app.nwa
	$(Q) $(NWLINK) nwa-bin $< $(BUILD_DIR)/app.bin && echo "OK      $<"

.PHONY: run
run: $(BUILD_DIR)/app.nwa
	@echo "INSTALL $< $(OTHER_NWA)"
	$(Q) $(NWLINK) install-nwa $< $(OTHER_NWA)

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
