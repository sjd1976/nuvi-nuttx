CC = arm-none-eabi-gcc
FONT_DIR = ../../common
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -fno-zero-initialized-in-bss -Wall -Wextra -Werror -I$(FONT_DIR)

m5.bin: start.S main.c bootscr.c ../../common/console.h link.ld $(FONT_DIR)/font.h
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,m5.map start.S main.c -lgcc -o m5.elf
	arm-none-eabi-objcopy -O binary m5.elf m5.bin
	python3 image_check.py m5.bin
	sha256sum m5.bin

m5_ram.bin: start.S main.c bootscr.c ../../common/console.h ram.ld $(FONT_DIR)/font.h
	$(CC) $(CFLAGS) -Wl,-T,ram.ld start.S main.c -lgcc -o m5_ram.elf
	arm-none-eabi-objcopy -O binary m5_ram.elf m5_ram.bin

preview: preview.c bootscr.c $(FONT_DIR)/font.h
	cc -O2 -Wall -Wextra -I$(FONT_DIR) preview.c -o $@

clean:
	rm -f m5.elf m5.bin m5.map m5_ram.elf m5_ram.bin preview
