CC = arm-none-eabi-gcc
FONT_DIR = ../../common
CFLAGS = -fno-delete-null-pointer-checks -marm -mcpu=arm926ej-s -O2 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -I$(FONT_DIR)
# OS image carried for autoboot: make OS=path/to/nuttx.bin
# Default: nuttx/nuttx.bin if present, else monitor-only (OS=/dev/null).
OS ?= $(firstword $(wildcard ../../../nuttx/nuttx.bin) /dev/null)
OSBIN = $(if $(filter /dev/null,$(OS)),empty.bin,$(OS))
PAD = python3 -I -c "import os,sys;f=sys.argv[1];n=os.path.getsize(f);open(f,'ab').write(b'\xff'*((-n)%256))"

DEPS = start.S main.c bootscr.c slot52.h emmc52.h stock52.h os_payload.S $(OSBIN) $(addprefix $(FONT_DIR)/,font.h bootui.h bootmenu.h bootscr480.h bootflow.h dualboot.h)

usbdebug.bin: $(DEPS) link.ld
	$(CC) $(CFLAGS) -T link.ld -DOS_BIN='"$(abspath $(OSBIN))"' start.S main.c os_payload.S -lgcc -o usbdebug.elf
	arm-none-eabi-objcopy -O binary usbdebug.elf $@
	@$(PAD) $@
	sha256sum $@

# test build, run from the resident monitor: nuvimon.py run usbdebug_ram.bin --addr 0x11300000
usbdebug_ram.bin: $(DEPS) link.ld
	sed 's/0x10032000/0x11300000/' link.ld > ram.ld
	$(CC) $(CFLAGS) -DRAMBUILD -T ram.ld -DOS_BIN='"$(abspath $(OSBIN))"' start.S main.c os_payload.S -lgcc -o usbdebug_ram.elf
	arm-none-eabi-objcopy -O binary usbdebug_ram.elf $@
	rm -f ram.ld

preview: preview.c bootscr.c $(addprefix $(FONT_DIR)/,font.h bootui.h bootmenu.h bootscr480.h dualboot.h)
	cc -O2 -Wall -Wextra -I$(FONT_DIR) preview.c -o $@

empty.bin:
	: > $@

clean:
	rm -f usbdebug.elf usbdebug.bin usbdebug_ram.elf usbdebug_ram.bin ram.ld empty.bin preview
