# MT3351 GPS core protocol

Reference for driving the MT3351's on-chip GPS core (an MT3328-class DSP) without MediaTek's navigation
library. The protocol was worked out by observing the stock firmware's UART traffic and behaviour, and confirmed
on hardware. The implementation is `apps/examples/nuvigps`: `gps_proto.c` handles boot, the per-epoch replies and
the restart logic; `gps_nav.c` handles packet parsing, decoding and the solver (shared with the 1390). The kernel side
is a raw byte pipe, `/dev/gps0` (`mt3351_gps.c`, see [nuvi52_drivers.md](nuvi52_drivers.md) section 13).

The core only tracks signals. It outputs raw per-channel measurements and navigation-message subframes, and
expects acquisition commands every epoch. There is no NMEA and no position output.

## Physical interface

| | |
|---|---|
| Enable | GPIO 60, active high. `GPSIOC_POWER 1` pulses it low for 100 ms, then waits 20 ms |
| UART | UART1 at `0x80026000`, clock gate bit 6. RX uses its IRQ (3, *bring-up notes*), with the 1 kHz tick as a safety net |
| UART clock | **58.5 MHz.** 38400 baud: HIGHSPEED 2, DLL `0x7d`, DLM 1. 115200: HIGHSPEED 3, DLL 2, DLM 0, `+0x28 = 0xfd`, `+0x2c = 0x7e` |
| Crystal | 26 MHz TCXO |
| Firmware | 32,764-byte (`0x7ffc`) DSP program, first bytes `fa 3f`. Not in this repository: `tools/extract_blobs.py --device 52` extracts it from the official 4.00 update into `blobs/nuvi52/gps_dsp.bin`, and `gps_dsp.S` links it into the app. `gps_boot()` refuses any other size or header |

## Packet format

```
04 24 | LEN u16 LE | ID u16 LE | payload | CK | 0D 0A
```

- `LEN` = payload length + 9 (the receiver masks it to 14 bits).
- `ID` = `0xFF00 | msg`.
- `CK` = XOR of the LEN, ID and payload bytes.
- Host-to-core payloads are usually lists of u16 LE words. Host-to-core payloads are never scrambled.
- After the clock handshake (boot step 6), core-to-host payloads are scrambled: `plain = rol8(c, 5) ^ 0x59`. The
  header and checksum stay raw.
- The core acks with `FF1D [code, status]`. The ack code does not always equal the command's sub-id.
- u32 fields in core-to-host records are stored as hi16, lo16 (each half little-endian): `u32hl(p) = p[2] | p[3]<<8
  | p[0]<<16 | p[1]<<24`.

**Scrambling of `FF1D` / `FF2F` in the run phase: unresolved.** The bring-up notes say acks and status packets
stay unscrambled. The code's run-phase parser (`gnav_feed()`) unscrambles **every** payload, and `on_pkt()` then acks
`FF2F` with the unscrambled `pl[0]`. The boot-phase parser (`next_plain()` in `gps_proto.c`) never unscrambles, which
is correct for boot. If you touch the run-phase status handling, log the raw `FF2F` bytes first and settle which one
is right.

## Boot sequence (`gps_boot()`)

Each `step()` sends a packet and waits for the given ack code, with a 2 s timeout unless stated otherwise. A missing
ack is logged (`gps: NAME: no ack`). Only the steps marked **fatal** abort the boot.

1. **Reset and query.** `GPSIOC_POWER 1` (reset pulse, UART at 38400). Send msg 8 sub `0x19` (query) and drain for
   100 ms.
2. **TCXO divisors.** Send msg 8 `[14 00 c3 01 a5 02]` (sub `0x14`; `0x1c3` = 26 MHz / 57600, `0x2a5` =
   26 MHz / 38400), wait for ack `0x16`. As a wire packet: `04 24 0f 00 08 ff 14 00 c3 01 a5 02 89 0d 0a`.
   - **If there is no ack** (the core may still be running at 115200 from an earlier session): switch to 115200, send
     msg 5 `[04 00]` three times 20 ms apart, wait 1 s, switch back to 38400 and send the TCXO packet again
     (**fatal** if this retry fails).
   - Then send the TCXO packet once more (ack `0x16`, 500 ms timeout, not fatal).
3. **Chip ID.** Wait up to 3 s for `FF2F` sub `0x10`, reply `1D [10 00]` (`04 24 0b 00 1d ff 10 00 f9 0d 0a`).
4. **Baud change.** Send msg 8 `[15 00 00 00]` (`04 24 0d 00 08 ff 15 00 00 00 ef 0d 0a`), ack `0x17`. Wait 50 ms,
   switch the UART to 115200, send the packet again, ack `0x17` (**fatal**).
5. **DSP program**, sent plaintext:
   - a header packet: msg `0x0b` with the program's first 8 bytes, ack `0x1a` (**fatal**);
   - then the rest in 2000-byte chunks: 16 x msg `0x0c` and a last msg `0x0d` with 756 bytes. Each chunk waits up
     to 3 s for ack `0x14` and is re-sent up to twice on timeout (**fatal** after 3 tries). The core can also answer
     `0x15` ("resend") *(bring-up notes)*. The code does not act on `0x15`; it simply times out and re-sends.
6. **Setup.**
   - The baud packet twice more (ack `0x17`).
   - msg 8 `[16 00 00 00]` (ack `0x18`).
   - Wait up to 3 s for `FF2F` sub 5, reply `1D [05 00]`.
   - Pad setup, msg 8 sub 2: `04 24 15 00 08 ff 02 00 00 0c 22 11 14 41 14 11 44 11 da 0d 0a` (ack 4).
   - RF setup, msg 8 sub 1: `04 24 1d 00 08 ff 01 00 13 34 78 3e c3 20 00 00 ab aa cc cc f0 f0 ff 00 01 00 96 0d 0a`
     (ack 1).
   - Clock packet, msg 8 sub 0, see below (ack 0).
   - msg 8 `[05 00]` = `04 24 0b 00 08 ff 05 00 f9 0d 0a` (ack 3).
7. **Clock handshake.** Wait up to 3 s for `FF2F` sub 8 ("clock OK"), then answer `1D [08 00]` regardless (the
   status packet is sometimes damaged; the code drops the partial receive buffer first). From here on, core-to-host
   payloads are scrambled and epochs start.

The pad and RF words are the init words that this board's configuration produces. They are protocol messages, not
tables copied out of a firmware image (see the provenance comment in `gps_boot()`).

### Clock packet (msg 8 sub 0)

The stock firmware computes this packet from the crystal frequency. **A fixed 26 MHz packet of the kind used on
other boards is wrong here:** with it, epochs come every 1.71 s and the core's UART runs about 8 % slow *(bring-up
notes)*.

The computed packet programs a fractional-N synthesizer:

- VCO = 1,571,328,000 Hz (L1 minus the 4.092 MHz IF)
- `N = floor(VCO / f_tcxo)`
- `F = (VCO - N·f_tcxo) · 2^24 / f_tcxo`
- `C = round(f_tcxo · 5.46e-6) + 2`
- words: `3fef 0040 0000 0040 0000 A B C 9abc def0`, with `A = (N & 0xff) << 8 | (F >> 16) & 0xff` and
  `B = F & 0xffff`

At 26 MHz: N = 60, F = `0x6f8988`, C = `0x90`:

```
04 24 1f 00 08 ff 00 00 ef 3f 40 00 00 00 40 00 00 00 6f 3c 88 89 90 00 bc 9a f0 de f2 0d 0a
```

`gps_proto.c` sends exactly this (precomputed) payload. A different TCXO would need the formula.

## Run phase

### Core to host, once per epoch (1 s)

Packet order within an epoch: `0x28`, one `0x29` per channel, `0x2c`, ..., `0x30`; `0x2a`/`0x2b` when a subframe is
complete.

| msg | Content | Used by the code |
|---|---|---|
| `0x28` | Epoch header (count, time) | clears the per-epoch measurement list |
| `0x29` | One per channel. The code requires >= `0x22` bytes (the bring-up notes give `0x34`/`0x38`; the exact length is not verified). `[0]` channel, `[1]` PRN 1..32, `[2]` C/N0 in dB-Hz, `[0x14]` u32hl Z count (1.5 s units), `[0x18]` u32hl code chips, `[0x1c]` u16 LE chip fraction /65536, `[0x1e]` u32hl signed Doppler x 65536 (presumably Hz) | a channel becomes a measurement only if Z > 1000 and C/N0 >= 20 dB-Hz (`GNAV_MIN_CN0`). Doppler is shown by `gps sats` but not used by the solver |
| `0x2c` | u32hl core tick, +1000 per epoch | counts the epoch; **the host replies to this packet** (`answer_epoch()`) |
| `0x30` | last packet of the epoch (status contents not decoded) | **runs the solver** (`solve()`, then azimuth/elevation) |
| `0x2a` + `0x2b` | Every 6 s per tracked satellite: one navigation subframe. `0x2b` (>= 46 bytes): `[0]` channel, `[3]` PRN, `[4]` subframe ID 1-5, `[6..45]` ten words | `0x2b` only |
| `FF2F` | Status | ack with `1D [sub, 00]` (see the scrambling note above) |

The bring-up notes call `0x2c` "end of epoch" and `0x30` "hardware status". In the code, `0x2c` triggers the reply
and `0x30` (commented "end of epoch") triggers the fix, because all of an epoch's `0x29` records have arrived by then.

All channels share the epoch's receive instant. Transmit time:

```
t_tx = 1.5 · Z + (chips + frac / 65536) / 1.023e6
```

### Host to core, after each `0x2c` (`answer_epoch()`)

| msg | Content |
|---|---|
| `0x00` | Next tick: u32 = tick + 1000, sent as bytes `[b2 b3 b0 b1]` |
| `0x01` | Search header, 16 bytes. `[4..5]` = Doppler half-window in Hz (u16 LE, `SRCH_WIN = 7092`), `[14..15]` = `ff ff`, rest 0 |
| `0x03` | PRN list 0: empty (`00 00 00 00`) |
| `0x03` | PRN list 1: `01 00 20 00` followed by PRNs 1-32 as u16 LE. The core assigns them to channels itself |
| `0x1c` | Empty, ends the block |

**The Doppler window matters.** A zero window searches only about ±190 Hz. MediaTek's cold-start value is 7092:
with it, four satellites lock in about 20 s from a cold start *(bring-up notes)*.

### No-epoch recovery

If no epoch arrives for 5 s, `gps_proto.c` sends a restart sequence, at most 3 times per session:

1. msg 5 `[00 00]` (first restart) or `[01 00]` (later restarts), wait 20 ms;
2. msg 5 `[02 00]`;
3. three raw blocks of 100 zero bytes, 1 ms apart;
4. msg 5 `[03 00]`.

After three failed restarts the service keeps running without epochs. `gps stop` + `gps start` power-cycles the core.

## Navigation data

- **Word packing.** For each 4-byte word in `0x2b`: `v = b0<<24 | b3<<16 | b2<<8 | b1` = `data24 << 8 |
  parity6`, with bits 7..6 zero. Word 1 starts with the TLM preamble `0x8b`.
- **Polarity.** The core has already undone the D30* polarity inversion. Parity is checked against the
  previous word's stored parity bits (D29*, D30*).
- **Acceptance.** Words 2-10 must all pass parity (`(good & 0x3fe) == 0x3fe`). Word 1 may fail, because its
  D29*/D30* belong to the previous subframe, and it carries no orbit data. Accepting a subframe with one bad word let
  a corrupted mean anomaly through, which caused 330 m errors for 30 s.
- **Decoding.** Ephemeris decoding follows IS-GPS-200. The solver is iterative least squares in ECEF, with the
  receiver clock solved in metres. It includes satellite clock, relativistic and TGD corrections, and Earth rotation
  during signal flight. There is no ionosphere or troposphere model. Fixes with RMS > 100 m or an altitude outside
  -1000..20000 m are rejected.
- **Time.** GPS week and TOW from the subframes give the launcher's clock sync (GPS - 18 s leap seconds, see
  [nuvi52.md](nuvi52.md) section 8).

## Tools and testing

- `gps start [rawfile]` writes the raw UART stream to a file for offline replay (`gps replay FILE [speed]`). **Raw logs
  with a fix contain the recording location: never publish them.**
- `gps sim [LAT LON [ALT]]` runs the real solver on a synthetic constellation (default Greenwich, 51.4769 N
  0.0005 W). Use it for screenshots and UI tests.
- `gps sats` lists PRN, channel, C/N0, subframes, ephemeris, az/el, Doppler and residuals.
- `GPSIOC_STATS` (`overruns`) shows lost UART bytes. `gps` prints them. Overruns point to IRQs being held off for > ~1 ms
  (see [nuvi52.md](nuvi52.md) section 11, item 1).
- `baremetal/nuvi52/ramprog/gpsboot.c` is the bare-metal version of the boot sequence (RAM program for
  `nuvimon run`, logs at `0x11100000`).

## Results *(bring-up notes)*

One unit, open sky, cold start (no time, position or almanac provided):
- 4 satellites in about 20 s, first fix in about 50 s, 7-10 satellites tracked.
- Median error about 6 m, 95 % about 15 m.
