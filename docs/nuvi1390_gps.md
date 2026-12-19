# nüvi 1390 GPS: the STA2062 on-chip OS20 coprocessor

Audience: developers and coding agents who work on `sta206x_gps.c` or `apps/examples/nuvigps` for the 1390. The code is
the source of truth. *(bring-up notes, not re-verified)* marks facts that come from bring-up measurements rather than
the current code. Hardware overview: [nuvi1390.md](nuvi1390.md). The solver (`gps_nav.c`) is shared with the nüvi 52;
its protocol side for the 52 is in [nuvi52_gps.md](nuvi52_gps.md).

The STA2062 has a GPS baseband coprocessor with its own 64 KB RAM. It runs two Garmin/ST images under OS20 and does
acquisition, tracking and bit/subframe sync. It pushes nothing: the ARM side polls it through a small mailbox RPC
("RCIF"). The ARM computes the position itself from raw measurement blocks and subframes: there is no NMEA and no
position output from the coprocessor.

---

## 0. Rules

- The coprocessor images (`gpsA.bin`, `gpsB.bin`) are Garmin's code. They are extracted locally from the user's own
  6.30 firmware by `python3 tools/extract_blobs.py --device 1390 --gcd <GCD>` into `blobs/nuvi1390/` (gitignored).
  **Never commit them.** The `home` build fails without `gpsA.bin` (`$(error)` in `Make.defs`) when
  `CONFIG_STA206X_GPS=y`.
- Don't copy the MSP1 RF front-end register values from `sta206x_gps.c` into docs or other code. Call `msp1_rf_init()`.
- **Privacy:** `/mnt/garmin/gpslog.txt` (and `gpslog.old`) contain raw measurement and subframe words that encode the
  receiver position. `/mnt/garmin/.gps_state.bin` holds the last fix. The `gps` and `gps sats` commands print the
  position and satellite azimuth/elevation. Never commit, publish or paste any of these. For screenshots and demos use
  the simulator (default: Greenwich, 51.4769 / -0.0005 / 46 m).

---

## 1. Hardware and registers

| Item | Address / value | Notes |
|---|---|---|
| GPS RAM | `0x10190000`..`0x1019ffff` (64 KB) | The coprocessor sees it at `0x0000`. Images A and B are loaded at offset 0. |
| Doorbell | `0x101a0000` | bit 15 = "RPC posted" |
| Pending | `0x101a0004` | bit 0 = image A alive, bit 1 = image B alive, bit 15 = RPC |
| Mask | `0x101a0008` | IRQ mask (kept 0; IRQ 48 isn't used) |
| Run | `0x101a2000` | bit 0 = core running. Cleared = held. |
| Clock | `SRC_GPSCKCR` `0x101e0058` | bits 3:0 GPSCLK4x divider, bit 4 GPSCLK16SEL (internal 16 MHz). Port values: 6 → 5 during boot, 5 for image B (RF chip clock), `0x15` only as a fallback. |
| RF enable | GPIO 51 = bank `0x101e5000` bit 19 | High = RF front end and TCXO powered. The loader leaves it an output driven **low**: without setting it, image B runs but samples nothing. |
| RF config | MSP1 `0x101f1000` (SPI mode) | 5 register writes to the RF chip (`msp1_rf_init()`), right after GPIO 51, as the stock software does |
| Tick | 1019577.3465539265 Hz (`GSM_TICKS_S`) | The coprocessor's sample/epoch counter (RPC `0x24`). On the test unit it runs about -29 ppm against GPS time *(bring-up notes)*. |

---

## 2. Source map

| File | Role |
|---|---|
| `nuttx/arch/arm/src/sta206x/sta206x_gps.c` | `/dev/gps`: boot, RPC transport, stop. Images embedded with `.incbin` from `STA206X_GPS_IMGDIR`. |
| `nuttx/boards/arm/sta206x/nuvi1390/include/board.h` | `GPSIOC_BOOT` / `GPSIOC_RPC` / `GPSIOC_STOP` = `_BOARDIOC(0x50..0x52)`, `struct gps_rpc_s` |
| `apps/examples/nuvigps/gps_sta.c` | the receiver task `gpsd`: setup, polling loop, subframe parity, restarts, log, warm-start hooks |
| `apps/examples/nuvigps/gps_sta_meas.c`, `.h` | measurement adapter: block records → satellite transmit times → `gnav_solve()` |
| `apps/examples/nuvigps/gps_state.c`, `.h` | warm-start state file (portable, also built on the host) |
| `apps/examples/nuvigps/gps_nav.c`, `.h` | ephemeris/almanac decode and least-squares solver (shared with the 52) |
| `apps/examples/nuvigps/gps_main.c` | the `gps` NSH command |
| `apps/examples/nuvigps/Makefile` | with `CONFIG_STA206X_GPS`: `gps_sta.c`, `gps_sta_meas.c`, `gps_state.c`; otherwise the 52 backend (`gps_proto.c`, `gps_dsp.S`). `gps_nav.c` always. |
| `baremetal/nuvi1390/ramprog/gpsboot.c` | bare-metal boot test of the two images (for `nuvimon run`) |
| `tools/nuvi1390/gpssim/` | host tests: `sim1390` (synthetic) and `replay1390` (replays a unit log) |

---

## 3. `/dev/gps` (`sta206x_gps.c`)

### 3.1 `GPSIOC_BOOT`

1. Hold: run bit off, pending/mask cleared, `GPSCKCR = 5`.
2. GPIO 51 to output high, wait 20 ms (RF/TCXO power-up).
3. `msp1_rf_init()` (MSP1 in SPI mode, 5 writes, each waits for TX empty with a 10 ms timeout).
4. `GPSCKCR` 6, then 5 (each write is read back with a 10 ms timeout).
5. Image A: clear all 64 KB of GPS RAM, copy the image word by word **and read back each word** (`-EIO` on a mismatch),
   set run, wait up to 100 ms for pending bit 0. A is a short self-test; its result is only logged.
6. Image B: hold, set `GPSCKCR` (first try 5, second try `0x15`), clear + load + verify, run, wait up to 3 s for pending
   bit 1. With `0x15` the DSP starts without the RF clock but then **samples nothing**: the fallback exists only to
   tell "clock" from "image" problems.
7. On success `state = 1`. On failure the core is held again and `-ETIMEDOUT` / `-EIO` returned.

The syslog line `gps: image A alive N ms, image B alive N ms (GPSCKCR 0x05)` confirms a normal boot.

### 3.2 `GPSIOC_RPC` (RCIF mailbox)

`struct gps_rpc_s { uint32_t id; uint32_t p[10]; uint32_t result; uint32_t inlen; uint32_t outlen; uint8_t buf[0x300]; }`

| GPS RAM offset | Content |
|---|---|
| `0xfcb0` | call id. The ARM writes it last; the coprocessor writes 0 when done. |
| `0xfcb4` | result |
| `0xfcb8`..`0xfcdf` | parameters p0..p9 |
| `0xfd00`..`0xffff` | struct pool (0x300 bytes) |

Sequence: if `[0xfcb0] != 0` (a previous call timed out), wait up to 2 more seconds. If it finishes, count it as
`late`; otherwise return **`-EBUSY` (hung)**. Then clear the result and write p0..p9. If `inlen` or `outlen` is
non-zero, copy `inlen` bytes into the pool (zero-padded to `max(inlen, outlen)`) and set p0 = `0x0000fd00` (the pool as
the coprocessor sees it). Clear pending bit 15, write the id, set doorbell bit 15. Then poll `[0xfcb0] == 0` (spin
2 ms, then 1 ms sleeps) for up to 1 s, else **`-ETIMEDOUT`**. On completion, copy `outlen` bytes back from the pool and
return the result. Calls are serialised by a mutex. IRQ 48 stays off.

### 3.3 `GPSIOC_STOP` and status

`GPSIOC_STOP` holds the core and sets `GPSCKCR = 5`. **GPIO 51 and the RF chip stay powered.**
`read()` returns `state= calls= timeouts= late= run= pend=`.

---

## 4. RPC ids used by the port

| Id | In | Out | Meaning |
|---|---|---|---|
| `0x02` | | | tracker START |
| `0x03` | | | tracker stop request |
| `0x04` | | result `& 0xff` = 1 when stopped | stop poll (polled every 50 ms, up to 20 times) |
| `0x05` | | result `& 0xff` = tracker state (2 = running) | state |
| `0x0d` | p0 = `0x50` | | acquisition threshold (the stock value) |
| `0x11` | p0 = NCO value, p1 = flag | | NCO start value: cold `(0, 0)`, warm `(nco, 1)` |
| `0x12` | p0 = max, p1 = min (absolute NCO units) | | frequency search range: cold `(100000, -100000)`, warm `nco ± 20000`. The tracker steps by 8000 from min to max and tries the start value first: 25 steps cold, 5 warm. |
| `0x15` | 36-byte PRN list (pool) | | sky search order (PRNs to search first). Optional and the least tested: one failure disables it for the session. |
| `0x16` | | 0x38-byte subframe record, result `& 0xff` = 1 if one was returned | next decoded subframe |
| `0x1b` | | 0x190-byte measurement block | read the block |
| `0x1d` | | 0x200 bytes = 16 channel records of 0x20 | channel dump |
| `0x21` | p0 = target tick | | arm the next measurement epoch |
| `0x22` | | result `& 0xff` = 1 when a block is ready | block ready? |
| `0x24` | | result = current tick | read the tick |
| `0x2c` | | 0x18-byte event record, result `& 0xff` = 1 if one was returned | tracker log event |

### 4.1 Record formats (little-endian)

Measurement block (`0x1b`, 0x190 bytes): 16 channel records of 0x18 bytes, then `+0x180` block tick, `+0x184` a ms
counter (unused), `+0x18c` channel-valid mask (bit n = channel n).

| Offset in channel record | Type | Meaning |
|---|---|---|
| `+0x00` | u16 | PRN |
| `+0x02` | u16 | whole ms **until** the next word (or bit) boundary |
| `+0x04` | u32 | code phase, in units of 1/1614809592 ms (`GSM_CODE_UNIT`) |
| `+0x08` | s32 | Doppler, × 4092 / 2²² Hz (display only) |
| `+0x0c` | u16 | sync: 1 = word-synchronised (600 ms boundaries), 0 = bit sync only (20 ms) |
| `+0x10` | u32 | lock counter (logged) |
| `+0x14` | u32 | power. C/N0 = 10·log10(power). It only gates `GSM_MIN_CN0` (20). |

Subframe (`0x16`, 0x38 bytes): `+0x00` u16 PRN, `+0x04`..`+0x2b` ten 30-bit words (24 data bits + 6 parity in bits
29:0), `+0x2c` receive tick of the subframe end (the anchor tag), `+0x30` a ms counter (+6000 per subframe, unused),
`+0x34` unknown.

Channel dump (`0x1d`, 16 × 0x20 bytes): `+0x00` u16 PRN, `+0x04` u32 ms, `+0x08` s8 state (9 = tracking, 10 =
tracking with data), `+0x0c` s32 carrier frequency (NCO units; × 0.0009756 Hz for display), `+0x18` power.

Event (`0x2c`, 0x18 bytes): `+0x00` id, `+0x04`..`+0x17` five words (logged). Ids: 0 acquire start, 1 WAAS acquire
start, 2 acquire passed, 3 acquire failed, 4 acquire debug, 5 statistic, 6 rejected, 7 remove satellite.

---

## 5. Receiver task (`gps_sta.c`)

`gps_start()` creates the task `gpsd` (priority 80, 8 KB stack). The launcher starts it at boot unless Indoor mode is
on (Indoor mode + simulator starts `gps_sim()` instead). With `CONFIG_EXAMPLES_NUVIHOME_GPS_IDLE_OFF_MIN` (10 in
`home`) the launcher stops the receiver after the screen has been dark that long and restarts it when the screen comes
back on.

### 5.1 Setup (`gps_setup()`)

1. `GPSIOC_BOOT`.
2. Wait `GPS_SETTLE_MS` (500 ms). **Don't remove this:** a START right after the alive bit hung the coprocessor in
   about half of the cold starts.
3. Search window: warm (`0x0d 0x50`, `0x11 (nco, 1)`, `0x12 (nco + 20000, nco - 20000)`) if a saved NCO estimate
   exists, warm mode hasn't failed this session, and `|nco| < 132000 - 20000`. Otherwise cold (`0x0d 0x50`,
   `0x11 (0, 0)`, `0x12 (100000, -100000)`).
4. Optional `0x15` sky order: PRNs tracked in the last 5 minutes (most recent first), else the satellites above the
   horizon at the saved position and time, then the rest in PRN order. If `0x15` fails, or the tracker isn't in state 2
   afterwards, seeding is turned off for the session.
5. `0x24` (tick t), `0x21 (t + 1 s)`, `0x02` START, wait 100 ms, `0x05` (expect state 2).

### 5.2 Main loop (every 50 ms)

| Period | Action |
|---|---|
| 50 ms | drain up to 20 events (`0x2c`). If `0x22` says a block is ready: `0x1b`, then `gsm_block()` (**before** the next call reuses the RPC buffer), then re-arm with `0x21 (block tick + 1 s)`. |
| when no block for 2.5 s | re-arm from the current tick: `0x24`, `0x21 (tick + 0.5 s)`. The DSP builds a block only when the target is at most 333 ticks ahead. A target already in the past stalls it for good. |
| 250 ms | drain up to 16 subframes (`0x16`). Parity decode (below). Accepted subframes go to `gnav_subframe()` and are buffered with their `+0x2c` tag. After the drain, `gsm_subframe(prn, words, tag)` for each one. |
| 1 s | `0x05` state, `0x1d` channel dump (UI: PRN, channel, C/N0, tracked), `gst_nco_update()`. Save the state file at the first fix and then every 5 min while GPS time is live. Advance the TOW estimate. |
| 5 s | flush the log |

Subframe parity: standard IS-GPS-200 parity over each 30-bit word, using the previous word's D29*/D30*. A TLM word
read upside down (`0x74..` in the top byte) is inverted. Two word conventions are tried: mode 1 = inverted by D30* as
transmitted, mode 2 = already upright. The first fully valid subframe fixes the mode for the session. Words 2..10
must all pass.

### 5.3 Restart logic (the cold-start hang workaround)

The coprocessor hangs in some cold starts (about 1 in 2..4, indoors *(bring-up notes)*): the tracker goes quiet about
1.6 s after START and the next call that posts to the DSP queue (`0x21`) never returns. The task restarts it when:

- an RPC returned `-EBUSY` (mailbox still busy 2 s after a 1 s timeout), or
- no measurement block for 10 s (even after the 2.5 s re-arms), or
- warm search: nothing reached tracking within 90 s of setup. The saved NCO is then dropped and the full range is used.

A restart is `GPSIOC_STOP`, wait 100 ms, `gps_setup()`, up to 3 tries, then `gsm_reset()`. The ephemerides and time
in `gnav` are kept. At most 20 restarts; the budget resets after 2 minutes without one. The task gives up (phase
ERROR) when setup fails 3 times, when there are more than 50 RPC errors since the last restart, or when it is hung
with the budget used up.

A single `-ETIMEDOUT` is **not** treated as a hang. The coprocessor can be slow while it tracks, and the first outdoor
run lost a 4-satellite track to an over-eager restart. The driver gives the late call 2 more seconds first.

Stop (`gps_stop()`): `0x03`, poll `0x04` until 1, `GPSIOC_STOP`, save the state file, close the log.

---

## 6. Measurement path (`gps_sta_meas.c`) into the shared solver

For each valid channel, the block gives the time **until** the next word boundary (word-synced) or bit boundary (bit
sync only), sampled at the block tick: `value = ms + code / GSM_CODE_UNIT` (ms). The fraction since the boundary is
`modulus - value` (600 ms or 20 ms). This is the satellite transmit time modulo 0.6 s (or 0.02 s) at the block tick.
The missing multiple comes from one of three sources, in this order:

1. **Anchor** (word-synced PRNs): a subframe's HOW TOW is the transmit time of the subframe's end, which is a word
   boundary. The subframe record's `+0x2c` tag is the receive tick of that end (every PRN's boundary arrives a
   constant 19 ms after the tag; the common offset goes into the clock bias). `gsm_subframe()` ties the HOW TOW to the
   boundary nearest the tag. From then on the PRN's boundaries are counted in ticks. Because the tag is used, drain
   latency doesn't matter (tested up to 0.7 s).
2. **Reference**: a word-synced PRN without an anchor is resolved against the median of the anchored transmit times
   of the same epoch (they all lie within about 30 ms of each other).
3. **Prediction**: with a fix younger than 30 s, the transmit time is predicted from the fix and the ephemeris. This
   also resolves bit-sync-only channels (20 ms ambiguity).

Measurements with C/N0 ≥ `GSM_MIN_CN0` (20) go into `nav->mprn[]` / `nav->mtx[]` (up to `GNAV_NCH`), then
`gnav_solve()` runs the 52's least-squares solver (position + clock bias from transmit times). A valid fix also sets
`nav->tow`. Doppler isn't used in the fix.

**Conventions that were wrong once, and how the failure looked:** reading the ms/code value as time *since* the
boundary gives the wrong sign on every fraction: the solver rejects every epoch (log `MEAS ... nmeas 4 valid 0`).
Using the drain time instead of the `+0x2c` tag gives fixes with about 0.7 km rms scatter. Both modes are kept as
`replay1390` options so a regression shows up on the host.

The log line per block: `MEAS rec N word N anchor N ref N fix N unres N nmeas N valid 0|1`.

---

## 7. Warm start and time (`gps_state.c`)

The unit has no RTC backup, so the time is unknown at power-on. `/mnt/garmin/.gps_state.bin` (magic `G13G`,
version 1, size, CRC-32, at most 16 KB; written as `.tmp` and then renamed) holds:

| Content | Use at start |
|---|---|
| ephemerides + almanac (bit masks per PRN) | preloaded into `gnav`: a fix needs one live subframe (for the time) instead of subframes 1-3 of every satellite. After the first live subframe, ephemerides more than 4 h (`GST_EPH_MAX_AGE`) from their toe are dropped. |
| receiver frequency offset (`nco`, TCXO error in tracker NCO units, averaged over `nco_n` estimates) | narrows the search to `nco ± 20000` (`GST_NCO_RANGE`) |
| last fix (ECEF) + GPS week/TOW of the save | sky search order (`gst_order()`: satellites above the horizon at that time first) |

`gst_nco_update()` folds the tracked channels' carrier frequencies into the offset estimate (with a fix, minus each
satellite's predicted Doppler; `gst_dop_sign = +1` was confirmed on the host replay). Saves happen at the first fix,
every 5 min while GPS time is live, and at stop. **The file contains the last position: it is private, and the code
never logs its contents.**

System time: the launcher's `gps_clock_sync()` sets `CLOCK_REALTIME` (and so the RTC) from GPS week + TOW (UTC =
GPS - 18 s, plus about 75 ms of signal travel time) once two readings advance in step with the monotonic clock
(within 1.5 s), and only for dates in 2025..2040. **If you change the leap-second constant or the epoch handling, you
must also check `gps_clock_sync()`.** Outdoor verification of the clock sync is still open.

---

## 8. The `gps` command and logs

`gps` (status: phase, info line, week/TOW, fix) · `gps sats` (per PRN: channel, C/N0, subframes, ephemeris, az/el,
Doppler, residual) · `gps start [rawfile]` · `gps stop` · `gps sim [LAT LON [ALT]]` (simulated satellites, default
Greenwich) · `gps logcheck [file]` (finds spliced lines, to tell file damage from console loss) · `gps replay` (52
only: returns `ENOSYS` on the 1390).

`/mnt/garmin/gpslog.txt` (rotated to `gpslog.old` at 4 MB, flushed every 5 s) has one line per event: `EV`, `BLK`
(block tick, mask, per-channel PRN/ms/code/Doppler/sync/lock/C/N0), `MEAS`, `SF` (PRN, mode, parity mask, subframe id,
TOW, the raw words, the tags), `CH` (every 10 s), plus setup/restart lines. Copy it off the unit in USB drive mode:
`cat` over the USB console loses about 75 % of a large file.

---

## 9. Host tools (`tools/nuvi1390/gpssim`)

```
make -C tools/nuvi1390/gpssim
tools/nuvi1390/gpssim/sim1390 [CAPTURE]
tools/nuvi1390/gpssim/replay1390 gpslog.txt [--since-convention] [--drain-tick] [--warm] [--stale]
```

Both build the real `gps_sta_meas.c` and `gps_nav.c` (and `gps_state.c` for replay) with the host `cc`.

- `sim1390` synthesises `0x1b` blocks and `0x16` subframes from real broadcast ephemerides in a local capture file
  (not in the repo; the 52's binary GPS captures work). Scenarios: exact, 3 m noise, tick wrap with a -25 ppm tick
  clock, late subframe delivery (0.7 s), tag offsets of 0.25 s (must pass) and 0.35 s (must fail), and the old "since"
  convention (must fail). It prints errors only.
- `replay1390` replays a unit's `gpslog.txt` (`SF` and `BLK` lines) and prints statistics only, never coordinates.
  `--since-convention` / `--drain-tick` reproduce the two old mistakes. `--warm` replays cold, captures the state as
  the unit would, checks the file round trip, then replays every session again with it preloaded. `--stale` makes the
  saved ephemerides 5 h old (the result must equal the cold one). It also checks the sign of the Doppler term in the
  offset estimate.
- Reference result on the first outdoor log (603 blocks, 4 satellites with a complete ephemeris): 57 fixes, scatter
  12.5 m rms (27.6 m max) around their mean. `--drain-tick`: about 0.7 km rms. `--since-convention`: no fixes.
- Acquisition (the tracker's search) isn't modelled. The tools test only the decode and fix side.

**When you change `gps_sta_meas.c`, `gps_nav.c` or `gps_state.c`, run `sim1390` and `replay1390 --warm` before
building for the unit.**

---

## 10. Verify on hardware

| Check | How | Expect |
|---|---|---|
| boot | `gps start`, then syslog | `image A alive`, `image B alive ... (GPSCKCR 0x05)` |
| transport | `cat /dev/gps` | `state=1`, `calls` rising, `timeouts` low, `late` ≈ `timeouts` |
| tracker | `gps` | phase RUN, tracker state 2, acquisitions rising |
| signal (outdoors) | `gps sats` | channels in state 9/10, C/N0 30..50, subframes counting |
| fix (outdoors, clear sky) | `gps` | a valid fix with ≥ 4 SVs. Cold: minutes (subframes 1-3 per satellite). Warm: about one subframe (6 s) after tracking. |
| restart path | indoors, repeat `gps stop` / `gps start` | an occasional `coprocessor restart N` line in the log, followed by a normal run |

Indoors the tracker runs and acquires briefly, but subframes and fixes need a sky view.

---

## 11. Known issues and open work

| Issue | Status |
|---|---|
| Cold-start hang of the coprocessor in about 1 of 2..4 starts. | Recovered by the restart logic. Root cause open (DSP queue / timing after START; the 500 ms settle halved it). |
| `GPSIOC_STOP` leaves GPIO 51 high and the RF chip configured. | Open: an RF power-down path (GPIO 51 low, RF chip standby) for real power saving when GPS is off. |
| Warm start (NCO window, sky order, preloaded ephemerides) has only been validated on the host replay. | Outdoor warm-start test open. |
| RPC `0x15` (sky order) is untested on the unit; any failure disables it. | Open |
| GPS → system clock sync isn't verified outdoors. | Open |
| No velocity from Doppler, no persistent almanac aging beyond the 4 h ephemeris limit, no ionosphere (Klobuchar) model. | Solver ideas, shared with the 52 |
| `gps replay` isn't available on the 1390 (`ENOSYS`). | Use `replay1390` on the host. |
| Large logs over the USB console lose data. | Copy them in USB drive mode. |
| Stale comments: the `gps_sta.c` header says "No position fix yet" (the fix path is live). The `sta206x_gps.c` header says image B starts with `GPSCKCR = 0x15` and that the images are cut by `baremetal/ramprog`'s Makefile (the code uses 5 with `0x15` as a fallback, and the images come from `tools/extract_blobs.py`). `gpsboot.c` also describes `0x15` as the working value. | Fix when touching the files. |
