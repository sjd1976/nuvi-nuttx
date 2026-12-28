# ldr.bin -> SD card: Garmin/Updater/0476/ldr.bin   (RAM only, nothing is flashed)
CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -fno-zero-initialized-in-bss -Wall -Wextra -Werror
ldr.bin: start.S main.c udc.h sdboot.h sdhost.h link.ld ../lcd.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,monitor.map,--no-warn-rwx-segments start.S main.c -lgcc -o monitor.elf
	arm-none-eabi-objcopy -O binary monitor.elf ldr.bin
	python3 ../check_ldr.py ldr.bin

# nuvi 200 -> SD card: Garmin/Updater/0660/ldr.bin
ldr200.bin: start.S main.c udc.h sdboot.h sdhost.h link.ld ../lcd.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DNUVI200 -Wl,-T,link.ld,--no-warn-rwx-segments start.S main.c -lgcc -o monitor200.elf
	arm-none-eabi-objcopy -O binary monitor200.elf ldr200.bin
	python3 ../check_ldr.py ldr200.bin 660

clean:
	rm -f monitor.elf ldr.bin monitor.map monitor200.elf ldr200.bin
