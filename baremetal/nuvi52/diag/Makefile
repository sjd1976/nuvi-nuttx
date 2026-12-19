CC=arm-none-eabi-gcc
CFLAGS=-marm -mcpu=arm926ej-s -O2 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra
colorbars.bin: start.S main.c link.ld
	$(CC) $(CFLAGS) -T link.ld start.S main.c -lgcc -o colorbars.elf
	arm-none-eabi-objcopy -O binary colorbars.elf $@
	@python3 -I -c "import os;n=os.path.getsize('$@');open('$@','ab').write(b'\xff'*((-n)%256))"
	sha256sum $@
clean:
	rm -f colorbars.elf colorbars.bin
