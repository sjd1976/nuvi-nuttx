CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -Wall -Wextra -Werror
diag.bin: start.S main.c link.ld
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,diag.map start.S main.c -lgcc -o diag.elf
	arm-none-eabi-objcopy -O binary diag.elf diag.bin
	python3 ../monitor/image_check.py diag.bin

clean:
	rm -f diag.elf diag.bin diag.map
