CC = arm-none-eabi-gcc
FONT_DIR = ../../common
CFLAGS = -fno-delete-null-pointer-checks -marm -mcpu=arm926ej-s -O2 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -I$(FONT_DIR)
# OS image carried for autoboot: make OS=path/to/nuttx.bin
# Default: nuttx/nuttx.bin if present, else monitor-only (OS=/dev/null).
OS ?= $(firstword $(wildcard ../../../nuttx/nuttx.bin) /dev/null)
OSBIN = $(if $(filter /dev/null,$(OS)),empty.bin,$(OS))
PAD = python3 -I -c "import os,sys;f=sys.argv[1];n=os.path.getsize(f);open(f,'ab').write(b'\xff'*((-n)%256))"

usbdebug.bin: start.S main.c bootscr.c $(FONT_DIR)/font.h os_payload.S link.ld $(OSBIN)
	$(CC) $(CFLAGS) -T link.ld -DOS_BIN='"$(abspath $(OSBIN))"' start.S main.c os_payload.S -lgcc -o usbdebug.elf
	arm-none-eabi-objcopy -O binary usbdebug.elf $@
	@$(PAD) $@
	sha256sum $@

preview: preview.c bootscr.c $(FONT_DIR)/font.h
	cc -O2 -Wall -Wextra -I$(FONT_DIR) preview.c -o $@

empty.bin:
	: > $@

clean:
	rm -f usbdebug.elf usbdebug.bin empty.bin preview
