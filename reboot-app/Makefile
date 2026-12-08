# Makefile for "Reboot", an EADK app that crashes on purpose (src/main.c).
#
#   make build   -> output/app.nwa
#   make run     -> install it next to the Claude app (build that first) and
#                  the Photos and xkcd apps, if built
#
# Requires arm-none-eabi-gcc and Node.js (nwlink is fetched by npx).

Q ?= @
CC = arm-none-eabi-gcc
BUILD_DIR = output
NWLINK ?= npx --yes -- nwlink@1.0.0

CFLAGS = -std=c11
CFLAGS += $(shell $(NWLINK) eadk-cflags-device)
CFLAGS += -Os -Wall -Wextra
LDFLAGS = -Wl,--relocatable
LDFLAGS += -nostartfiles
LDFLAGS += --specs=nano.specs
LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level

.PHONY: build
build: $(BUILD_DIR)/app.nwa

# nwlink replaces every installed app, so install them all together.
PHOTOS_NWA = $(wildcard ../photos-app/output/app.nwa ../xkcd-app/output/app.nwa)

.PHONY: run
run: $(BUILD_DIR)/app.nwa
	@echo "INSTALL ../numworks-app/output/app.nwa $< $(PHOTOS_NWA)"
	$(Q) $(NWLINK) install-nwa ../numworks-app/output/app.nwa $< $(PHOTOS_NWA)

$(BUILD_DIR)/app.nwa: $(BUILD_DIR)/main.o $(BUILD_DIR)/icon.o
	@echo "LD      $@"
	$(Q) $(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@

$(BUILD_DIR)/main.o: src/main.c | $(BUILD_DIR)
	@echo "CC      $<"
	$(Q) $(CC) $(CFLAGS) -c $< -o $@

# Same icon as the Claude app.
$(BUILD_DIR)/icon.o: ../numworks-app/src/icon.png | $(BUILD_DIR)
	@echo "ICON    $<"
	$(Q) $(NWLINK) png-icon-o $< $@

$(BUILD_DIR):
	$(Q) mkdir -p $@

.PHONY: clean
clean:
	$(Q) rm -rf $(BUILD_DIR)
