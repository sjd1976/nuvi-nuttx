# Garmin nüvi 52 (MT3351) - port reference

Audience: developers and coding agents who modify or debug the nüvi 52 port. Per-driver details are in
[nuvi52_drivers.md](nuvi52_drivers.md), the GPS core protocol in [nuvi52_gps.md](nuvi52_gps.md), the shared
architecture in [architecture.md](architecture.md), and backup/recovery in [recovery.md](recovery.md).

The code is the source of truth. Anything marked *(bring-up notes)* comes from bring-up observations and was not
re-verified against the current code.

## 1. Hardware summary

| Item | Value | Where it is used / verified |
|---|---|---|
| Model / HWID | nüvi 52 (US/EU), HWID 1613 = `0x064d`. Stock System Software 4.00. Other HWIDs (for example 1712 for some Asian variants) are different hardware | `NVU_HWID` in `boards/arm/mt3351/nuvi52/include/board.h`, `tools/mkupdate.py`, `tools/nuvi52/flash_52.py` |
| SoC | MediaTek MT3351, ARM1136J-S (ARMv6), 468 MHz = 36 x 13 MHz crystal. Bus 117 MHz, timer and UART source 58.5 MHz | `BOARD_CPU_FREQUENCY` / `BOARD_BUS_FREQUENCY` in `board.h`, `MT3351_GPT_SRC_HZ` in `chip.h` |
| RAM | 32 MB DDR at `0x10000000-0x11ffffff`. The window mirrors every 32 MB | `mt3351_mmu.c` map. Mirroring: *(bring-up notes)* |
| Bus hazard | A read anywhere in `0x20000000-0x7fffffff` hangs the bus. There is no data abort, so the CPU never recovers | `HANG_RANGES` in `tools/nuvimon.py` |
| Storage | 4 GB eMMC (7,733,248 sectors) on MSDC host 0 `0x8002e000`. microSD slot on MSDC host 2 `0x80030000`. Host 1 `0x8002f000` never answers | `mt3351_emmc.c`, `mt3351_sdcard.c` |
| Display | 480x272 RGB565 parallel TFT (5.0"). The boot block sets up the LCD controller, panel timing and layer 0; the port never programs LCD timing | `nuvi_fb.c`. Panel part number: *(bring-up notes)* |
| Touch | 4-wire resistive panel on the touch/AUXADC block `0x80034000` | `mt3351_touch.c` |
| GPS | On-chip GPS core (MT3328 class) on UART1 `0x80026000` (58.5 MHz UART clock), enabled by GPIO 60, 26 MHz TCXO | `mt3351_gps.c`, `apps/examples/nuvigps/gps_proto.c` |
| Audio | On-chip DAC `0x8004b000` driving a speaker amplifier on GPIO 47 | `mt3351_pcm.c` |
| Battery | 1-cell Li-ion, 830 mAh nominal. The gauge assumes 600 mAh for an aged pack and an internal resistance of about 0.37 ohm | `GG_CAP_MAH`, `GG_R_MOHM` in `mt3351_power.c` |
| USB | Mentor MUSB (MUSBHDRC layout) at `0x80100000`, IRQ 8, full speed only in our drivers. Mini-USB connector | `mt3351_usbcon.c`, `musbdev.c` |
| Debug UART | UART3 (`0x80028000`, 115200) is the stock firmware's debug console, probably on unpopulated pads. It is not used and the pads were not probed | *(bring-up notes)* |

### SoC peripheral map (only blocks the port touches)

| Block | Base | Port user |
|---|---|---|
| Clock gates | `0x80001300` status (bit set = gated), `0x80001340`/`+0x344` write-1 = clock on, `0x80001320`/`+0x324` write-1 = clock off | sdcard (bit 16), gps (bit 6), pcm (bits 45/46/51 = `0x86000` in the second word) |
| GPIO | direction `0x80002000 + 0x10*bank`, output `0x80002300 + 0x10*bank`, input `0x80002400 + 0x10*bank`. bank = pin / 32 | GPIO 47 amplifier, 53 battery-ADC select, 54/57 touch ready, 60 GPS enable |
| Watchdog (RGU) | `0x80003000` MODE, `+4` LENGTH, `+8` RESTART | `mt3351_reset.c`, `mt3351_usbcon.c` (debug watchdog), timer ISR (keepalive) |
| USB PHY / reset glue | `0x80003010`, `0x80001204`, `0x8006002c`, `0x80060060`, `0x80061358`, `0x80100600-0x80100618` | only the monitor's `usb_powerup()` |
| CIRQ interrupt controller | `0x80022040` | `mt3351_irq.c` |
| UART1 (GPS) | `0x80026000` (16550-like, 32-bit register stride) | `mt3351_gps.c` |
| GPT timers | `0x8002a000`. ch1 = tick (IRQ 39), ch2 counter at `0x8002a068` = 914,062 Hz free-running | `mt3351_timerisr.c`. Every driver uses `0x8002a068` for timeouts |
| PWM | `0x8002b000` | `mt3351_backlight.c` |
| RTC | `0x8002c000` | `mt3351_rtc.c` |
| MSDC0 / MSDC2 | `0x8002e000` / `0x80030000` | `mt3351_emmc.c` / `mt3351_sdcard.c` |
| Touch / AUXADC | `0x80034000` | `mt3351_touch.c`, `mt3351_power.c` (shared) |
| Audio | `0x8004b000`. Analog part at `0x80061100-0x8006120c` | `mt3351_pcm.c` |
| PMU / charger | `0x80061378` CHGCON, `0x80061414` charger watchdog, `0x80061418` key, `0x80061420` PSTAT, `0x80061428` PSTAT2 | `mt3351_power.c` |
| USB (MUSB) | `0x80100000`. Monitor and `nuvimon` refuse `0x80100000-0x801000ff`: its read-to-clear registers and FIFOs would be disturbed | `mt3351_usbcon.c`, `musbdev.c` |
| LCD controller | `0x80130000`: `+0` control, layer n address `+0x20+8n`, stride `+0x24+8n` | `nuvi_fb.c`, monitor |

## 2. Boot chain

```
power on
  -> MediaTek boot ROM -> X-Loader -> Garmin boot block   (eMMC sectors 0..~2269, never touched)
  -> preboot loader: corner-hold USB recovery (091e:0003), else structural check of region 0x0e
  -> copies the first L bytes of region 0x0e to 0x10032000 and jumps there
  -> bare-metal monitor v13 (baremetal/nuvi52/monitor, "usbdebug.bin")
       USB device 1209:0001, boot screen, 5 s countdown
       -> copies the bundled nuttx.bin to 0x10800000 and calls it with r0 = monitor API table
  -> NuttX __start (arch/arm/src/arm/arm_nommuhead.S, MT3351 section) -> mt3351_earlyinit -> nx_start
```

### Region 0x0e header (what the loader checks)

The loader checks only the structure. There is no signature or CRC. The image is linked at `0x10032000`
(`baremetal/nuvi52/monitor/start.S`, `link.ld`):

| Offset | Content |
|---|---|
| `+0x00` | `ldr pc, [pc, #0xc]` (jumps to `entry`) |
| `+0x04` | absolute pointer to a u16 `0xa55a` |
| `+0x08` | absolute pointer to the u16 HWID `0x064d` |
| `+0x0c` | pointer HWID + 2 |
| `+0x10` | L = byte offset of the ASCII `"LEND"` marker. The loader copies L bytes |
| `+0x14` | entry address |

The same check exists in three places: `boot_check()` in `tools/mkupdate.py`, the pre-flight in `tools/nuvi52/flash_52.py`
and `fwu_check()` in `mt3351_emmc.c`. If you change the header layout, change all three.
The `.tail` section (magic, HWID, `LEND`) is linked after `.payload`. L therefore covers the monitor plus the
bundled NuttX image.

**Invariant:** the loader copies L bytes to `0x10032000`, and `boot_os()` then copies the payload forward to
`0x10800000`. The monitor plus `nuttx.bin` must end below `0x10800000`, which leaves about 7.8 MB for `nuttx.bin`.
A larger payload would overlap its own destination during the forward copy. Nothing checks this. Check the size of
`usbdebug.bin` yourself.

### Monitor v13 (`baremetal/nuvi52/monitor/main.c`)

- Start-up (`start.S`): SVC mode, MMU, D-cache and I-cache off, invalidate, then I-cache on (the stock sequence).
  Stacks: IRQ `0x11bf0000`, ABT `0x11be0000`, UND `0x11bd0000`, SVC `0x11c00000`. The monitor is built with
  `-mcpu=arm926ej-s` (ARMv5 code is fine on the ARM1136).
- Sets LCD layer 0 to `0x11d40000`, stride 960. It replays the stock loader's USB power-up register sequence
  (`usb_powerup()`) and enumerates as `1209:0001`: vendor class, bulk IN `0x81` and bulk OUT `0x01`, 64 bytes each.
- Vectors: copied to `0x0` (ITCM bank 0) only after `install_vectors()` has verified that ITCM is enabled at 0 and
  writable. Otherwise the monitor runs fully polled. IRQs used: 8 (USB SOF) and 39 (timer). The IRQ storm guard
  disables everything if 65,536 IRQs arrive within 0.5 s.
- **Autoboot:** 5 s countdown (`DB_COUNTDOWN_MS`, the same on the 1390). A touch or a short press of the
  power key opens the boot menu. Holding the power key for 2 s, or any command from the PC, keeps the unit in the
  monitor. The countdown is skipped when there is no payload
  (< 1024 bytes) or when the STAY marker is set (`0x11ef0000 = "STAY"`, `0x11ef0004 = ~"STAY"`; NSH
  `reboot bootloader` writes it, the monitor clears it). **The 52 monitor does not CRC-check the payload before
  starting it.** It copies the payload and jumps.
- **Boot menu** (`common/bootflow.h`, `common/dualboot.h`, `common/bootscr480.h`, shared with the 1390, which
  [describes it](nuvi1390.md)). The touch calibration in `pen_poll()` comes from one unit; the power key works without it.
- If NuttX returns, the monitor shows "NuttX returned" and keeps serving USB.

#### Monitor USB protocol (host side: `tools/nuvimon.py`)

12-byte command on EP1 OUT: `u8 type, u8 arg, u16 seq, u32 addr, u32 len` (little-endian). The reply on EP1 IN
starts with `type (lower case), u8 status, u16 seq`.

| Cmd | Function | Limits |
|---|---|---|
| `V` | version string (`"nuvi52 usbmon v13 ..."`) | |
| `P` | peek32 | aligned. Abort-safe if the vectors are installed (status 5 = data abort) |
| `D` | dump len bytes, arg = width 1/2/4, 56 data bytes per packet | len <= 4096 |
| `I` | IRQ statistics | |
| `W` | write <= 52 bytes (data = bytes 12..63 of the packet) | only `0x10800000-0x117fffff` (status 6 otherwise) |
| `C` | CRC32 (zlib) of a range | same RAM window |
| `X` | call `addr(api)`: reply `x` st=0 "started", then `x` st=0x80 + return value | same window. Not nested |
| `T` | one 4-channel touch sample plus `0x80061420` / `0x80061428` | |
| `h` | heartbeat from the device every ~2 s | |

Status codes: 0 ok, 1 MUSB window refused, 2 alignment/width, 3 length, 5 data abort, 6 outside the RAM window.
There is **no** `R` (reboot) and **no** `L` (stream upload) on the 52. `nuvimon.py reboot` is 1390-only and gets a
`?` reply here. The API table passed in r0 is `{version = 1, print, ticks, timer, poll}` (`baremetal/nuvi52/ramprog/api.h`).
NuttX saves it in `g_mt3351_bootarg`. `print()` blocks up to 1 s per packet with IRQs off when no host is reading.
For that reason NuttX does not use it for console output (see the console ring in the drivers doc).

`nuvimon.py run prog.bin` uploads with `W`, verifies with `C` and starts with `X`. `nuvimon.py console` / `nsh` talk
to a running NuttX that still uses the monitor's `1209:0001` endpoints. This works in the `nsh` and `lvgl` configs
only; in the USBDEV configs NuttX re-enumerates.

### NuttX entry (`arm_nommuhead.S`, `#ifdef CONFIG_ARCH_CHIP_MT3351`)

1. If r0 < `0x10000000` this is a second entry. The usual cause is a call through a NULL pointer that runs the
   vector at 0, which jumps to `__start` with r0 = 0. The code stores lr, cpsr, sp and `0x5eca11ed` at `0x11f01060`
   and spins until a watchdog resets the unit.
2. Saves r0 in `g_mt3351_bootarg`. The variable is in `.data`, which BSS clearing does not touch.
3. CP15 c1: sets U (bit 22) and clears A (bit 1). The loader leaves U = 0, and in that state ARMv6 unaligned
   accesses silently return rotated data. The board also builds with `-mno-unaligned-access`
   (`scripts/Make.defs`).
4. Optional `CONFIG_MT3351_ICACHE_OFF` (a debug experiment).
5. Clears BSS. No `.data` copy, because the image already runs from RAM (`CONFIG_BOOT_RUNFROMSDRAM`).
   `RUNFROMFLASH` would copy `.data` from `_eronly` and shift it whenever the layout has padding, which shows up as
   random-looking hangs that change with every build.
6. Calls `mt3351_earlyinit()` unconditionally. Upstream would only call `arm_earlyserialinit()` with a serial
   console, and then the MMU, D-cache and debug watchdog would be missing in USB-console configs.
   `mt3351_earlyinit()` does the following, in this order: console ring init, clear the fbdbg record, MMU + D-cache
   (`CONFIG_MT3351_DCACHE`), black strip for the debug squares, early exception vectors at `0x0`
   (`mt3351_earlyvec.S`: prints type, lr, spsr, DFAR, DFSR and IFSR through the monitor and halts), debug watchdog
   arming, a print of the USB enumeration state and CP15 c1.
7. `nx_start`. `up_irqinitialize()` later copies the real NuttX vectors over the early ones.

## 3. Memory map

Linker: `boards/arm/mt3351/nuvi52/scripts/ld.script` has ORIGIN `0x10800000`, LENGTH 16 MB (the monitor's RAM
window). The heap is `_ebss .. CONFIG_RAM_START + CONFIG_RAM_SIZE`.

| Range | Attr (with `MT3351_DCACHE`) | Owner | Survives a watchdog reset |
|---|---|---|---|
| `0x00000000` | ITCM (strongly ordered) | vector table. Monitor first, then NuttX | n/a |
| `0x10000000-0x10031fff` | WB | boot block / loader area | - |
| `0x10032000-0x107fffff` | WB | monitor image + bundled NuttX payload (copy source) | - |
| `0x10800000-0x10ffffff` | WB | NuttX image + heap (`CONFIG_RAM_START = 0x10800000`, `CONFIG_RAM_SIZE = 8 MB`) | yes, except `0x10f00000-0x110000ff` |
| `0x10f00000-0x110000ff` | WB | **zeroed by the boot chain on every reset**: never put post-mortem data here | **no** |
| `0x11100000-0x1114000f` | WB | `SNAP_BASE`: framebuffer snapshot (`CONFIG_MT3351_FBSNAP_SEC`, read by `tools/nuvi52/fbsnap.py`); also the log of the `gpsboot` RAM program | yes (D-cache cleaned first) |
| `0x11200000-0x11afffff` | WB | `FWU_BUF`: `/dev/fwupdate` staging buffer, 9 MB, outside the heap | yes |
| `0x11bd0000-0x11bfffff` | WB | monitor UND/ABT/IRQ/SVC stacks | - |
| `0x11c00000-0x11c400ff` | **NC** | console ring `"NLOG"` (`mt3351_usbcon.c`): 0x100 header + 256 KB | yes |
| `0x11d40000-0x11d7fbff` | **NC** | LCD layer 0 framebuffer (480x272x2 = `0x3fc00`) | yes |
| `0x11d7fc00-0x11dbf7ff` | **NC** | second framebuffer left by the boot block (unused) | - |
| `0x11dd0000-0x11dd7fff` | **NC** | PCM ring (read by the audio block itself) | - |
| `0x11e00000-0x11e8000f` | **NC** | tick profiler `"PROF"`: 64K x (pc, pid) | yes |
| `0x11e90000-0x11e97fff` | **NC** | crash record (`NUVI_CRASH_BASE`) | yes |
| `0x11ef0000-0x11ef0007` | **NC** | STAY marker (`board_reset(3)` / monitor) | yes |
| `0x11ef0100-0x11ef0147` | **NC** | eMMC last-write debug record `"EMWD"` | yes |
| `0x11ef01fc-0x11ef027f` | **NC** | eMMC write log: index + 16 x (sector, ret) | yes |
| `0x11ef0400-0x11ef0417` | **NC** | battery gauge state `"GAUG"` | yes |
| `0x11ef0500-0x11ef0507` | **NC** | "NuttX was running" marker (`mt3351_crash.c`) | yes |
| `0x11f00000-0x11f1110f` | **NC** | USBDEV log (`CONFIG_MT3351_USBDEV_LOGADDR`): header, event ring at `+0x20` (512 x 8 B), text ring at `+0x1100` (`CONFIG_MT3351_USBDEV_LOGSIZE`, default 64 KB) | yes |
| `0x11f01060-0x11f0106f` | **NC** | second-entry trap (lr, cpsr, sp, `0x5eca11ed`). Sits in a gap of the USBDEV log | yes |
| `0x11f01080-0x11f010ff` | **NC** | `mt3351_fbdbg` record: u16 colour per step at `+0x80`, last 16 steps at `+0xc0` | yes |

All of these addresses are hard-coded in about 10 files: `mt3351_timerisr.c`, `mt3351_usbcon.c`, `mt3351_fbdbg.c`,
`mt3351_emmc.c`, `mt3351_power.c`, `mt3351_pcm.c`, `musbdev.c` (Kconfig), `arm_nommuhead.S`,
`nuvi52_appinit.c`, the monitor `main.c`/`start.S`, `apps/examples/nuvitools/*.c`, `tools/nuvi52/fbsnap.py` and
`baremetal/nuvi52/ramprog/gpsboot.c`. There is no central header yet.

**Rules**

- **`CONFIG_RAM_SIZE` must stay at or below 8 MB (`0x800000`).** Every 52 defconfig sets exactly 8 MB. A larger heap
  reaches `0x11100000+` (`SNAP_BASE`) and `0x11200000+` (`FWU_BUF`), and a self-update would then write its 9 MB
  file into live heap. Raise it only after moving those buffers.
- Anything that hardware reads by itself (LCD scan-out, the audio block's ring) and anything that must be readable
  after a hang-triggered watchdog reset must live in `0x11c00000-0x11ffffff` (non-cacheable). The alternative is to
  clean the D-cache with `mt3351_dcache_clean_all()` before the reset. `up_systemreset()` does that for software
  resets. A reset caused by the keepalive watchdog after a hang does not.
- `nuvi_fb.c` accepts the controller's layer-0 address only inside `0x11c00000..0x12000000`.

## 4. eMMC layout and write windows

| Sectors | Contents | Writable by the port? |
|---|---|---|
| 0 | MediaTek boot-ROM header *(bring-up notes)* | **never** |
| 1..63 | X-Loader *(bring-up notes)* | **never** |
| 256..604 | preboot updater = the corner-hold recovery loader *(bring-up notes)* | **never** |
| 1024..2269 | splash bitmaps *(bring-up notes)* | never |
| 3840..7936, 8960..13056 | two ~2 MB settings stores *(bring-up notes)* | never |
| 13824..118775 | region `0x0e` (System Software = our monitor + NuttX), stored raw, erased = `0xff` | only `/dev/fwupdate` during an install |
| 118776 | `METADATASIG` block, which survives every Garmin flash | **never** |
| 118784..7633631 | FAT32 `GARMIN` volume (no partition table). The PC sees it over USB | yes, `/dev/garmin` with `CONFIG_MT3351_EMMC_WRITE` |
| 7633632..7733247 | unused tail (~48 MB, zero) | yes, `/dev/emmctail` (raw test device) |

Enforcement (`emmc_cmd()` in `mt3351_emmc.c`): the only commands the driver can ever issue are CMD13, CMD17, CMD12
and CMD24. CMD24 returns `-EPERM` for any sector below 118784 unless `g_fwu_window` is set and the sector is inside
13824..118775. `g_fwu_window` is set only inside the updater (`fwu_begin()`..`fwu_end()`) while it holds the driver mutex. `/dev/mmcblk0`
(the whole device) is always read-only. **Do not add CMD25 or other write commands, and do not widen these windows.**

The `GARMIN` volume layout *(bring-up notes)*: 512-byte sectors, 8 per cluster, 4 reserved, one FAT of
7332 sectors, data at eMMC sector 126120, root cluster 2.

## 5. Preboot USB loader (`091e:0003`) - recovery and region flashing

- Entry: hold a finger in the upper-left quarter of the screen (x < 241, y < 137) while powering on with USB
  connected. USB comes up after ~6 loader ticks. Releasing the corner boots immediately; still holding at tick 75
  boots normally. The first `0x4b` packet stops the countdown until power-off (Command 8) or power loss. If region
  `0x0e` fails the structural check, the loader stays in USB mode by itself. *(bring-up notes)*
- Protocol: Garmin USB packets with a 12-byte header (`u8 type, 3 pad, u16 id, 2 pad, u32 size`). Bulk OUT `0x01`,
  interrupt IN `0x82`, bulk IN `0x83`. Application packets (type 20): `0x4b u8 region` = begin and **erase the
  whole region** (~10 s, status reply `0x4a`); `0x24 u32 offset + data` = write (silent on success); `0x2d` = end.
  Command 10 / `0x97` = read-only software inventory. There are no ACKs: `flash_52.py` uses Product-Request round
  trips as sync barriers every 16 data packets. Status codes: 0 OK, 2 erase size mismatch, 3 short write,
  `0x0b` unknown region / out of bounds. Partial updates are impossible because begin always erases.
- `tools/nuvi52/flash_52.py negative|refused|full IMAGE`: dry run by default. `--live` additionally needs the typed
  phrase `write region 0x0e` (or `--confirm`) and accepts `--expect-sha256`. Region whitelist = `{0x0e}`. Regions
  `0x05`, `0x0c`, `0x4a` and `0x4b` (boot block and its staging) are hard-refused, because **the loader itself does
  not protect them**. A full ~10 MB flash at 256-byte packets takes ~2.5 min *(bring-up notes)*.
- `tools/nuvi52/probe_loader.py`: read-only session start, product request and inventory. Its output contains the
  unit ID. Filter it before you paste it anywhere.
- Normal updates do not use this path; they use `/dev/fwupdate` (section 6). Use the preboot loader for recovery and
  for the first install of the monitor. **A preboot flash needs the owner's explicit approval of that exact image
  (sha256).**

## 6. Build, test and ship

```sh
# configure (one board config per tree; switching = make distclean first)
(cd nuttx && tools/configure.sh -l nuvi52:usbdrive) && make -C nuttx
arm-none-eabi-objcopy -O binary nuttx/nuttx nuttx/nuttx.bin

# RAM test (no flash write): the unit must be in the monitor (1209:0001)
python3 tools/nuvimon.py run nuttx/nuttx.bin          # W upload, C verify, X start
# usbdrive/usbnsh then re-enumerate; use tools/nuvi52/nuvid.py + nuvi.py, or /dev/ttyACM*

# bundle: monitor + NuttX = region 0x0e image
make -C baremetal/nuvi52/monitor OS=$PWD/nuttx/nuttx.bin    # -> usbdebug.bin (+ sha256)
python3 tools/mkupdate.py --device 52 baremetal/nuvi52/monitor/usbdebug.bin VERSION -o x.nvu
python3 tools/mkupdate.py --info x.nvu

# in-OS self-update (unit running NuttX with CONFIG_MT3351_FWUPDATE)
tools/nuvi52/nuvid.py &                         # console logger, owns the USB console
python3 tools/nuvi52/nuvi.py stage x.nvu        # USB-drive mode, copy to GARMIN, 'home fwu check'
python3 tools/nuvi52/nuvi.py fwu test           # writes the copy to sectors 96000.. (harmless)
python3 tools/nuvi52/nuvi.py fwu install        # REAL: region 0x0e
```

- Boot menu: touch the screen (or press the power key) during the 5 s countdown, then choose NuttX, Garmin (if a copy is
  in the slot, `monitor/slot52.h`, `tools/nuvi52/mkslot52.py`), the USB monitor or the factory loader. With NuttX running, use NSH `reboot bootloader`
  (`nuvi.py reboot`). Plain `reboot` restarts and autoboots again.
- Garmin and the factory loader start only from a menu reached straight from power-on or a restart: the monitor checks that
  the processor and the loader's registers are as Garmin's loader left them. Garmin must be version 4.00. The factory loader is read from the
  boot block and must be the 3.80 one, checked by CRC32 (`slot52.h`); on a unit with another boot block the entry only
  shows "could not be started". Both checks fail safe: nothing is written, and the corner press remains the real recovery path.
- Build gotchas: apps objects are **not** rebuilt when `.config` changes. Delete the app's `*.o` and
  `apps/**/.built` (and `apps/libapps.a` when switching configs). New app directories need `../tools/mkkconfig.sh`
  run in `apps/examples`. The monitor Makefile lists every included file (`main.c`, `bootscr.c`, `font.h`,
  `os_payload.S`, `link.ld`) as a dependency. Keep it complete when you add files, because a missing dependency once
  shipped a stale image.
- `apps/examples/nuvigps` includes `blobs/nuvi52/gps_dsp.bin` (`gps_dsp.S`). Extract it first with
  `python3 tools/extract_blobs.py --device 52` (it downloads the official 4.00 GCD and checks its sha256). The blob
  is never committed.
- `nuvihome` needs `apps/examples/nuvihome/earth512.rgb565` (in the repository; a public-domain NASA texture).
- First image built from this repository for a unit: check mode, then test mode, then install, and watch the unit
  boot. Always record the version and the sha256 of what was installed.
- Before replacing the stock firmware: back up the `GARMIN` drive (see [recovery.md](recovery.md)).

### Verifying a change on hardware

| What changed | Minimal check |
|---|---|
| any kernel driver | RAM test with `nuvimon run`. `cat /proc/...` and `ps` (procfs is mounted in lvgl/usbdrive). Driver status text: `cat /dev/power`, `cat /dev/fwupdate`, `cat /dev/backlight`, `cat /dev/usbdrive` |
| early boot / crash | `CONFIG_MT3351_FBDBG` squares on the top screen row (see the drivers doc); after the watchdog returns to the monitor, `nuvimon dump` the records in section 3 |
| UI | `nuvi.py tap X Y` / `swipe` (via `/dev/tsinject`), `nuvi.py snap out.png` (NSH `snap`) |
| performance | `nuvi.py prof 5` (NSH `prof`, decoded with `tools/nuvi52/nuviprof.py`) |
| unattended boot test | `CONFIG_MT3351_WDT_AUTORESET=N` + `CONFIG_MT3351_FBSNAP_SEC=M`, then `tools/nuvi52/fbsnap.py out.png` after the reset |
| eMMC write path | write to `/dev/emmctail`. Inspect `0x11ef0100` (`EMWD`) and the write log at `0x11ef01fc` |
| self-update | `home fwu check`, then `home fwu test` (writes 96000..), and only then `install` |

## 7. Board configurations (`boards/arm/mt3351/nuvi52/configs`)

All configs: `CONFIG_BOOT_RUNFROMSDRAM`, `CONFIG_RAM_START = 0x10800000`, `CONFIG_RAM_SIZE = 8388608` (8 MB, see
section 3), `BOARD_LOOPSPERMSEC = 46800`, `DEBUG_ASSERTIONS` and `NDEBUG` (both are set), `ARCH_STACKDUMP`,
`/dev/fb0` + touch.

| Config | Console | Enables | Use |
|---|---|---|---|
| `nsh` | monitor endpoints (`1209:0001`, `mt3351_usbcon.c`) | fb, touch, `fb`/`tc`/`nuvipaint` examples. **No D-cache, 100 Hz tick** | minimal bring-up only |
| `lvgl` | monitor endpoints (`1209:0001`) | + `MT3351_DCACHE`, 1 kHz tick, eMMC read-only + `/mnt/garmin`, microSD `/mnt/sd`, RTC, FAT (LFN), procfs, LVGL 9.2.2 + demos, `nuvihome`, `nuvitools`, `BOARDCTL_RESET` | UI work over the monitor console (`nuvimon console`, `nuvid.py`) |
| `usbnsh` | NuttX CDC/ACM (`MT3351_USBDEV`, NuttX default VID/PID, NSH on `/dev/ttyACM*`) | D-cache, eMMC read-only, `FS_FAT_READONLY`, LVGL, `nuvihome` | USB device driver testing |
| `usbdrive` | composite `1209:0002` = CDC/ACM console + mass storage | everything: eMMC **write** + `/dev/fwupdate`, microSD, GPS + `nuvigps`, charger + gauge, RTC, `WDT_KEEPALIVE` (10 s), `nuvinit` (launcher at boot), `nuvihome` priority 90 | **the shipping configuration** |

Notes:

- `CONFIG_MT3351_GPS` requires the 1 kHz tick (`CONFIG_USEC_PER_TICK = 1000`), because the UART FIFO is drained from
  the tick. The console ring also sends one packet per tick.
- `usbdrive` uses PID `0x0002`, which is also the nüvi 1390 monitor's PID. `nuvimon.py --device auto` would pick the
  1390 profile while a 52 NuttX `usbdrive` is connected. Pass `--device 52`, or reboot to the monitor first. `nuvid.py`
  looks for `1209:0002` to find the CDC/ACM tty.
- In the USBDEV configs (`usbnsh`, `usbdrive`), kernel `syslog`/`up_putc` output does **not** reach the PC. It goes to
  the RAM text ring at `0x11f01100`. Application `printf` reaches the PC only for tasks started from NSH. The
  launcher started by `nuvinit` at boot has no console. Run `home &` from NSH to see its output.
- `nuvinit` (`CONFIG_INIT_ENTRYPOINT = "nuvinit_main"`) starts `home` as a task, then runs `nsh_main`, because NSH
  on the USB console only starts its session when a PC opens the port.

## 8. Applications used on the 52

| App | Path | Notes |
|---|---|---|
| `home` (launcher) | `apps/examples/nuvihome/` (one file per screen, [architecture.md](architecture.md) section 5) | LVGL 9. Dashboard (clock, GPS state), GPS screen with a 3D globe, Apps (Paint, Files, LVGL demo, Power test), Settings (Display, Sound, GPS & time, Touch/calibration, Storage with USB drive and Update, Battery, About), Files (pictures PNG/BMP/JPEG, WAV player, text), power menu, low-battery overlay. `home NAME` opens a screen (`gps`, `apps`, `settings`, `system`, `paint`, `files`, `calibrate`, `touch`, `demo`, `powertest[:N|:stop]`). A second `home X` hands X to the running instance. `home fwu status\|check\|test\|install [file]` is the self-update CLI (it does **not** check for USB power; only the UI button does) |
| `gps` | `apps/examples/nuvigps/gps_main.c`, `gps_proto.c` (52 front end), `gps_nav.c` (shared decoder and solver) | `gps start [rawfile]`, `gps stop`, `gps`, `gps sats`, `gps sim [LAT LON [ALT]]` (default Greenwich), `gps replay FILE [speed]`. The service runs as task `gpsd`, priority 80 (below the launcher), because a pthread would die with the NSH command that started it |
| `prof`, `snap` | `apps/examples/nuvitools` | tick-profiler report; RLE + base64 screenshot to the console (`SNAP ... SNAPEND`) |
| `paint` | `apps/examples/nuvipaint` | raw `/dev/fb0` + `/dev/input0` finger painting (bring-up test) |
| `nuvinit` | `apps/examples/nuvinit` | init entry (see section 7) |

Launcher settings file: `/mnt/cfg/nuvi52.cfg` (`/mnt/cfg` = `/mnt/garmin`; fallbacks `nuvi52.new` there, `/mnt/sd/nuvi52.cfg`). It is
written as `.new`, then renamed. Keys: `brightness`, `volume`, `calib a b c d e f`, `indoor`, `gpssim`,
`screenoff`, `units`, `utcoff`, `batcap`. `/mnt/garmin/utcoff` (written by `nuvi.py settime`) is taken over at start.
The system clock and the RTC are kept in UTC.

The launcher sets the system clock from GPS time (`gps_clock_sync()`: week/TOW - 18 leap seconds + 75 ms). It only
does so in the run phase, never from the simulator, only when TOW advanced in step with `CLOCK_MONOTONIC`
(±1.5 s), only between 2025 and 2040, and only if the clock is more than 2 s off. This was not yet observed with
real satellites *(bring-up notes)*.

## 9. Host tools for the 52

| Tool | Purpose |
|---|---|
| `tools/nuvimon.py` | monitor client (`version`, `peek`, `dump`, `watch`, `heartbeat`, `touch`, `irq`, `run`, `console`, `nsh`). It refuses `0x20000000-0x7fffffff` and addresses outside known regions without `--force` |
| `tools/mkupdate.py --device 52` | builds and inspects `.nvu` files; `--test-corrupt` writes deliberately broken files for negative tests |
| `tools/extract_blobs.py --device 52` | `blobs/nuvi52/{fw_all.bin, gps_dsp.bin}` from the official GCD (sha256 checked) |
| `tools/nuvi52/nuvid.py` | background console logger (libusb on `1209:0001` or the `1209:0002` tty). Writes `captures/console.log`, Unix socket `$XDG_RUNTIME_DIR/nuvid.sock` |
| `tools/nuvi52/nuvi.py` | `sh`, `tap`, `swipe`, `snap`, `prof`, `log`, `run`, `reboot`, `settime`, `stage`, `fwu` through nuvid. `stage` needs a user-mountable fstab entry for the GARMIN LUN at `/mnt/nuvi52` |
| `tools/nuvi52/flash_52.py`, `probe_loader.py` | preboot loader flasher / read-only probe (section 5) |
| `tools/nuvi52/fbsnap.py`, `nuvisnap.py`, `nuviprof.py` | screenshot from `SNAP_BASE`, NSH `snap` decoder, profiler symboliser |
| `baremetal/nuvi52/ramprog/*.c` | RAM test programs for `nuvimon run` (`bltest`, `tonetest`, `powertest`, `sdtest2`, `gpsboot`). Linked at `0x10800000`; they use the monitor API |
| `baremetal/nuvi52/diag` | minimal standalone region-0x0e image (colour bars, timer). Historical bring-up |

Host setup (Linux): udev access for `091e:0003`, `1209:0001` and `1209:0002`; blacklist the `garmin_gps` kernel
module (see [recovery.md](recovery.md)).

## 10. Safety rules (52)

1. Preboot loader flashing: **region `0x0e` only**. Never `0x05`, `0x0c`, `0x4a` or `0x4b`. The loader will
   happily erase the boot block, which holds the recovery loader. Dry run first. Get explicit approval of the exact
   image (sha256).
2. eMMC writes only in the `GARMIN` volume and the tail (sector >= 118784) and, during a self-update, in
   13824..118775. **Never sector 118776** (`METADATASIG`) and never anything below 13824. Never issue CMD24/CMD25
   outside these windows. The X-Loader and boot block must never be replaced.
3. Never read `0x20000000-0x7fffffff`, because the bus hangs. Avoid the MUSB window `0x80100000-0x801000ff`
   from the monitor.
4. Self-update discipline: check mode, then test mode, then install with a known sha256, and report what was
   installed.
5. Charger: `mt3351_power.c` writes CHGCON. Keep its limits (450 mA max normal current, 50 mA pre-charge for a deeply
   discharged pack, 30 min / 8 h timers, temperature window, 4.25 V over-voltage fault). The first full charge of a
   pack that was revived from deep discharge should be supervised.
6. Long tests on the unit (battery runs): state the duration and how to stop it before starting.
7. Privacy: GPS raw logs (`gps start FILE`) and screenshots with real fixes contain the test location. Use the
   simulator (Greenwich 51.4769 N, 0.0005 W) for anything shared. `probe_loader.py` output contains the unit ID.

Recovery: a hung NuttX with `WDT_KEEPALIVE` resets after 10 s and autoboots again. To break a boot loop, touch the
screen during the countdown. Holding the power key ~15 s forces the hardware off *(bring-up notes)*. If region 0x0e
is broken, the corner-hold loader re-flashes it (section 5, [recovery.md](recovery.md)).

## 11. Known issues and technical debt

1. **GPS byte loss (fixed; verified indoors, without a fix).** Touch and battery readings used to block interrupts
   for up to ~40 ms while the 16-byte GPS FIFO overflowed. They now share a mutex, and GPS RX uses UART1's interrupt.
   Verify with `gps`: `overruns` must stay 0 while the screen is being touched and the battery is read.
2. The fixed RAM map (section 3) is spread over about 10 files. Add `arch/arm/src/mt3351/mt3351_rammap.h`.
3. `nuvihome_main.c` was one 7,000-line file; since 2026-12-30 each screen has its own (list:
   [architecture.md](architecture.md) section 5). Runs on the 52, 1390 and 200.
4. The upstream-NuttX hygiene is not ready for a PR: `CKP()` -> `mt3351_fbdbg()` hooks in
   `sched/init/nx_start.c`, `sched/clock/clock_initialize.c` and `arch/arm/src/common/arm_initialize.c`; an
   LPC31xx comment copied into `ld.script`; MT3351 code in the generic `arm_nommuhead.S`.
5. All storage and USB I/O is polled PIO (no DMA): reliable but CPU-bound during transfers.
6. Stale comments in the code: the `CONFIG_MT3351_EMMC` help still says "read-only, no write path"; the
   `ARCH_CHIP_MT3351` help says MMU/D-cache off; the `mt3351_power.c` header says nothing writes the charger; the
   `mt3351_sdcard.c` header says 1-bit only (the code tries 4-bit 14.6 MHz first); the `mt3351_timerisr.c` snapshot
   comment says `0x11c10000` (the code uses `0x11100000`); `mt3351_touch.c` mentions the factory calibration (the code
   uses its own); several comments name old paths (`tools/flash_region.py`, `tools/nuvilog.py`,
   `baremetal/usbdebug`, `docs/gps_protocol.md`).
7. The monitor does not check the payload's size or CRC before booting it (section 2).
8. `CONFIG_MT3351_FBDBG` defaults to `y`. The tick ISR then repaints debug square 8 (top row, x 236..259) every
   32 ticks directly into `0x11d40000`, underneath LVGL. Turn it off for clean screenshots or add a runtime switch.
9. The USB IRQ storm guard (> 20,000 USB IRQs in 1 s) disables IRQ 8 for good: USB stays dead until a reboot.
10. There is no host-eject hook on the 52 (`board_usbmsc_eject()` is only implemented for the 1390). Leaving USB-drive
    mode needs `/dev/usbdrive` `0` (the launcher's button).
11. Without a battery, or with a dead one, the RTC loses the time at every power cut. NuttX then starts at
    `CONFIG_START_*` (2026-11-22) until GPS or `date -s` sets the clock.
12. Open (not implemented): Doppler velocity, almanac / warm start, ionosphere model, an app-level deadlock watchdog
    (the keepalive watchdog only catches a dead tick).
