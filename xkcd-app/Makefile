# Makefile for the "xkcd" NumWorks N0120 external app: read xkcd comics
# through the Claude bridge (Stamp-S3Bat). Same structure as ../photos-app,
# whose JPEG decoder it shares, and ../numworks-app, whose link, UART and UI
# code it shares.
#
#   make build   -> output/app.nwa
#   make run     -> install it with the Claude, Photos and Reboot apps (build
#                  those first; nwlink replaces every installed app)
#   make SINGLE_WIRE=1 build -> for a single-wire bootloader
#   make clean
#
# Install it with the other apps: `make run` in ../numworks-app installs
# Claude, Photos, xkcd and Reboot together (nwlink replaces every installed app).
#
# Requires: arm-none-eabi-gcc and Node.js (nwlink is fetched by npx).

Q ?= @
CC = arm-none-eabi-gcc
BUILD_DIR = output
NWLINK ?= npx --yes -- nwlink@1.0.0
APP = ../numworks-app/src
TJPGD = ../photos-app/src/tjpgd

define object_for
$(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(basename $(subst ../,,$(1)))))
endef

src = src/main.c $(TJPGD)/tjpgd.c $(APP)/ui.c $(APP)/uart.c $(APP)/link.c

CFLAGS = -std=c11
CFLAGS += $(shell $(NWLINK) eadk-cflags-device)
CFLAGS += -I../shared -I$(APP) -I$(TJPGD)
CFLAGS += -Os -Wall -Wextra
CFLAGS += -ggdb
SINGLE_WIRE ?= 0
CFLAGS += -DUI_DEFAULT_SCALE=2
CFLAGS += -DUART_SINGLE_WIRE_DEFAULT=$(SINGLE_WIRE)
CFLAGS += -fdata-sections -ffunction-sections
CFLAGS += -flto -fno-fat-lto-objects -fwhole-program -fvisibility=internal

LDFLAGS = -Wl,--relocatable -nostartfiles --specs=nano.specs
LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level
LDFLAGS += -Wl,--gc-sections
LDFLAGS += -flinker-output=nolto-rel

.PHONY: build
build: $(BUILD_DIR)/app.nwa

OTHER_NWA = $(wildcard ../numworks-app/output/app.nwa ../photos-app/output/app.nwa ../reboot-app/output/app.nwa)

.PHONY: run
run: $(BUILD_DIR)/app.nwa
	@echo "INSTALL $(OTHER_NWA) $<"
	$(Q) $(NWLINK) install-nwa $(OTHER_NWA) $<

$(BUILD_DIR)/app.nwa: $(call object_for,$(src)) $(BUILD_DIR)/icon.o
	@echo "LD      $@"
	$(Q) $(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(@D)
	@echo "CC      $<"
	$(Q) $(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/numworks-app/src/%.o: $(APP)/%.c
	@mkdir -p $(@D)
	@echo "CC      $<"
	$(Q) $(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/photos-app/src/tjpgd/%.o: $(TJPGD)/%.c
	@mkdir -p $(@D)
	@echo "CC      $<"
	$(Q) $(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/icon.o: src/icon.png
	@mkdir -p $(@D)
	@echo "ICON    $<"
	$(Q) $(NWLINK) png-icon-o $< $@

.PHONY: clean
clean:
	@echo "CLEAN"
	$(Q) rm -rf $(BUILD_DIR)
