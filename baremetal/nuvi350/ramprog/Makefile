# Programs for "nuvimon run" (RAM window 0x10100000, r0 = monitor API, return to come back)
all: probe.bin wdthang.bin nandprobe.bin bootstock.bin eccscan.bin menuram.bin menuram350.bin ramtest350.bin sparedump.bin install350.bin
F = -mcpu=arm926ej-s -marm -Os -ffreestanding -nostdlib -Wall -Wextra -Wl,--no-warn-rwx-segments,-e,0x10100000
probe.elf: probe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld probe.c -lgcc -o $@
nandprobe.elf: nandprobe.c prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld nandprobe.c -lgcc -o $@
bootstock.elf: bootstock.c ../monitor/lz4.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld bootstock.c -lgcc -o $@
eccscan.elf: eccscan.c ../monitor/nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -Wno-unused-function -T prog.ld eccscan.c -lgcc -o $@
sparedump.elf install350.elf: %.elf: %.c ../monitor/nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h prog.ld Makefile
	arm-none-eabi-gcc $(F) -Wno-unused-function -T prog.ld $< -lgcc -o $@
menuram.elf: menuram.S ../monitor/dual200.bin prog.ld Makefile
	arm-none-eabi-gcc $(F) -T prog.ld menuram.S -o $@
menuram350.elf: menuram.S ../monitor/ldr.bin prog.ld Makefile
	arm-none-eabi-gcc $(F) -DNUVI350 -T prog.ld menuram.S -o $@
ramtest350.elf: menuram.S ../monitor/ram350.bin prog.ld Makefile
	arm-none-eabi-gcc $(F) -DNUVI350 -DRAMSLOTS -T prog.ld menuram.S -o $@
../monitor/dual200.bin ../monitor/ldr.bin ../monitor/ram350.bin:
	$(MAKE) -C ../monitor $(@F)
wdthang.elf: wdthang.S Makefile
	arm-none-eabi-gcc $(F) -T prog.ld wdthang.S -o $@
%.bin: %.elf
	arm-none-eabi-objcopy -O binary $< $@
clean:
	rm -f *.elf *.bin
