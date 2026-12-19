# gpssim: host tests of the nuvi 1390 position path

Two tools, both running the real `apps/examples/nuvigps/gps_sta_meas.c` (block → transmit times) and the 52's solver
`gps_nav.c` (`gnav_subframe()`, `gnav_solve()`):

- `sim1390` synthesizes RPC 0x1b measurement blocks and RPC 0x16 subframes (format: docs/nuvi1390_gps.md)
  from real broadcast ephemerides in a local MT3328 binary capture (private,
  not in git). The receiver position is derived from the satellite geometry at run time; only errors are printed.
- `replay1390` replays a unit's `gpslog.txt` (SF and BLK lines written by `gps_sta.c`). It prints statistics only, never
  coordinates: logs contain the location and stay out of git.

```
make -C tools/nuvi1390/gpssim
tools/nuvi1390/gpssim/sim1390 CAPTURE.bin
tools/nuvi1390/gpssim/replay1390 gpslog.txt [--since-convention] [--drain-tick]
```

## Conventions (confirmed by the first outdoor log, 2026-12-18: 5 PRNs tracked, 109 subframes)

- **A1: ms (+0x02) + code (+0x04)/1614809592 COUNTS DOWN.** It is the time *until* the next word (sync) or bit
  boundary, sampled at the block tick +0x180: from one 1-s block to the next it changes by −1 s (mod 0.6) (PRN 22:
  +200.027 ms each block = −999.973 ms mod 600). The first adapter read it as time *since* the boundary. Every
  fraction then had the wrong sign and the solver rejected every epoch (log: `MEAS ... nmeas 4 valid 0`).
- **A2:** word boundaries are aligned to the subframe edges (IS-GPS-200).
- **A3: the 0x16 record's +0x2c word is that PRN's receive tick of the subframe end.** For all 5 PRNs,
  (value + (block tick − tag)/ticks_per_s) mod 0.6 s = 0.0189 s: the boundary arrives 19 ms after the tag, the same for
  every PRN, so the offset goes into the clock bias. `gsm_subframe()` takes the tag and ties the HOW TOW to the
  boundary nearest it. The drain latency no longer matters. (+0x30 = a ms counter, +6000 per subframe; +0x34 unknown.)
- **A4/A5:** Doppler ×4092/2²² Hz is for display only; C/N0 = 10·log10(power) only gates `GSM_MIN_CN0` (20).
- The coprocessor tick runs about −29 ppm against GPS time on this unit (replay, time-of-fix vs tick).

## Results

`replay1390` on the outdoor log (603 blocks, 4 satellites with a complete ephemeris):

| reading | fixes | scatter of the fixes around their mean |
|---|---|---|
| fixed (A1 countdown, A3 tag) | 57 (all with 4 satellites, PDOP ≤ 7.6) | rms 12.5 m, max 27.6 m; GPS time vs tick linear to 120 m·c; on the Earth's surface |
| `--since-convention` (old A1) | 0 | (as live: `valid 0`) |
| `--drain-tick` (old A3: log time of the drain) | 55 | rms 734 m, max 3.8 km |

`sim1390` (8 ephemerides, 7 visible, one satellite bit-sync only):

| scenario | result |
|---|---|
| exact (no noise) | first fix 48 s, a fix on every block after it, max error 0.03 m / 8.7e-11 s → PASS |
| 3 m noise | max 21 m at PDOP ≤ 3.4 (geometry, ≤ 4σ·PDOP) → PASS |
| tick wrap, −25 ppm tick clock | same → PASS |
| subframe delivery 0.70 s after its end | same → PASS (the tag, not the drain time, anchors it) |
| tag 0.25 s off | same → PASS (still the nearest boundary) |
| tag 0.35 s off (violates A3) | no fix (expected FAIL) |
| value read as "since" (old A1) | no fix (expected FAIL) |

## Hooks in gps_sta.c (applied)

1. `gsm_reset()` at session start and after every coprocessor restart (the gnav ephemerides/time are kept).
2. `gsm_block(nav, b, &st)` in `read_block()` right after the 0x1b call, before `rpc1(0x21, …)` reuses `g_r.buf`.
3. During the 0x16 drain, the subframes `gnav_subframe()` accepted are buffered with their record tag (+0x2c). After
   the drain, `gsm_subframe(prn, w, tag)` is called for each.

## Warm start (apps/examples/nuvigps/gps_state.c)

The unit has no RTC backup: at power-on the time is unknown.  `gps_sta.c` keeps
`/mnt/garmin/.gps_state.bin` (private: holds the last position; never logged, never committed):
ephemerides + almanac, last fix, GPS time of the save, and the receiver frequency offset (TCXO,
tracker NCO units).  Saved at the first fix, every 5 min while the time is live, and at GPS stop.
At start:

- **Frequency search narrowed**: `0x11(nco, 1)` + `0x12(nco + 20000, nco - 20000)` (the range is
  absolute min/max, not centre ± span; the tracker steps 8000 from min to max and tries the NCO first)
  -> 5 frequency steps per satellite instead of 25.  Nothing tracked in 90 s -> full range again.
- **Sky-search order** (`0x15`): satellites above the horizon at the last save first.
- **Ephemerides preloaded**: a fix needs one live subframe (time) instead of subframes 1-3 of each
  satellite.  Ephemerides more than 4 h from toe are dropped after the first live subframe.

`replay1390 LOG --warm` replays the log cold, captures the state at the end (as the unit would save
it), checks the file round trip, then replays every session again with it preloaded;
`--stale` makes the saved ephemerides 5 h old (must give the cold result: they are dropped).
It also checks the sign of the Doppler term in the offset estimate (+1: spread < 1 NCO unit vs
~4000 for -1).  Acquisition (the tracker's search) is not modelled - only the decode/fix side.
