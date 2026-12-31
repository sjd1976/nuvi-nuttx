CC = arm-none-eabi-gcc
CFLAGS = -marm -mcpu=arm926ej-s -O2 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -fno-delete-null-pointer-checks
BLOBS = ../../../blobs/nuvi52

PROGS = bltest.bin tonetest.bin powertest.bin sdtest2.bin slotwrite.bin

all: $(PROGS)

%.bin: %.c api.h link_ram.ld
	$(CC) $(CFLAGS) -T link_ram.ld $< -lgcc -o $*.elf
	arm-none-eabi-objcopy -O binary $*.elf $@

SLOT = $(addprefix ../monitor/,slot52.h emmc52.h) ../../common/dualboot.h
slotwrite.bin: $(SLOT)

# Contains flash write code (slot only).  Not part of 'all'; see the top of slotwrite.c.
slotwrite_armed.bin: slotwrite.c api.h link_ram.ld $(SLOT)
	$(CC) $(CFLAGS) -DEMMC_SLOT_WRITE -T link_ram.ld $< -lgcc -o slotwrite_armed.elf
	arm-none-eabi-objcopy -O binary slotwrite_armed.elf $@

gpsboot.bin: gpsboot.c api.h link_ram.ld $(BLOBS)/gps_dsp.bin
	$(CC) $(CFLAGS) -Wa,-I$(BLOBS) -T link_ram.ld gpsboot.c -lgcc -o gpsboot.elf
	arm-none-eabi-objcopy -O binary gpsboot.elf $@

clean:
	rm -f *.elf *.bin
