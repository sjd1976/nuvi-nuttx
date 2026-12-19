# nüvi 1390 Bluetooth and speaker audio: CSR BlueCore5 + RoadTunes

Audience: developers and coding agents who work on `sta206x_bc5.c`, `sta206x_pcm.c` or `apps/examples/nuvibt`. The code
is the source of truth. *(bring-up notes, not re-verified)* marks facts that come from bring-up measurements rather
than the current code. Hardware overview: [nuvi1390.md](nuvi1390.md).

---

## 0. Hard rules

| Rule | Why | Where it is held |
|---|---|---|
| PS keys go **only** into the RAM store (`stores = 0x0008`). | The RAM store is lost at the next BC5 reset. Persistent stores (`psi`, `psf`, store 0 = "default/all") change the chip for the stock firmware too, and this chip's flash holds a different configuration from the one we load. | `ps_set_ram()`, `ps_load_app()` and `pair_load()` hard-code `0x0008`. The `ps` debug command only issues GETREQ. |
| Never set VM_DISABLE. | It removes the RoadTunes VM app: the unit loses hands-free and its speaker codec path. | No code writes it. |
| Never use BCSP channel 12. | It is the DFU (firmware upgrade) channel. | The driver sends only on 0 (ack), 1 (link), 2 (BCCMD) and 13 (VM). `/dev/btvm` reaches channel 13 only. |
| Never send VM op `0x26` without its payload. | A bare `0x26` makes the RoadTunes app stop answering every VM message until the next BC5 reset. BCSP keeps acking, so the link looks fine. | **Not filtered.** `bt raw 26` and `/dev/btvm` pass it through. Recovery: reboot (the setup pulses the BC5 reset). |
| Never log or publish link keys, Bluetooth device addresses, phone names or numbers. | Privacy, and the keys pair with a real phone. | The pair-range PS values print as `(value hidden)`. `.bt_pair.bin` is mode 0600 and its buffers are zeroed. `btlog.txt` contains the phone's name and caller numbers: keep it private. |

---

## 1. Hardware

| Item | Value |
|---|---|
| Chip | CSR BlueCore5-Multimedia (BUILDID `0x1522`, CHIPVER `0x0005`, CHIPREV `0x00e7`) *(bring-up notes, not re-verified)* |
| Firmware | the chip's own flash: CSR stack plus Garmin's "RoadTunes" VM app (HFP/HSP, CVC echo cancellation and noise suppression, audio routing, phonebook). The host runs no Bluetooth stack. |
| Host link | UART3 `0x101fe000` (PL011, `UARTCLK` 48 MHz): IBRD 26, FBRD 3 = 115200 baud, `LCRH 0x76` = 8 data bits, even parity, 1 stop bit, FIFOs on; `CR 0x301`. No flow control. The loader leaves the UART at 38400 8N1 *(bring-up notes)*. |
| Reset | GPIO 53 = bank `0x101e5000` bit 21. **High = held in reset**: `+0x14` DIRS, `+0x04` DATS (hold), `+0x08` DATC (release). |
| Audio | MSP0 `0x101f9000` (I2S master) → BC5 digital audio input → BC5 codec → amplifier (GPIO 58 = bank `0x101e5000` bit 26, high = on) → speaker. The BC5 is the only codec on this board: I2C `0x46` doesn't answer. |
| Mic | on the BC5's own analog input. The host never sees mic samples. In a call, audio is SCO ↔ BC5 codec with CVC inside the chip. |
| IRQ | UART3 is VIC line 30, but the driver polls (1 ms). |

The BC5 needs about 1.4 s after reset release before it answers BCSP SYNC *(bring-up notes)*.

---

## 2. Source map

| File | Role |
|---|---|
| `nuttx/arch/arm/src/sta206x/sta206x_bc5.c`, `.h` | BCSP link, BCCMD, PS keys, bring-up, pairing persistence, `/dev/bc5`, `/dev/btvm` |
| `nuttx/arch/arm/src/sta206x/sta206x_pcm.c` | `/dev/audio0`: MSP0 + DMA, amplifier, VM route/volume messages, `PCMIOC_CALL` |
| `nuttx/arch/arm/src/sta206x/Make.defs` | embeds `blobs/nuvi1390/bc5ps.bin` when it exists (`STA206X_BC5_PSFILE`). Without it the build still works, with a warning. |
| `apps/examples/nuvibt/bt_vm.h`, `bt_vm.c` | VM ops/events, the `btvm` service task (state, event ring, log, pairing replies, call audio, mic, pair save) |
| `apps/examples/nuvibt/bt_main.c` | the `bt` NSH command |
| `apps/examples/nuvihome/phone.c` | the launcher's Phone screen (keypad, Call / Answer / Reject / End / Mute) |
| `baremetal/nuvi1390/ramprog/btbcsp.c` | bare-metal BCSP link test with read-only BCCMD (for `nuvimon run`) |
| `tools/extract_blobs.py --device 1390` | extracts the RoadTunes PS key set from the user's own 6.30 GCD into `blobs/nuvi1390/bc5ps.bin` |

---

## 3. BCSP transport (`sta206x_bc5.c`)

A kernel thread `bc5` (priority 120) owns the UART. It polls every 1 ms, decodes SLIP and acks the chip's reliable
packets.

- SLIP: frames are delimited by `0xc0`. Escapes: `0xc0` → `db dc`, `0xdb` → `db dd`.
- Header (4 bytes): `h0 = [rel:1][crc:1][ack:3][seq:3]` (bit 7 = reliable, bits 5:3 = our ack, bits 2:0 = seq),
  `h1 = chan | (len & 15) << 4`, `h2 = len >> 4`, `h3 = ~(h0 + h1 + h2)`. The driver sends no CRC.
- Channels used: 0 = acknowledgement-only packets, 1 = link establishment (unreliable), 2 = BCCMD (reliable),
  13 = RoadTunes VM (reliable). The driver counts packets per channel. It keeps the last few packets on any other
  channel for diagnostics (an HCI event on channel 5 would mean the chip expects a host stack).
- Link establishment: the standard BCSP SYNC / SYNC-RESP / CONF / CONF-RESP byte patterns on channel 1, resent every
  250 ms until the link is up (`link=2`). A SYNC from the chip while the link is up means the chip restarted:
  `link_reset()` re-syncs and the sequence numbers restart.
- Reliable sends are **stop-and-wait**: one packet in flight, retransmitted every 250 ms, at most 8 tries, then
  `link_reset()`.

### 3.1 BCCMD (`sta206x_bc5_bccmd()`)

Payload: `{type, len_words, seq, varid, status, data...}` as little-endian words, padded to at least 4 data words.
Type 0 = GETREQ, 1 = GETRESP, 2 = SETREQ. The call is synchronous: it waits for a GETRESP with the same sequence
number for up to 1 s. Replies go into a 256-byte buffer. A reply longer than the caller's buffer returns
`-EMSGSIZE` (it is never silently truncated).

| varid | Name | Use |
|---|---|---|
| `0x7003` | PS | SETREQ `{key, len, stores = 0x0008, words...}` to load keys; GETREQ for the read-only `ps` debug command and for `pairsave` |
| `0x3006` | PSSIZE | `pairsave`: does a key exist in store 8, and how long is it |
| `0x4002` | WARM_RESET | applies the RAM-store keys. There is no reply: the chip restarts and has to be re-synced from our side. |

### 3.2 Bring-up thread (`bc5setup`, phases in `/dev/bc5`)

| Phase | Step |
|---|---|
| 0 | GPIO 53 reset pulse, UART3 setup, release from reset |
| 1 | wait up to 5 s for the BCSP link |
| 2 | wait 1.5 s. Write 5 bootstrap keys to the RAM store: `0x01d9`, `0x01db`, `0x01e8`, `0x01e9`, `0x01ab` (digital audio over I2S, and the mapping of SCO audio onto the PCM/I2S port). Then `ps_load_app()` loads the RoadTunes key set and `pair_load()` the saved pairing. |
| 3 | BCCMD WARM_RESET. After 300 ms, `link_reset()` if the link counter hasn't moved. Wait up to 5 s for the link to come back. |
| 4 | wait 3 s (the VM app answers with status 8 when it is addressed too early *(bring-up notes)*). VM power-on `{4, 0x0201, 0x00, 0}`, reply `0x100`. Then op `0x02 {0xe000}` → `0x102` and op `0x04 {0x2005}` → `0x104` (local mode masks as the stock software sends them; failures are counted, not fatal). |
| 5 | ready |

The whole sequence takes about 6 s after boot. Any failure leaves `phase` at the failing step and sets `err`. The
`bt` service checks `/dev/bc5` before it sends anything.

### 3.3 The RoadTunes PS key set

- `blobs/nuvi1390/bc5ps.bin` is a sequence of records `{u16 key, u16 nwords, u16 words[nwords]}` (little-endian, at
  most 72 words each). A record with key 0 or length 0 ends the list. `extract_blobs.py --device 1390` writes it from
  the stock 6.30 firmware. The set is specific to the 1390 (480×272 nüvi 13xx); the 12xx and 14xx models use other
  sets. **The values are Garmin's data: never commit them or copy them into source or docs.**
- Contents (IDs only): RoadTunes USR keys, starting at `0x028a` (static configuration such as the device name and
  the legacy PIN in USR22 `0x02a0`, CVC tuning in USR10 `0x0294`), plus the codec/CVC DSP keys.
- Without `bc5ps.bin` the chip runs its factory configuration: the VM app still answers, but the name, PIN and
  pairing don't work as RoadTunes expects.
- `/dev/bc5` reports `app ps: OK/N`. Fewer OK than N means some keys were refused (see the syslog `bc5: ps KEY`).

---

## 4. RoadTunes VM protocol (BCSP channel 13)

A message is a little-endian `uint16` array: `{len_words, 0x0201, id, nbytes, payload...}`. `len_words` counts the
whole message and `nbytes` the payload in bytes.

- host → chip: `id` = op `0x00..0x3f`
- chip → host, reply: `id = 0x100 | op`, `payload[0]` = status (0 = OK). Exception: route op `0x34` replies `0x12d`.
- chip → host, event: `id = 0x2xx` (unsolicited)

Tags: **[L]** = verified live on the unit, **[V]** = format as the stock navigator uses it, **[I]** = meaning inferred
and not yet confirmed live.

### 4.1 Ops

| Op | Payload | Meaning | Used by |
|---|---|---|---|
| `0x00` | `{}` | VM power on, reply `0x100` [L] | bring-up, `bt on` |
| `0x01` | `{}` | VM power off, reply `0x101` [V] | `bt off` |
| `0x02` | `{0xe000}` | local mode mask [V] | bring-up |
| `0x04` | `{0x2005}` | local mode mask, stored by the app in USR5 `0x028f` [V] | bring-up |
| `0x09` | `{1 << slot}` | connect a paired slot [V, I] | not used |
| `0x0c` | `{slot+1, 1 << profile}` | disconnect a profile [V, I] | not used |
| `0x0d` | `{dev, 0, number as 1 ASCII char per word, padded to 32 words}` | dial [V] | `bt dial`, Phone screen |
| `0x0e` | `{dev}` | end the active call [V]. Does nothing while ringing [L]. | `bt end` (sends reject while ringing) |
| `0x0f` | `{dev}` | **answer** an incoming call [V] | `bt answer` |
| `0x10` | `{dev}` | **reject / ignore** an incoming call [V]; live: ends the call | `bt reject` |
| `0x11` | `{dev, char}` | DTMF [I] | not used |
| `0x16` | `{1, level 0..15}` | speaker volume, reply `0x116` [L] | `sta206x_pcm.c`, `bt vol` |
| `0x17` | `{dev, n}` | three-way calling (hold/release, CHLD) [I] | not used |
| `0x18` | `{0}` mic on, `{1}` mute [V] | refused with status 7 while ringing [L] | service (`mic_sync`), `bt mute` |
| `0x19` | `{dev, on}` | voice dial [V] | not used |
| `0x1a`, `0x1b`, `0x1c`, `0x20` | | phonebook / call lists *(bring-up notes)* | not implemented |
| `0x24` | `{dev, flags, 1}` | accept an authentication request [V] | service, on `0x21b` |
| `0x26` | `{0x000a, 0, class mask}` | inquiry *(bring-up notes)*. **Never send it bare** (hard rule). | not used |
| `0x28` | `{dev, 1, 4, '1', '2', '3', '4', 0}` | legacy PIN reply, one char per word [V] | service, on `0x21d` |
| `0x34` | `{mode, rate_hz, rate_hz}` | audio route, reply `0x12d` [L]: mode 5 = host I2S → speaker (media), mode 0 = call (SCO ↔ codec + CVC) | `sta206x_pcm.c` |

**Answer and reject:** `0x0f` answers and `0x10` rejects. Older notes and the name table in `bt_vm.c` (`g_names`,
used only for log labels) still show them swapped. The `BTOP_*` defines, the functions and this table are correct.

### 4.2 Events

| Id | Payload | Meaning | Service reaction |
|---|---|---|---|
| `0x203` | `{dev, state, profile mask}` | connection state: **0 connected**, 1 connecting, 2 failed, **3 disconnected** | state 0 sets the profile bits, 2/3 clear them. Schedules a pair save in 5 s. |
| `0x204` | | ring (incoming call) | `call` = ringing |
| `0x205` | `{dev, state}` | call state: 0 idle, 1 incoming, 2/3 outgoing [I], 4 active [L], 5 waiting, 7 held [I] | `call` summary: 0 → idle, 1 → ringing, 2/3 → dialing, else in call. The stock navigator routes call audio for every state except 0. |
| `0x206` | `{?, ?, number, 1 char per word, ≤ 31}` | caller id | `number` |
| `0x207` | same | number of the current or dialled call [I] | `number` |
| `0x209` | `{2, 1}` / `{2, 0x0d}` | SCO up after a call became active / down after hang-up [I] | `sco` |
| `0x21b` | `{dev, flags}` | authentication request | reply op `0x24 {dev, flags, 1}`; pair save in 8 s |
| `0x21d` | `{dev, name...}` | PIN request | reply op `0x28` with PIN 1234; pair save in 8 s |
| `0x220`..`0x222` | | phone status (these only arrive over a live HFP link) | `phone_ms`; on the first one after boot, a pair save in 5 s |
| `0x216`, `0x217` | | audio related [I] | logged only |
| `0x20a`, `0x20b`, `0x21c`, `0x21e`, `0x21f`, `0x224`, `0x227` | | unknown (`0x20b` likely phonebook) | logged only |

`bt_connected()` is true when any profile bit is set or a phone status event arrived within the last 90 s.

---

## 5. Kernel and user interfaces

### 5.1 `/dev/bc5`

- read: `phase= err= link= links= rx= bad= retx= vm_n= vmq_drop=`, then `app ps: OK/N in RAM store, active op02 R
  op04 R` (R = reply status), `pairing: boot load RET (N keys), last save RET (N keys)`, the last `ps` debug line,
  `chan rx:` packet counts per channel, and the last packets seen on unexpected channels.
- write `pairsave`: save the pairing now (§7).
- write `ps KEY [N [STORES]]`: read-only GETREQ of a PS key to the syslog (debug). Values in the pairing range print as
  `(value hidden)` when they differ from the template.

### 5.2 `/dev/btvm`

- write: exactly one VM message `{len_words, 0x0201, op, nbytes, payload...}`. The driver checks the frame
  (length/word consistency) and sends it reliably on channel 13. Only channel 13 is reachable: no BCCMD, no PS
  writes, no channel 12. **Op `0x26` isn't filtered.**
- read: one received message (reply or event), from a 16-entry queue (128 bytes each, the oldest dropped and counted
  in `vmq_drop`). Blocks up to 1 s, then `-EAGAIN` (at once with `O_NONBLOCK`). **Single reader**: the `btvm` service.
- In-kernel callers (`sta206x_pcm.c`) use `sta206x_bc5_vm(msg, len, want_id)`. It sends and waits up to 1.5 s for the
  wanted reply id. Every received VM message, including that reply, is also queued for `/dev/btvm`. VM senders are
  serialised by `reqlock`, so only one request is in flight.

### 5.3 `/dev/audio0` (`sta206x_pcm.c`)

| ioctl | Value | Meaning |
|---|---|---|
| `PCMIOC_SETRATE` | `_AUDIOIOC(0x70)` | 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025 or 8000 Hz (default 16000) |
| `PCMIOC_SETVOL` | `_AUDIOIOC(0x71)` | 0..100 (default 50) → VM op `0x16 {1, (vol × 15 + 50) / 100}` |
| `PCMIOC_DRAIN` | `_AUDIOIOC(0x72)` | wait until everything queued has played |
| `PCMIOC_CALL` | `_AUDIOIOC(0x73)` | 1 = call mode (route `0x34` mode 0), 0 = back to media (mode 5) |

- `write()`: 16-bit mono little-endian samples. Each sample is duplicated into L and R of one 32-bit I2S word.
- Power-up on the first write: amplifier on, MSP0 + DMA started, VM route `0x34 {5, rate, rate}` and the volume.
  A 10 ms work item zeroes what the DMA has played, so an underrun plays silence. After 1.5 s without data the
  path powers down (amplifier off).
- **In a call, writes are dropped** (the codec belongs to SCO). The app refuses mode 5 with status `0x16` while SCO
  is still up. `PCMIOC_CALL 0` therefore marks the route bad and retries.
- MSP0 setup: `GCR = 0`, `TCF = 0xa007`, `SRG = 0x001f3c00 | (div - 1)` with `div = 48 MHz / (32 × rate)`,
  `GCR = 0x7e00`, then `| 0x10000` (sample-rate generator), `DMACR = 2`, then `| 0x00100100` (TX and frame
  generator on). DMA0 channel 0: `CTL = 0x05489000 | n`, `CFG = 11 << 6 | 1 << 11 | E` (memory → peripheral,
  request 11), circular LLI chain over 4 × 1024 words at `0x03c00000`.

### 5.4 The `btvm` service (`bt_vm.c`)

- `bt_service_start()` is idempotent. It creates the task `btvm` (priority 100, 6 KB stack), which opens
  `/dev/btvm` and is its only reader.
- **Who starts it:** only the launcher's Phone screen (`phone_build()`) and the `bt` command. Nothing starts it at
  boot. Until it runs, nobody answers pairing prompts, routes call audio, turns the mic on or saves the pairing.
  The kernel still loads the saved pairing at boot, so a known phone can connect.
- It keeps `struct bt_state_s` (see `bt_vm.h`) and an event ring of 32 messages for `bt mon`, and appends every
  message to `/mnt/garmin/btlog.txt`. The log rotates at 1 MB and the file is closed every 5 s, so USB drive mode
  stays possible.
- In each loop it handles pairing replies, `call_audio_sync()`, `mic_sync()` and `pair_save_sync()`.

### 5.5 `bt` command (`bt_main.c`)

`bt [status]` · `bt mon [secs]` (print events) · `bt raw OP [W..]` (hex words; **dangerous**, see op `0x26`) ·
`bt on` / `bt off` · `bt dial N` · `bt answer` · `bt reject` · `bt end` · `bt mute on|off` · `bt vol 0..15` ·
`bt audio on|off` (force `PCMIOC_CALL`) · `bt pairsave`.

---

## 6. Hands-free call flow

Incoming call:

1. `0x204` ring, `0x205 {dev, 1}`, and `0x206` caller id. The service sets `call = 1` and stores the number. The
   Phone screen shows Answer / Reject.
2. Answer: op `0x0f {dev}`. Reject: op `0x10 {dev}`. (`bt end` while ringing also sends reject, because `0x0e` does
   nothing then.)
3. `0x205` moves to state 4 (active). Because `call != 0`, `call_audio_sync()` calls `PCMIOC_CALL 1`: route
   `0x34 {0, rate, rate}` (SCO ↔ codec with CVC). Media writes are now dropped.
4. With state 4 and call audio on, `mic_sync()` sends `0x18 {0}` (mic on) once per call. The mic op is refused with
   status 7 while ringing, which is why it waits for state 4.
5. `0x209 {2, 1}`: SCO up.
6. Hang-up from either side: op `0x0e {dev}`, then `0x205 {dev, 0}` and `0x209 {2, 0x0d}`. `call_audio_sync()` calls
   `PCMIOC_CALL 0`. While SCO is still up the app refuses mode 5 (status `0x16`), so the service retries once a
   second, up to 20 times.

Outgoing call: op `0x0d {dev, 0, digits...}` → `0x205` states 2/3 → 4. From there it continues as above. **Dial-out
is implemented but not verified on the unit.**

Volume: `0x16 {1, 0..15}` acts on the call and on media alike.

---

## 7. Pairing and persistence

- The RoadTunes app uses legacy PIN pairing (no Secure Simple Pairing). The PIN is 1234 and comes from USR22
  `0x02a0` in the PS set. The Phone screen tells the user to look for "RoadTunes" and enter 1234.
- Pairing flow: the phone starts pairing → `0x21b` (service replies `0x24 {dev, flags, 1}`) and/or `0x21d` (service
  replies `0x28` with the PIN) → `0x203 {dev, 0, profiles}`.
- Because all our keys live in the RAM store, the app writes the new paired-device list and link keys into the RAM
  store too. A BC5 reset (every boot) would forget the phone.
- `pairsave` (kernel, triggered by the service, or `bt pairsave` / `echo pairsave > /dev/bc5`): for every key in
  `0x02a1..0x02bb` (USR23..USR49) except `0x028f`, it reads PSSIZE and the value from store 8 and compares it with the
  template from `bc5ps.bin`. Keys that differ are written to `/mnt/garmin/.bt_pair.bin` (mode 0600, at most 1536
  bytes, only when the content changed). Keys `0x028a..0x02a0` are static configuration and never saved.
- The service schedules a save 5 s after `0x203`, 8 s after `0x21b`/`0x21d`, and 5 s after the first phone status
  after boot. A failed save is retried after 30 s.
- `pair_load()` (bring-up phase 2) writes the file's records into store 8 **before** the warm reset, so the app
  starts with the known phone.
- `/dev/bc5` shows the result codes and key counts of the boot load and the last save (`pairing:` line).
- **`.bt_pair.bin` holds link keys. Never copy it off the unit casually, never log it, never commit it.** Delete it
  to forget the phone (the phone must forget the unit as well).

---

## 8. Verify on hardware

| Check | How | Expect |
|---|---|---|
| link and PS | `cat /dev/bc5` about 10 s after boot | `phase=5 err=0 link=2`, `app ps: N/N in RAM store, active op02 0 op04 0` |
| VM alive | `bt on` | reply `0x100` status 0 |
| speaker | play a tone through `/dev/audio0` (16 kHz mono) | audible, amplifier off again 1.5 s after the end |
| pairing | open the Phone screen, pair from the phone with PIN 1234 | `0x21d` → `0x28`, `0x203` state 0, then the `pairing:` line shows a save with keys > 0 within about 10 s |
| persistence | `reboot 9`, open the Phone screen | the phone reconnects without pairing again |
| call | call the unit, Answer on the screen | `0x205` 1 → 4, SCO up, two-way audio, then hang-up and media audio restored |

---

## 9. Known issues and open work

| Issue | Status |
|---|---|
| The service isn't started at boot (only by the Phone screen or `bt`). | Start it from the launcher's init so pairing replies, call routing and pair saves always work. |
| Dial-out (`0x0d`) has never been tested on the unit. | Open |
| Phonebook / call lists (`0x1a`, `0x1b`, `0x1c`, `0x20`, event `0x20b`) aren't implemented. | Open |
| No auto-reconnect from the host side (ops `0x06` / `0x09`). The app's own reconnect behaviour after boot hasn't been characterised. | Open |
| Events `0x216` / `0x217` (audio related) aren't handled. | Open |
| VM reply race: the driver keeps only the last channel-13 message (`vm_msg`), and `sta206x_bc5_vm()` checks it every 10 ms. If an event arrives right after the wanted reply, the reply is overwritten and the call times out (the reply still reaches `/dev/btvm`). | Hardening open: match replies on receive |
| `send_rel()` doesn't abort when the chip restarts mid-retransmit: it retries for up to 2 s before the link reset. | Hardening open |
| UART3 RX is polled every 1 ms with a 16-byte FIFO. At 115200 baud the FIFO fills in about 1.4 ms, so a long IRQ-off section (for example a moviNAND read burst) can overrun it. BCSP retransmits reliable packets; unreliable ones are lost (counted as `bad`). | Move RX to the UART3 IRQ (line 30) |
| `/dev/btvm` doesn't filter op `0x26`. | Filter it, or check its payload length |
| `g_names` in `bt_vm.c` labels `0x0f` as `call_reject` and `0x10` as `call_answer` (swapped): logs and `bt mon` show the wrong names. | Fix the table |
| Several comments in `bt_vm.h`, `bt_vm.c` and `sta206x_bc5.c` point to files that aren't in this tree (`tools/mkbtps1390.py`, `baremetal/ramprog/bttone2.c`, notes documents that are not part of the repo). | Cosmetic. `tools/extract_blobs.py` produces `bc5ps.bin`. |
