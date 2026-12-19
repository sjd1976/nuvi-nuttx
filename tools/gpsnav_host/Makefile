APP = ../../apps/examples/nuvigps

test_nav: test_nav.c $(APP)/gps_nav.c $(APP)/gps_nav.h
	cc -O2 -Wall -Wextra -I$(APP) -o $@ test_nav.c $(APP)/gps_nav.c -lm

clean:
	rm -f test_nav
