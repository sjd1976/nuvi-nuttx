# ldr.bin -> SD card: Garmin/Updater/0476/ldr.bin   (RAM only, nothing is flashed)
CC = arm-none-eabi-gcc
CFLAGS = -march=armv4t -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -Wall -Wextra -Werror
ldr.bin: start.S main.c link.ld ../lcd.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,diag.map,--no-warn-rwx-segments start.S main.c -lgcc -o diag.elf
	arm-none-eabi-objcopy -O binary diag.elf ldr.bin
	python3 ../check_ldr.py ldr.bin

# nuvi 200 (HWID 660, software 3.60) -> SD card: Garmin/Updater/0660/ldr.bin
ldr200.bin: start.S main.c link.ld ../lcd.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DHWID=660 -DSWVER=360 -DANYFB '-DNAME="nuvi 200"' -Wl,-T,link.ld,--no-warn-rwx-segments start.S main.c -lgcc -o diag200.elf
	arm-none-eabi-objcopy -O binary diag200.elf ldr200.bin
	python3 ../check_ldr.py ldr200.bin 660

clean:
	rm -f diag.elf ldr.bin diag.map diag200.elf ldr200.bin
