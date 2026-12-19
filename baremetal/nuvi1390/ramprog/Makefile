CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -nostdlib -Wall -Wextra -Werror
BLOBS = ../../../blobs/nuvi1390

all: hello.bin btbcsp.bin

%.bin: %.c link.ld
	$(CC) $(CFLAGS) -Wl,-T,link.ld $< -lgcc -o $*.elf
	arm-none-eabi-objcopy -O binary $*.elf $@

gpsboot.bin: gpsboot.c link.ld $(BLOBS)/gpsA.bin $(BLOBS)/gpsB.bin
	$(CC) $(CFLAGS) -Wa,-I$(BLOBS) -Wl,-T,link.ld gpsboot.c -lgcc -o gpsboot.elf
	arm-none-eabi-objcopy -O binary gpsboot.elf $@

clean:
	rm -f *.elf *.bin
