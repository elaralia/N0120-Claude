# Makefile — Build the bare-metal N0120 firmware for external flash.
#
# Produces firmware.bin (raw binary at 0x90000000) and firmware.dfu
# (DFU-suffix file for LibreCalc DFU mode, VID:PID 0483:a291).

PREFIX  := arm-none-eabi-
CC      := $(PREFIX)gcc
OBJCOPY := $(PREFIX)objcopy
SIZE    := $(PREFIX)size

SHARED  := ../shared

CFLAGS := -mcpu=cortex-m7 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard \
          -Os -g -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -fno-exceptions \
          -I$(SHARED) \
          -DSTM32H725xx

LDFLAGS := -mcpu=cortex-m7 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard \
           -T linker.ld -nostartfiles -nostdlib \
           -Wl,--gc-sections -Wl,-Map=firmware.map

OBJECTS := startup.o main.o

.PHONY: all clean

all: firmware.bin firmware.dfu

firmware.elf: $(OBJECTS) linker.ld
	$(CC) $(LDFLAGS) $(OBJECTS) -o $@
	$(SIZE) $@

firmware.bin: firmware.elf
	$(OBJCOPY) -O binary $< $@

# Generate a DFU file for LibreCalc DFU mode (0483:a291), target 0x90000000.
firmware.dfu: firmware.bin
	python3 ../firmware/dfuse_pack.py -b 0x90000000:$< -d 0x0483:0xa291 $@

startup.o: startup.s
	$(CC) $(CFLAGS) -c $< -o $@

main.o: main.c $(SHARED)/claude_link.h $(SHARED)/claude_link_frame.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f *.o *.elf *.bin *.dfu *.map
