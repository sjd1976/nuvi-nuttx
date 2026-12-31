# ldr.bin -> SD card: Garmin/Updater/0476/ldr.bin   (RAM only, nothing is flashed)
CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -marm -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib -fno-zero-initialized-in-bss -Wall -Wextra -Werror
ldr.bin: start.S main.c udc.h sdboot.h sdhost.h link.ld ../lcd.h bootscr200.h ../../common/bootui.h ../../common/bootmenu.h ../../common/dualboot.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -Wl,-T,link.ld,-Map,monitor.map,--no-warn-rwx-segments start.S main.c -lgcc -o monitor.elf
	arm-none-eabi-objcopy -O binary monitor.elf ldr.bin
	python3 ../check_ldr.py ldr.bin

# nuvi 200 -> SD card: Garmin/Updater/0660/ldr.bin
ldr200.bin: start.S main.c udc.h sdboot.h sdhost.h link.ld ../lcd.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DNUVI200 -Wl,-T,link.ld,--no-warn-rwx-segments start.S main.c -lgcc -o monitor200.elf
	arm-none-eabi-objcopy -O binary monitor200.elf ldr200.bin
	python3 ../check_ldr.py ldr200.bin 660

# nuvi 200 -> Region 0x0e dual-boot monitor (Option A: NuttX + stock Garmin 3.60 in NAND)
dual200.bin: start.S main.c udc.h sdboot.h sdhost.h nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h lz4.h link.ld ../lcd.h bootscr200.h ../../common/bootui.h ../../common/bootmenu.h ../../common/dualboot.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DNUVI200 -DDUALBOOT200 -Wl,-T,link.ld,-Map,dual200.map,--no-warn-rwx-segments start.S main.c -lgcc -o dual200.elf
	arm-none-eabi-objcopy -O binary dual200.elf dual200.bin
	python3 ../check_ldr.py dual200.bin 660

# nuvi 350 -> region 0x0e, the same with Garmin 6.20
dual350.bin: start.S main.c udc.h sdboot.h sdhost.h nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h lz4.h link.ld ../lcd.h bootscr200.h ../../common/bootui.h ../../common/bootmenu.h ../../common/dualboot.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DDUALBOOT350 -Wl,-T,link.ld,-Map,dual350.map,--no-warn-rwx-segments start.S main.c -lgcc -o dual350.elf
	arm-none-eabi-objcopy -O binary dual350.elf dual350.bin
	python3 ../check_ldr.py dual350.bin

# nuvi 350 dual-boot menu for a test without flash writes: tools/nuvi350/ramtest350.py
ram350.bin: start.S main.c udc.h sdboot.h sdhost.h nand_ro.h ../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h lz4.h link.ld ../lcd.h bootscr200.h ../../common/bootui.h ../../common/bootmenu.h ../../common/dualboot.h ../../common/font.h ../check_ldr.py
	$(CC) $(CFLAGS) -DDUALBOOT350 -DRAMSLOTS -Wl,-T,link.ld,-Map,ram350.map,--no-warn-rwx-segments start.S main.c -lgcc -o ram350.elf
	arm-none-eabi-objcopy -O binary ram350.elf ram350.bin
	python3 ../check_ldr.py ram350.bin

# pictures of the nuvi 200 menu on the PC:  ./preview200 DIR
preview200: preview200.c bootscr200.h ../../common/bootui.h ../../common/bootmenu.h ../../common/dualboot.h ../../common/font.h
	gcc -O1 -Wall -Wextra -Wno-unused-function -o $@ preview200.c

clean:
	rm -f monitor.elf ldr.bin monitor.map monitor200.elf ldr200.bin dual200.elf dual200.bin dual200.map dual350.elf dual350.bin dual350.map ram350.elf ram350.bin ram350.map preview200
