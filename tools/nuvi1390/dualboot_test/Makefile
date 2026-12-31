# make            pure-logic and host-tool tests
# make emu        also runs the real monitor binary in an ARM926 emulator (pip install unicorn; PY=...)
PY ?= python3
MON = ../../../baremetal/nuvi1390/monitor
RP = ../../../baremetal/nuvi1390/ramprog

test: test_dualboot
	./test_dualboot
	$(PY) test_mkslot.py

test_dualboot: test_dualboot.c ../../../baremetal/common/dualboot.h $(MON)/slot1390.h
	cc -O1 -g -Wall -Wextra -fsanitize=address,undefined $< -o $@

emu: test
	$(MAKE) -C $(MON) m5.bin m5_ram.bin
	$(MAKE) -C $(RP) region7f.bin stockram.bin slotwrite.bin slotwrite_armed.bin
	$(PY) emu1390.py

clean:
	rm -f test_dualboot
