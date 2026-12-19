# Host test of the nuvi 1390 GPS measurement path (apps/examples/nuvigps/gps_sta_meas.c + gps_nav.c).
APP = ../../../apps/examples/nuvigps

all: sim1390 replay1390

sim1390: sim1390.c $(APP)/gps_sta_meas.c $(APP)/gps_sta_meas.h $(APP)/gps_nav.c $(APP)/gps_nav.h
	cc -O2 -Wall -Wextra -I$(APP) -o $@ sim1390.c $(APP)/gps_sta_meas.c $(APP)/gps_nav.c -lm

replay1390: replay1390.c $(APP)/gps_sta_meas.c $(APP)/gps_sta_meas.h $(APP)/gps_nav.c $(APP)/gps_nav.h $(APP)/gps_state.c $(APP)/gps_state.h
	cc -O2 -Wall -Wextra -I$(APP) -o $@ replay1390.c $(APP)/gps_sta_meas.c $(APP)/gps_nav.c $(APP)/gps_state.c -lm

clean:
	rm -f sim1390 replay1390
