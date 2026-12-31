# Flashing and updates

This page describes the 52 and 1390. The nüvi 200 has its own tools (`tools/nuvi350/flash_200.py`, `nuvupdate200.py`), NAND
layout and steps: [nuvi350_200.md](nuvi350_200.md) section 4. The nüvi 350 has its own as well: section 5 there. The safety
rules in section 1 apply to both.

There are two ways to put a new region 0x0e image (monitor + NuttX) on a unit:

| Path | Tool | When | Risk |
|---|---|---|---|
| Preboot loader (`091e:0003`, corner-hold) | `tools/nuvi52/flash_52.py`, `tools/nuvi1390/flash_1390.py` | first install over stock firmware, restore stock, recovery from an unbootable region 0x0e | the loader erases the whole region first; it does **not** protect the boot block, only our whitelist does |
| In-OS self-update (`/dev/fwupdate`) | 52: `tools/nuvi52/nuvi.py stage/fwu` or the launcher; 1390: `tools/nuvi1390/nuvupdate1390.py` or the launcher | every later update | the driver checks the whole file before writing; a failed write leaves the region unbootable, which the loader detects (recovery = the preboot path) |

Read [recovery.md](recovery.md) before the first preboot flash.

## 1. Safety rules

| Rule | Reason |
|---|---|
| Preboot flashing: only region `0x0e`. Never `0x05`, `0x0c`, `0x4a`, `0x4b` | `0x05`/`0x0c` are the boot block and the corner-hold recovery loader, `0x4a`/`0x4b` boot-block staging. The loader accepts erases of them; losing them bricks the unit beyond USB recovery. Both flashers hard-refuse anything but `0x0e` (`ALLOWED_REGIONS`, `FORBIDDEN_REGIONS`). |
| Dry run first, always | the default mode builds and logs the full packet sequence without opening USB |
| A preboot flash needs explicit approval of that exact image (sha256), pinned with `--expect-sha256` | the flasher then refuses any other file; the live mode also requires the phrase `write region 0x0e` |
| Never mix models | both loaders are `091e:0003`. The image pre-flight checks the HWID inside the image (1613 / 972). Both flashers also ask the connected loader for its product ID (Product Request) and refuse before erasing if it is not the expected unit (1613 / 972). |
| 52 eMMC: writes only to sectors >= 118784 (GARMIN) and to the region 0x0e window 13824..118775 during an update; never sector 118776; never CMD24/25 elsewhere | below 13824 are the boot block, X-Loader and recovery loader; 118776 is a metadata/signature block that survives every flash. Enforced in `mt3351_emmc.c` (`g_fwu_window`, `GARMIN_FIRST`). |
| 52: `nuvimon` refuses peeks in `0x20000000..0x7fffffff` (override `--force`) | a read there hangs the bus with no data abort |
| 1390: never `nuvimon reboot` / monitor `R` (SP805 reset) after NuttX has run | the loader then takes its sleep path and the unit stays dark until the power key. Use NSH `reboot 9` (boot the installed image) or `reboot` (warm restart into m5). |
| 1390: the PMIC (I2C `0x48`) registers `0x0b`, `0x0d..0x15`, `0x18`, `0x19`, `0x1b` are never written | power-path/charger/regulator configuration; the PMIC driver returns `-EPERM` for them |
| 1390 BC5: PS keys only to the RAM store; never persistent PS (store 0), never `VM_DISABLE`, never BCSP channel 12 | the chip's own flash holds Garmin's configuration; `/dev/btvm` only reaches channel 13 by design |
| Back up the GARMIN drive before replacing the stock navigator | [recovery.md](recovery.md) |
| In-OS updates: check mode first, then test mode for a new image type, then install with `--expect-sha256`; report what was installed (version + sha256) | each step exercises more of the path without touching the bootable copy |

## 2. Preboot loader protocol (both units)

Garmin USB packets: 12-byte header `<u8 type, 3 pad, u16 id, 2 pad, u32 size>` + payload; application layer type
20; vendor interface 0 with bulk OUT `0x01`, interrupt IN `0x82`, bulk IN `0x83`. A session starts with
`Start Session` (type 0, id 5).

| Packet (type 20) | Payload | Reply |
|---|---|---|
| `0x4b` begin | u8 region | always a status packet `0x4a` (u16) **after erasing the whole region** (~10 s on the 52); status 1 = region refused by the loader |
| `0x24` data | u32 offset + bytes (even length) | nothing on success, status `0x4a` on error |
| `0x2d` end/flush | none | nothing |
| `0xfe` Product Request | none | `0xff` Product Data (u16 product id, u16 software version), `0xfd` |
| Command (id 10), u16 `8` | | power off |

Status codes: 0 OK, 2 erase size mismatch, 3 short write, `0x0b` unknown region / out of bounds. There are no ACKs
for data, so the flashers send a Product Request every `--sync-every` (16) data packets: the loader handles packets
in order, so its `0xff` reply proves everything before it was processed without an error status. The first `0x4b`
stops the loader's countdown for the rest of the session. Partial updates are impossible (begin always erases).
The loader does not reboot after `0x2d`; `--power-off` sends Command 8. Details per unit: [nuvi52.md](nuvi52.md),
[nuvi1390.md](nuvi1390.md).

## 3. The flashers

`tools/nuvi52/flash_52.py` and `tools/nuvi1390/flash_1390.py` have the same CLI:

```text
flash_XX.py {negative,refused,full} [IMAGE] [--region 0x0e] [--chunk 0x100] [--expect-sha256 SHA]
            [--live] [--confirm PHRASE] [--power-off] [--wait 300] [--raw] [--sync-every 16] [--out DIR]
```

| Mode | Sends | Expected | Confirm phrase |
|---|---|---|---|
| `negative` | one `0x24` with no region selected, offset `0xfffffff0` | status `0x0b`, nothing written | `negative test` |
| `refused` | one `0x4b` for region `0x5f`, which the loader refuses | status 1, no erase | `refused test` |
| `full` | `0x4b 0x0e`, all data in `--chunk`-byte packets, `0x2d` | all syncs OK | `write region 0x0e` |

Image pre-flight (`full`, before any USB access): region in the whitelist, even length, optional sha256 match, and
the unit's structural header:

| | `flash_52.py` | `flash_1390.py` |
|---|---|---|
| header | `[+4]` -> `0xA55A`, `[+0x10]` = L with `"LEND"` at L, `[+8]` -> `0x064d` (base `0x10032000`) | `[+0]` = `0xea000002`; `[+4]`/`[+8]`/`[+0xc]` -> `0xA55A` / `0x03cc` / `0x0276`, link base derived by trying `0x60000` and other 64 KB bases |
| connected-unit check | none | Product Request before the erase; refuses unless product id = 972 |

Without `--live` the tool runs the whole sequence against a dry transport and prints the packet count. With
`--live` it waits up to `--wait` seconds for `091e:0003` (start it first, then do the corner-hold), detaches a
kernel driver, and logs every packet. Known image hashes (`KNOWN_IMAGES`) are named in the log. Logs go to
`captures/flash_<mode>_<live|dry>_<timestamp>.log`.

**`captures/` must exist** (`mkdir -p captures`): the tools write their log in a `finally` block without creating
the directory, so on a fresh checkout even a successful flash ends with a traceback and exit status 1.

```bash
mkdir -p captures
sha256sum IMAGE.bin
python3 tools/nuvi1390/flash_1390.py full IMAGE.bin --expect-sha256 SHA                 # dry run
python3 tools/nuvi1390/flash_1390.py full IMAGE.bin --expect-sha256 SHA \
        --live --confirm "write region 0x0e" --power-off                                 # then corner-hold
```

Full flash time with 256-byte packets: about 2.5 min for 10 MB on the 52 (from the unit notes; not re-measured).

`tools/nuvi52/probe_loader.py [--wait 120] [--out DIR] [--no-inventory]` sends only read-only queries (Start
Session, Product Request, software inventory command `0x97`) and logs raw replies. The Start Session reply contains
the unit ID: keep that log private.

## 4. The `.nvu` update file (`tools/mkupdate.py`)

Little-endian, CRC32 = zlib/IEEE (`struct nvu_header_s` in each board's `include/board.h`):

| Offset | Field |
|---|---|
| 0 | `"NUVIUPD1"` |
| 8 | u32 header size = 64 |
| 12 | u32 HWID (1613 or 972) |
| 16 | u32 payload size |
| 20 | u32 payload CRC32 |
| 24 | version[32], NUL-padded |
| 56 | u32 flags = 0 |
| 60 | u32 header CRC32 over bytes 0..59 |
| 64 | region 0x0e image |

Commands: [building.md](building.md) section 4. `--test-corrupt` produces damaged variants to prove that the unit
rejects them in check mode.

## 5. `/dev/fwupdate` (both units)

Implemented in `mt3351_emmc.c` (`CONFIG_MT3351_FWUPDATE`) and `sta206x_mnand.c` (`CONFIG_STA206X_FWUPDATE`).

1. **Load**: `FWUIOC_RESET`, then `write()` the file into the RAM buffer (52 9 MB at `0x11200000`, 1390 4 MB at
   `0x03800000`). 1390 only: `FWUIOC_LOADRAM` takes a file the host already put at `0x03800000` through the m5 `L`
   command (length from its header).
2. **Check** (`FWUIOC_CHECK`): magic, header size, header CRC, HWID, payload size = file size - 64, image fits the
   region (and the test area), payload CRC, and the loader's structural boot check for that unit. Failures set
   `state=bad: ...` and nothing can be installed.
3. **Install** (`FWUIOC_INSTALL`, `FWU_REAL` or `FWU_TEST`), under the driver lock, write window open only now:
   - `FWU_TEST` first verifies that the test area is erased (`0xff`) or already identical, else `-EEXIST`.
   - if sector 0 differs, write an invalid sector 0 (52: all `0xff`; 1390: entry branch kept, all three pointers
     aimed at an `0xffff` halfword) so the loader refuses the region cleanly if power fails now;
   - write sectors 1..n-1, skipping sectors that already hold the right data; every write is read back;
   - write sector 0 last;
   - read the whole image back and compare.
4. The status line (`cat /dev/fwupdate`) reports progress and `bootable=0|1`.

| | nüvi 52 | nüvi 1390 |
|---|---|---|
| region 0x0e sectors | 13824..118775 | `0x2600..0xa5ff` |
| `FWU_TEST` target | 96000.. (unused part of the region) | `0x8e00..` (last 3 MB) |
| max file | 9 MB buffer (the test area limits the image to ~22 MB anyway) | 3 MB (test area) |

## 6. nüvi 1390: `tools/nuvi1390/nuvupdate1390.py`

No loader, no corner-hold: the tool drives the running unit over USB.

```bash
python3 tools/nuvi1390/nuvupdate1390.py FILE.nvu                                  # check: nothing written
python3 tools/nuvi1390/nuvupdate1390.py FILE.nvu --test --confirm write           # FWU_TEST copy at 0x8e00..
python3 tools/nuvi1390/nuvupdate1390.py FILE.nvu --install --expect-sha256 SHA --confirm write --reboot
```

| Option | Meaning |
|---|---|
| `--test` / `--install` | `FWU_TEST` / `FWU_REAL` (mutually exclusive); default is check only |
| `--confirm write` | required for `--test` and `--install` |
| `--expect-sha256 SHA` | required for `--install`: sha256 of the **image inside** the `.nvu` (the same value `mkboot1390.py` and `flash_1390.py` print for the `.bin`) |
| `--nuttx BIN` | run this NuttX as the installer instead of the payload inside the new image |
| `--no-host-check` | check mode only: send even an invalid file, to test the unit's own checks |
| `--reboot` | after a good install: NSH `reboot 9` -> the new image boots from flash (~5 s) |

What it does: validates the file with `mkupdate.info`; gets the unit into m5 (if NuttX runs, it sends NSH `reboot`
= warm restart into the monitor; mode detection: m5 sends heartbeats, NuttX sends `'o'` packets); streams the
`.nvu` to `0x03800000` and the installer NuttX (by default the `NXPL` payload of the new image) to `0x01000000`
with `L` + CRC check; starts it with `X`; waits for NSH (`echo NUVUPD_UP`); runs `home fwu check|test|install ram`
and parses `fwu: ... -> 0`. Timeouts: 30 s for check, 600 s otherwise. If an install fails with `bootable=0`, the
unit must be recovered with corner-hold + `flash_1390.py` (or the install re-run while it is still up).

Why `reboot 9` and not a reset: an SP805 reset after NuttX ran ends in the loader's sleep path. `reboot 9`
(`board_reset(9)` in `nuvi1390_appinit.c`) reads region 0x0e back from the moviNAND, checks it and jumps to it the
way the loader does. Without `--reboot` the unit keeps running the installer NuttX from RAM.

On-device alternative: copy `nuvi1390_update.nvu` to the GARMIN drive (USB drive mode), then Settings -> Storage ->
Update. Its automatic "Restart" is the warm restart into m5 (stays in the monitor), so finish with NSH `reboot 9`
or a power cycle.

## 7. nüvi 52: `tools/nuvi52/nuvi.py stage` / `fwu`

`nuvi.py` talks to NSH through the `nuvid.py` console logger, which must be running (`tools/nuvi52/nuvid.py &`).

```bash
python3 tools/nuvi52/nuvi.py stage nuvi52_update.nvu [--as NAME] [--force]   # copy to GARMIN, then 'home fwu check'
python3 tools/nuvi52/nuvi.py fwu status
python3 tools/nuvi52/nuvi.py fwu check   [/mnt/garmin/NAME]
python3 tools/nuvi52/nuvi.py fwu test    [/mnt/garmin/NAME]
python3 tools/nuvi52/nuvi.py fwu install [/mnt/garmin/NAME]                  # REAL self-update of region 0x0e
```

`stage` checks the file with `mkupdate.info` (unless `--force`, for deliberately broken test files), switches the
unit to USB drive mode (`echo 1 > /dev/usbdrive`), waits for the GARMIN LUN
(`/dev/disk/by-id/usb-nuvi52_nuvi52_NuttX_0101-0:1`) to become writable, mounts it at `/mnt/nuvi52` (needs a `user`
fstab entry; see the comment in `nuvi.py`), writes `NAME.tmp`, fsyncs, renames to `NAME` (default
`nuvi52_update.nvu`), unmounts, leaves drive mode and runs `home fwu check /mnt/garmin/NAME`. Without a FILE,
`home fwu` uses `fwu_find()`: `nuvi52_update.nvu` in `/mnt/media` (= `/mnt/garmin`), then `/mnt/sd/nuvi52_update.nvu`.

After `fwu install`, `nuvi.py reboot` (NSH `reboot bootloader`) stays in the monitor; plain NSH `reboot` boots the
new image. The launcher path (Settings -> Storage -> Update) refuses to start without USB power, renames the file to
`.nvu.done` and restarts by watchdog reset, which boots the new image.

## 8. After any install

- The first image built from a new tree or a new toolchain: check mode, test mode, install, then watch the unit
  through the boot (checklist in [testing_and_debugging.md](testing_and_debugging.md)).
- Record version + sha256 of what was installed.
- If it does not boot: [recovery.md](recovery.md).
