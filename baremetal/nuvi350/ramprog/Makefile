# Programs for "nuvimon run" (RAM window 0x10100000, r0 = monitor API, return to come back)
all: probe.bin wdthang.bin nandprobe.bin bootstock.bin eccscan.bin menuram.bin
F = -mcpu=arm926ej-s -marm -Os -ffreestanding -nostdlib -Wall -Wextra -Wl,--no-warn-rwx-segments,-e,0x10100000
probe.elf: probe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld probe.c -lgcc -o $@
nandprobe.elf: nandprobe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld nandprobe.c -lgcc -o $@
bootstock.elf: bootstock.c ../monitor/lz4.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld bootstock.c -lgcc -o $@
eccscan.elf: eccscan.c ../monitor/nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -Wno-unused-function -T prog.ld eccscan.c -lgcc -o $@
menuram.elf: menuram.S ../monitor/dual200.bin prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld menuram.S -o $@
../monitor/dual200.bin:
	$(MAKE) -C ../monitor dual200.bin
wdthang.elf: wdthang.S Makefile
	arm-none-eabi-gcc $(F) -T prog.ld wdthang.S -o $@
%.bin: %.elf
	arm-none-eabi-objcopy -O binary $< $@
clean:
	rm -f *.elf *.bin
