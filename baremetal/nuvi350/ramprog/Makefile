# Programs for "nuvimon run" (RAM window 0x10100000, r0 = monitor API, return to come back)
all: probe.bin wdthang.bin nandprobe.bin bootstock.bin
F = -mcpu=arm926ej-s -marm -Os -ffreestanding -nostdlib -Wall -Wextra -Wl,--no-warn-rwx-segments,-e,0x10100000
probe.elf: probe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld probe.c -lgcc -o $@
nandprobe.elf: nandprobe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld nandprobe.c -lgcc -o $@
bootstock.elf: bootstock.c ../monitor/lz4.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld bootstock.c -lgcc -o $@
wdthang.elf: wdthang.S Makefile
	arm-none-eabi-gcc $(F) -T prog.ld wdthang.S -o $@
%.bin: %.elf
	arm-none-eabi-objcopy -O binary $< $@
clean:
	rm -f *.elf *.bin
