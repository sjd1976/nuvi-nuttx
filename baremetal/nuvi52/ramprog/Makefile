CC = arm-none-eabi-gcc
CFLAGS = -marm -mcpu=arm926ej-s -O2 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -fno-delete-null-pointer-checks
BLOBS = ../../../blobs/nuvi52

PROGS = bltest.bin tonetest.bin powertest.bin sdtest2.bin

all: $(PROGS)

%.bin: %.c api.h link_ram.ld
	$(CC) $(CFLAGS) -T link_ram.ld $< -lgcc -o $*.elf
	arm-none-eabi-objcopy -O binary $*.elf $@

gpsboot.bin: gpsboot.c api.h link_ram.ld $(BLOBS)/gps_dsp.bin
	$(CC) $(CFLAGS) -Wa,-I$(BLOBS) -T link_ram.ld gpsboot.c -lgcc -o gpsboot.elf
	arm-none-eabi-objcopy -O binary gpsboot.elf $@

clean:
	rm -f *.elf *.bin
