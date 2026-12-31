CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -nostdlib -Wall -Wextra -Werror
BLOBS = ../../../blobs/nuvi1390

DUAL = ramlib.h ../../common/dualboot.h ../monitor/slot1390.h ../monitor/mnand_ro.h ../monitor/stockboot.h

all: hello.bin btbcsp.bin region7f.bin stockram.bin slotwrite.bin

region7f.bin: $(DUAL)

stockram.bin slotwrite.bin: %.bin: %.c link_stub.ld $(DUAL)
	$(CC) $(CFLAGS) -Wl,-T,link_stub.ld $< -lgcc -o $*.elf
	arm-none-eabi-objcopy -O binary $*.elf $@

# Contains flash write code (slot only).  Not part of 'all'; see the top of slotwrite.c.
slotwrite_armed.bin: slotwrite.c link_stub.ld $(DUAL)
	$(CC) $(CFLAGS) -DSLOT_WRITE_ARMED -Wl,-T,link_stub.ld $< -lgcc -o slotwrite_armed.elf
	arm-none-eabi-objcopy -O binary slotwrite_armed.elf $@

%.bin: %.c link.ld
	$(CC) $(CFLAGS) -Wl,-T,link.ld $< -lgcc -o $*.elf
	arm-none-eabi-objcopy -O binary $*.elf $@

gpsboot.bin: gpsboot.c link.ld $(BLOBS)/gpsA.bin $(BLOBS)/gpsB.bin
	$(CC) $(CFLAGS) -Wa,-I$(BLOBS) -Wl,-T,link.ld gpsboot.c -lgcc -o gpsboot.elf
	arm-none-eabi-objcopy -O binary gpsboot.elf $@

clean:
	rm -f *.elf *.bin
