CC = arm-none-eabi-gcc
FONT_DIR = ../../common
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -fno-zero-initialized-in-bss -Wall -Wextra -Werror -I$(FONT_DIR)

DEPS = start.S main.c bootscr.c mnand_ro.h pmic_touch.h slot1390.h stockboot.h ../../common/console.h ../../common/dualboot.h ../../common/bootui.h ../../common/bootmenu.h ../../common/bootscr480.h ../../common/bootflow.h $(FONT_DIR)/font.h

m5.bin: $(DEPS) link.ld
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,m5.map start.S main.c -lgcc -o m5.elf
	arm-none-eabi-objcopy -O binary m5.elf m5.bin
	python3 image_check.py m5.bin
	sha256sum m5.bin

# test build, run from the resident monitor: nuvimon.py run m5_ram.bin --addr 0x02000000
m5_ram.bin: $(DEPS) ram.ld
	$(CC) $(CFLAGS) -DRAMBUILD -Wl,-T,ram.ld start.S main.c -lgcc -o m5_ram.elf
	arm-none-eabi-objcopy -O binary m5_ram.elf m5_ram.bin

preview: preview.c bootscr.c ../../common/dualboot.h ../../common/bootui.h ../../common/bootmenu.h ../../common/bootscr480.h ../../common/bootflow.h $(FONT_DIR)/font.h
	cc -O2 -Wall -Wextra -I$(FONT_DIR) preview.c -o $@

clean:
	rm -f m5.elf m5.bin m5.map m5_ram.elf m5_ram.bin preview
