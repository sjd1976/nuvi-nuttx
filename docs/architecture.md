# Architecture (nüvi 52 and nüvi 1390)

Two unrelated SoCs run one software stack: Garmin's untouched preboot loader starts our bare-metal monitor from
region `0x0e`, the monitor starts NuttX, and NuttX exposes the same `/dev/*` interfaces on both boards, so the same
applications (LVGL launcher, GPS, tools) build for either one.

| | nüvi 52 | nüvi 1390 |
|---|---|---|
| SoC / CPU | MediaTek MT3351, ARM1136J-S (ARMv6), 468 MHz | ST STA206x "Cartesio", ARM926EJ-S (ARMv5TEJ), ~351 MHz |
| RAM | 32 MB at `0x10000000` | 64 MB at `0x00000000` |
| Loader HWID / USB ID | 1613 (`0x064d`) / `091e:0003` | 972 (`0x03cc`) / `091e:0003` |
| Monitor / USB ID | `usbdebug` v13 / `1209:0001` | `m5` / `1209:0002` |
| NuttX chip / board dirs | `nuttx/arch/arm/src/mt3351`, `nuttx/boards/arm/mt3351/nuvi52` | `nuttx/arch/arm/src/sta206x`, `nuttx/boards/arm/sta206x/nuvi1390` |
| Shipping NuttX config | `nuvi52:usbdrive` | `nuvi1390:home` |
| Internal storage | eMMC on MSDC0 | moviNAND on SDI0 (PL180) |

Chip-level detail: [nuvi52.md](nuvi52.md), [nuvi52_drivers.md](nuvi52_drivers.md), [nuvi1390.md](nuvi1390.md).
This page covers what the two ports share and where they deliberately differ.

## 1. Repository layout

```text
nuvi-nuttx/
  nuttx/                         submodule, branch `nuvi` (upstream NuttX + our commits)
    arch/arm/src/mt3351/         nüvi 52 chip drivers (mt3351_*.c)
    arch/arm/src/sta206x/        nüvi 1390 chip drivers (sta206x_*.c)
    boards/arm/mt3351/nuvi52/    configs/{nsh,usbnsh,lvgl,usbdrive}, src/, include/board.h, scripts/ld.script
    boards/arm/sta206x/nuvi1390/ configs/{nsh,lvgl,usbdrive,home}, src/, include/board.h, scripts/ld.script
  apps/                          submodule, branch `nuvi` (upstream nuttx-apps + our commits)
    examples/nuvihome/           LVGL launcher `home` (fwu.c updater, powertest.c, phone.c, globe.c)
    examples/nuvigps/            `gps`: shared solver gps_nav.c + one front end per board
    examples/nuvibt/             `bt`: 1390 Bluetooth service + CLI
    examples/nuvitools/          `prof`, `snap` (52 only, see section 5)
    examples/nuvipaint/          `paint`: raw /dev/fb0 + /dev/input0 demo
    examples/nuvinit/            init entry point: starts `home`, then NSH
  baremetal/
    common/                      font.h (bitmap font from tools/mkfont.py), console.h
    nuvi52/{monitor,diag,ramprog}    monitor v13 (region 0x0e), diag region-0x0e image, RAM test programs
    nuvi1390/{monitor,diag,ramprog}  monitor m5 (region 0x0e), diag region-0x0e image, RAM test programs
  tools/                         host tools for both units (--device 52|1390 where it matters)
    nuvimon.py mkupdate.py extract_blobs.py mkfont.py rgb565png.py gpsnav_host/
    nuvi52/                      nuvid.py nuvi.py nuvisnap.py nuviprof.py fbsnap.py flash_52.py probe_loader.py
    nuvi1390/                    mkboot1390.py nuvupdate1390.py flash_1390.py powerlog1390.py msctest1390.py gpssim/
  scripts/                       wt.sh (per-agent worktrees), scrub_check.py, export_public.py
  docs/                          this documentation (index: docs/README.md)
  blobs/                         gitignored: vendor coprocessor images extracted locally (tools/extract_blobs.py)
```

No blobs, firmware, disk images, `.nvu`/`.bin` build outputs, logs or captures are ever committed (`.gitignore`).

## 2. Boot chain

```text
power on
  -> SoC boot ROM -> Garmin boot block                    (never written)
  -> Garmin preboot loader                                (never written; corner-hold = USB update mode 091e:0003)
       structural check of region 0x0e only (no signature): 0xA55A marker + HWID found via header pointers
       copies region 0x0e to its link address and jumps there
  -> our monitor (region 0x0e, bare metal)
       boot screen, USB debug device, countdown
       countdown expires -> copy the bundled NuttX image to RAM and call it (r0 = monitor API table)
       cancelled         -> stay in the USB monitor (RAM loader used by tools/nuvimon.py)
  -> NuttX (runs from SDRAM, CONFIG_BOOT_RUNFROMSDRAM)
       nuvinit_main -> task "home" (launcher) + NSH on the USB console
```

| | nüvi 52 | nüvi 1390 |
|---|---|---|
| Region 0x0e header the loader checks | `[+4]` -> `0xA55A`, `[+8]` -> HWID `0x064d`, `[+0x10]` = length L with `"LEND"` at offset L | `[+0]` = `0xea000002`, `[+4]` -> trailing `0xA55A`, `[+8]` -> HWID `0x03cc`, `[+0xc]` -> version `0x0276` |
| Monitor link/run address | `0x10032000` | `0x00060000` |
| Image layout | `usbdebug.bin` = monitor + NuttX linked in by `os_payload.S` (`.incbin`) | `mkboot1390.py`: `m5.bin` padded to `+0x20000`, then `{"NXPL", len, crc32, load=0x01000000}` + NuttX, then `0xA55A` (word `[+4]` patched to point at it) |
| NuttX load address | `0x10800000` | `0x01000000` |
| Countdown | 5 s (`DB_COUNTDOWN_MS` in `baremetal/common/dualboot.h`, `boot_ui()` in `bootflow.h`) | the same |
| Cancels autoboot | any USB command, the `STAY` marker, holding the power key 2 s; a touch or key press opens the boot menu | any USB command, the warm flag, holding the power key 2 s; a touch or key press opens the boot menu |
| Payload check before the jump | none (the payload is part of the monitor image) | CRC32 of the copied payload against the `NXPL` header |
| "Stay in the monitor" marker | `"STAY"` + complement at `0x11ef0000` (NuttX `reboot bootloader`; survives the watchdog reset) | `"WARM"`,`"M505"` at `0x03dff000` (NuttX `reboot` jumps back to `0x60000` with it set, no reset) |

Both monitors speak the same USB protocol on vendor interface 0 (EP1 OUT `0x01` commands, EP1 IN `0x81` replies,
64-byte packets). A command is 12 bytes `<u8 type, u8 arg, u16 seq, u32 addr, u32 len>`; replies use the lower-case
letter, `[u8 status][u16 seq]...`. Status: 0 ok, 1 refused (own MUSB registers), 2 bad alignment/width, 3 bad
length, 5 data abort caught, 6 outside the RAM window / already running (1390 also 7 = `L` timeout/short).

| Cmd | Meaning | 52 | 1390 |
|---|---|---|---|
| `V` | version string | `nuvi52 usbmon v13 (ram loader + dual boot + factory loader)` | `nuvi1390 m5 (gpio29, stream L, reboot R, boot)` |
| `P` / `D` | peek32 / dump (arg = width 1/2/4, 56 data bytes per reply) | yes | yes |
| `W` | write <= 52 bytes into the RAM window | yes | yes |
| `L` | streamed load: one command, then raw 64-byte packets; reply carries CRC32 | no | yes (`nuvimon run` uses it when the version contains `stream L`) |
| `C` | CRC32 of a RAM range | yes | yes |
| `X` | call addr(api): `x` st=0 "started", later `x` st=0x80 + return value | yes | yes |
| `T` / `I` | touch sample / IRQ statistics | yes | no |
| `R` | SP805 watchdog reset | no | yes, but **never after NuttX has run** ([flashing_and_updates.md](flashing_and_updates.md)) |
| `h` | heartbeat every ~2 s (device -> host) | yes | yes |

RAM window for `W`/`C`/`X`/`L`: 52 `0x10800000..0x117fffff`, 1390 `0x01000000..0x03dfffff` (monitor sources,
`RAMWIN` in `tools/nuvimon.py`). The API table in `r0` is `{u32 version; print(s, n); ticks(); timer(); poll()}`
(`baremetal/nuvi52/ramprog/api.h`); RAM programs must call `poll()` in long loops to keep USB alive.

Restart paths from NuttX:

| NSH command | nüvi 52 (`nuvi52_appinit.c`, `mt3351_reset.c`) | nüvi 1390 (`nuvi1390_appinit.c`, `sta206x_reset.c`) |
|---|---|---|
| `reboot` | MediaTek watchdog reset -> loader -> monitor from flash -> autoboot. On battery the reset switches the unit off. | warm restart: jump to the m5 copy still in RAM with the warm flag set -> **stays in the monitor** (no autoboot) |
| `reboot bootloader` (status 3) | as `reboot`, plus `STAY` -> stays in the monitor once | same as `reboot` |
| `reboot 9` | same as `reboot` | read region 0x0e back from the moviNAND, check it, copy it to `0x60000`, jump (as the loader would) -> fresh m5 -> autoboot; falls back to the warm restart on error |
| assert / panic | default NuttX behaviour; with `CONFIG_MT3351_WDT_KEEPALIVE` the watchdog resets the unit if interrupts stop for 10 s | `CONFIG_BOARD_RESET_ON_ASSERT=2` -> `board_reset(10)` -> crash record + boot from flash (`sta206x_crash.c`) |

## 3. RAM layout invariants

nüvi 52 (32 MB, `0x10000000..0x11ffffff`; a read anywhere in `0x20000000..0x7fffffff` hangs the bus without a
data abort):

| Address | Use | Defined in |
|---|---|---|
| `0x10032000` | monitor (region 0x0e image) | `baremetal/nuvi52/monitor/link.ld` |
| `0x10800000..0x10ffffff` | NuttX image + heap (`CONFIG_RAM_START=0x10800000`, `CONFIG_RAM_SIZE=0x800000` in every defconfig) | defconfigs |
| `0x10f00000..0x110000ff` | zeroed by the boot chain on every reset: nothing here survives a watchdog reset | `mt3351_timerisr.c` comment |
| `0x11100000` | FBSNAP screenshot (`CONFIG_MT3351_FBSNAP_SEC`) | `mt3351_timerisr.c` |
| `0x11200000..0x11afffff` | `/dev/fwupdate` buffer (9 MB) | `mt3351_emmc.c` |
| `0x11c00000..0x11ffffff` | mapped non-cacheable by the MMU code | `mt3351_mmu.c` |
| `0x11c00000` | NLOG console ring | `mt3351_usbcon.c` |
| `0x11d40000`, `0x11d7fc00` | framebuffers (as left by the loader) | `nuvi_fb.c`, `chip.h` |
| `0x11dd0000` | audio ring (32 KB) | `mt3351_pcm.c` |
| `0x11e00000` | tick-sampling profiler ring | `mt3351_timerisr.c`, `nuvitools/prof_main.c` |
| `0x11ef0000` | `STAY` marker | `nuvi52_appinit.c`, monitor `main.c` |
| `0x11ef0100`, `0x11ef0400` | eMMC debug record, battery-gauge state (both survive a watchdog reset) | `mt3351_emmc.c`, `mt3351_power.c` |
| `0x11f00000` | USB device driver RAM log (`CONFIG_MT3351_USBDEV_LOGADDR`) | `arch/arm/src/mt3351/Kconfig` |

Never raise `CONFIG_RAM_SIZE` above 8 MB on the 52 without moving the fixed buffers above `0x11000000`: the heap
would grow into the FBSNAP area, the update buffer and the rings, and nothing would detect it.

nüvi 1390 (64 MB, `0x00000000..0x03ffffff`):

| Address | Use | Defined in |
|---|---|---|
| `0x00060000` | m5 monitor; NuttX never writes below `0x01000000` except the vectors at 0, so the warm restart can reuse it | `sta206x_reset.c` |
| `0x01000000..0x037fffff` | NuttX image + heap (`CONFIG_RAM_SIZE=40 MB`) | defconfigs |
| `0x03800000..0x03bfffff` | `/dev/fwupdate` buffer (4 MB); the build fails (`#error`) if the heap overlaps it | `sta206x_mnand.c` |
| `0x03c00000..0x03ffffff` | non-cacheable: DMA rings, logs, crash record, framebuffers | `sta206x_mmu.c` |
| `0x03c80000` | USB device driver RAM log (`CONFIG_STA206X_USBDEV_LOGADDR`) | `arch/arm/src/sta206x/Kconfig` |
| `0x03d00000..0x03d400ff` | console ring | `chip.h` comment |
| `0x03d80000` (32 KB) | crash record (survives the flash reboot) | `chip.h` (`STA_CRASH_BASE`) |
| `0x03dff000` | m5 warm flag | `sta206x_reset.c`, m5 `main.c` |
| `0x03e00000` | Garmin's page tables (end of the monitor RAM window) | m5 `main.c` |
| `0x03f80800`, `0x03fc0400` | framebuffers | `chip.h` |

## 4. Shared driver ABI

All interfaces are character or block devices with text or fixed-layout binary payloads. There is no shared ABI
header: ioctl numbers are defined in each driver and repeated in the apps, or in each board's `include/board.h`
(`FWUIOC_*`, `struct nvu_header_s`, the 1390's `GPSIOC_*` and `struct gps_rpc_s`). Keep all copies in sync.

| Node | Interface | nüvi 52 file | nüvi 1390 file |
|---|---|---|---|
| `/dev/console` | NSH over the monitor's vendor USB interface: the device sends `'o',0,0,0` + up to 60 text bytes per 64-byte packet on EP1 IN, accepts raw bytes on EP1 OUT | `mt3351_usbcon.c` (until `musbdev.c` takes the MUSB over; NSH then runs on CDC/ACM, `CONFIG_NSH_USBCONSOLE`) | `sta206x_usbcon.c` |
| `/dev/fb0` | 480x272 RGB565 framebuffer (upstream `fb_register`) | `nuvi_fb.c` (shared) | same |
| `/dev/input0` | touchscreen (upstream upper half); `TSIOC_SETCALIB` / `TSIOC_GETCALIB` take `int32_t[6]`: `x = (c0*X + c1*Y + c2) >> 16`, `y = (c3*X + c4*Y + c5) >> 16` (X/Y raw ADC) | `mt3351_touch.c` | `sta206x_touch.c` |
| `/dev/tsinject` | write: `t X Y [MS]` tap (default 80 ms), `s X1 Y1 X2 Y2 [MS]` swipe (default 300 ms), `d X Y` down, `m X Y` move, `u [X Y]` up | `mt3351_touch.c` | `sta206x_touch.c` |
| `/dev/backlight` | read: level `0..100`; write: a number, `off`, `on` | `mt3351_backlight.c` | `sta206x_backlight.c`; also `lcdoff` / `lcdon` (LCD controller power) |
| `/dev/power` | read: one text line (below); write: text commands (below) | `mt3351_power.c` | `sta206x_power.c` |
| `/dev/audio0` | write 16-bit signed LE mono PCM (blocks while the ring is full); `PCMIOC_SETRATE` `_AUDIOIOC(0x70)` (48000/44100/32000/24000/22050/16000/12000/11025/8000, default 16000), `PCMIOC_SETVOL` `_AUDIOIOC(0x71)` (0..100, default 50), `PCMIOC_DRAIN` `_AUDIOIOC(0x72)`; powers down 1.5 s after the last data | `mt3351_pcm.c` (on-chip DAC) | `sta206x_pcm.c` (PL080 DMA -> MSP0 I2S -> BC5 codec; needs the BC5 up); adds `PCMIOC_CALL` `_AUDIOIOC(0x73)` (1 = hand the codec to a phone call, 0 = back) |
| `/dev/garmin` | GARMIN FAT32 volume, mounted at `/mnt/garmin`; writable only with `CONFIG_MT3351_EMMC_WRITE` / `CONFIG_STA206X_MNAND_WRITE`, every write range-checked in the driver | `mt3351_emmc.c` | `sta206x_mnand.c` |
| whole device, read-only | `/dev/mmcblk0` | `mt3351_emmc.c` | `/dev/mnand0` (`sta206x_mnand.c`) |
| `/dev/fwupdate` | region 0x0e self-update: write appends a `.nvu` to the RAM buffer; `FWUIOC_RESET` `_BOARDIOC(0x40)`, `FWUIOC_CHECK` `0x41`, `FWUIOC_INSTALL` `0x42` (arg `FWU_REAL`=0 / `FWU_TEST`=1); 1390 also `FWUIOC_LOADRAM` `0x43`; read = status line | `mt3351_emmc.c` | `sta206x_mnand.c` |
| `/dev/usbdrive` | write `1` = sync, unmount, export to the PC; `0` = take back, remount; read `"ON SD\n"` | `nuvi52_composite.c` (composite CDC/ACM + MSC: LUN 0 microSD, LUN 1 GARMIN) | `nuvi1390_usbdrive.c` (`home` build: MSC-only `1209:0003` on demand, console gone until `0`; `SD` always 0) |
| `/dev/gps0` / `/dev/gps` | **not shared**, see section 5 | `mt3351_gps.c` | `sta206x_gps.c` |
| `/dev/mmcsd0` | microSD, mounted at `/mnt/sd` | `mt3351_sdcard.c` | none |
| `/dev/emmctail` | unused eMMC tail (raw write-test area) | `mt3351_emmc.c` | none |
| `/dev/bc5`, `/dev/btvm` | BlueCore5 status line / raw RoadTunes VM messages | none | `sta206x_bc5.c` ([nuvi1390_bluetooth.md](nuvi1390_bluetooth.md)) |
| `/dev/crash` | last crash record; write `assert`/`hang`/`taskhang` (tests), `clear` | none | `sta206x_crash.c` |

`/dev/power` read line. The launcher parses the leading fields with
`sscanf("bat_mv=%d bat_pct=%d ext=%d chg_ma=%d key=%d presses=%lu longs=%lu")`, so their order is ABI:

```text
bat_mv=N bat_pct=N ext=0|1 chg_ma=N key=0|1 presses=N longs=N raw_mv=N low=N [board-specific fields]
```

`presses` counts short presses (released < 1 s), `longs` holds that reached 1.5 s; `low=N` = seconds until the
low-battery shutdown, 0 = none.

| | nüvi 52 | nüvi 1390 |
|---|---|---|
| extra fields | `CONFIG_MT3351_CHARGER`: `chg= why= chg_s= chg_now_ma= bat_now= ntc= vbus= chg_set_ma=`; `CONFIG_MT3351_BATGAUGE`: `soc_mah= cap_mah= load_ma=` | `chg= why= chg_s= mv10=` (0.1 mV, 16-sample mean) `wfi=0|1` |
| write commands | `off`; `sim MV` / `sim 0` (test: pretend battery at MV); charger builds: `chgma N`, `cap N` (300..900 mAh, gauge), `hang S`, `nokick S` (tests) | `off`; `wfi 0|1` (idle WFI at run time); anything else is accepted and ignored |
| charger | software-controlled (`CONFIG_MT3351_CHARGER`) | read-only decode; the loader programs the PMIC charger. The PMIC driver refuses writes to the forbidden registers with `-EPERM` |
| low-battery shutdown | smoothed voltage below the threshold for a while -> countdown -> sync -> watchdog reset (powers off on battery) | below 3300 mV for 30 s -> 15 s countdown -> `board_power_off()` |
| `off` on USB power | restarts the unit | the loader restarts the unit |

`/dev/fwupdate` status line (`fwu_dev_read` in both drivers):

```text
state=STATE len=N version=V done=N total=N written=N unchanged=N err=E sector=S bootable=0|1
```

`state`: `empty`, `loading`, `loaded from RAM` (1390), `ready`, `checking test area`, `writing`, `verifying`,
`done`, `bad: ...`, `FAILED: ...`. `bootable=0` means sector 0 of the target was invalidated and not yet rewritten:
after a failed `FWU_REAL` the loader will not boot region 0x0e (it stays in USB update mode by itself; recover
with the preboot flasher, [recovery.md](recovery.md)).

USB identities seen by the host:

| State | nüvi 52 | nüvi 1390 |
|---|---|---|
| preboot loader | `091e:0003` | `091e:0003` |
| monitor, or NuttX on the vendor console | `1209:0001` | `1209:0002` |
| NuttX composite device (CDC/ACM NSH + MSC) | `1209:0002` (`nuvi52:usbdrive`, `usbnsh`) | `1209:0002` (`nuvi1390:usbdrive`) |
| NuttX USB drive mode | MSC LUNs of the composite device | `1209:0003` (`nuvi1390:home`) |

The 52's composite device and the 1390's monitor share `1209:0002`: `tools/nuvimon.py --device auto` treats any
`1209:0002` as a 1390. For a 52 running `usbdrive`, talk to NSH via `/dev/ttyACM*` (or `tools/nuvi52/nuvid.py`).

## 5. Applications

All apps are NSH builtins under `apps/examples/`. Per-board behaviour is selected at build time:

- Kconfig: `EXAMPLES_NUVIGPS` depends on `MT3351_GPS || STA206X_GPS`, `EXAMPLES_NUVIBT` on `STA206X_BC5`; the
  launcher compiles tiles in only when the app is enabled (`#ifdef CONFIG_EXAMPLES_NUVIGPS` / `_NUVIBT`).
- Makefile file selection: `nuvigps/Makefile` builds `gps_sta.c gps_sta_meas.c gps_state.c` when
  `CONFIG_STA206X_GPS=y`, otherwise `gps_proto.c` + `gps_dsp.S`.
- One board check: `nuvihome/fwu.h` picks `FWU_FILE` by `CONFIG_ARCH_BOARD_NUVI1390`; `NVU_HWID` and `FWUIOC_LOADRAM`
  come from the board's `include/board.h` (`fwu.c` uses `#ifdef FWUIOC_LOADRAM`).
- At run time only by tolerating absent fields (e.g. no `mv10=` in the 52's `/dev/power` line; the power test then
  uses `bat_mv`).

| App (command) | What | Notes |
|---|---|---|
| `nuvinit` (init entry) | `CONFIG_INIT_ENTRYPOINT="nuvinit_main"`: `task_create("home", ...)`, then `nsh_main()` | NSH on a USB console starts only when a PC opens it, so NSH cannot start the launcher |
| `nuvihome` (`home`) | LVGL 9 launcher | below |
| `nuvigps` (`gps`) | GPS service + CLI: `gps start [rawfile]`, `gps replay FILE [speed]`, `gps sim [LAT LON [ALT]]` (default: Greenwich), `gps stop`, `gps` (status), `gps sats`, `gps logcheck [file]` | status output prints the current fix: filter before sharing. Run the service as a task (the launcher does): a pthread dies with the NSH command |
| `nuvibt` (`bt`, 1390) | RoadTunes VM service (`bt_vm.c`, task `btvm`) + CLI: `bt [status]`, `mon [secs]`, `raw OP [W..]`, `on`, `off`, `mute on|off`, `pairsave`, `audio on|off`, `dial NUMBER`, `answer`, `reject`, `end`, `vol 0..15` | output and `btlog.txt` contain phone names/numbers: private |
| `nuvitools` (`prof`, `snap`; 52) | `prof [SECS]`: report of the tick profiler ring at `0x11e00000`; `snap`: RLE + base64 screenshot of the visible framebuffer to the console | hard-coded 52 addresses and no Kconfig board dependency: do not enable on the 1390 |
| `nuvipaint` (`paint`) | finger painting on raw `/dev/fb0` + `/dev/input0` | demo / touch check without LVGL |

`gps_nav.c` is the shared least-squares solver (`gnav_feed`, `gnav_subframe`, `gnav_solve`, `gnav_sim`). The 52
front end `gps_proto.c` downloads the DSP image (`gps_dsp.S` `.incbin`s `blobs/nuvi52/gps_dsp.bin`) over `/dev/gps0`
and frames the binary measurement packets. The 1390 front end `gps_sta.c` boots the coprocessor through `/dev/gps`,
converts measurement blocks in `gps_sta_meas.c` and keeps warm-start state in `gps_state.c`. Protocols:
[nuvi52_gps.md](nuvi52_gps.md), [nuvi1390_gps.md](nuvi1390_gps.md).

| | `/dev/gps0` (52, `mt3351_gps.c`) | `/dev/gps` (1390, `sta206x_gps.c`) |
|---|---|---|
| read / write | raw UART1 bytes (58.5 MHz UART clock) from/to the GPS core; read blocks up to 100 ms, then returns 0 (`O_NONBLOCK`: `-EAGAIN`); RX drained from the 1 kHz tick | none |
| ioctls | `GPSIOC_POWER` `_BOARDIOC(0x60)` (0 off, 1 on), `GPSIOC_BAUD` `0x61` (0 = 38400, 1 = 115200), `GPSIOC_STATS` `0x62` | `GPSIOC_BOOT` `0x50` (load + start images A and B), `GPSIOC_RPC` `0x51` (`struct gps_rpc_s`), `GPSIOC_STOP` `0x52` |

### Launcher (`home`)

One LVGL program in `apps/examples/nuvihome/`, one source file per screen or service:

| File | What |
|---|---|
| `nuvihome_main.c` | start, main loop, running programs from the drive |
| `launcher.h` | what the files share: screen size, variables and functions, grouped by the file that owns them |
| `ui.c` | new screen, back to Home, timers that end with their screen, message box, tile buttons |
| `settings.c`, `settings_ui.c` | the values, their file and the time zone; the Settings screen |
| `sound.c`, `power.c`, `diag.c` | clicks and volume; power key, screen on/off, low battery, power menu; slow-redraw reports |
| `home.c`, `apps.c` | Home screen; Apps screen, wrappers for the screens below, names for `home NAME` |
| `files.c`, `files.h`, `wavplay.c` | Files with text and picture viewer; its WAV player |
| `gps_screen.c`, `globe.c` | receiver on/off/simulated, GPS screen; globe drawing |
| `paint.c`, `touch.c`, `sysinfo.c`, `widgets.c`, `music.c` | one screen each (`touch.c`: touch test and calibration) |
| `usbdrive.c`, `update.c` | USB drive mode (not on the 350 and 200); software update screen |

The other files there are screens of their own (`tides.c`, `weather.c`, `webcams.c`, `phone.c`, `powertest.c`, ...). A new
screen: write `open_NAME()` in its own file, declare it in `launcher.h`, add the file to `Makefile` and a tile to
`g_apps[]` in `apps.c`.

- Home screen: clock/date/GPS state, tiles GPS (if built), Phone (if `nuvibt`), Apps, Settings.
- Apps: Paint, Files, LVGL demo, Power test.
- Settings pages: Display, Sound, GPS, Network, Touch (Calibrate), Storage (USB drive, Update), Battery, About.
- Power key: short press = screen off/on; long press = power menu (Power off, Screen off, Restart, Cancel).
- Update (Settings -> Storage): shown only if `fwu_find()` finds a valid header in `/mnt/media/FWU_FILE` or
  `/mnt/sd/FWU_FILE`; refuses to start without external power; on success renames the file to `.nvu.done` and
  restarts after 5 s.

| Console command | Effect |
|---|---|
| `home` | start the launcher (one instance; a second `home X` hands `X` to the running one) |
| `home NAME` | open a screen by name or prefix: `gps`, `phone`, `apps`, `settings`, `system`/`about`, `paint`, `files`, `calibrate`, `touch`, `demo`/`widgets` |
| `home /mnt/garmin/dir/pic.png` | open Files in that folder and show the picture |
| `home rundown`, `home rundown:start`, `home rundown:stop` | battery run-down test: open / start / stop |
| `home powertest`, `home powertest:N`, `home powertest:stop` | power-test screen / start at once with N min per phase / stop |
| `home fwu status|check|test|install [FILE|ram]` | update CLI (`fwu.c`); runs as its own task, launcher or not |

"Restart" (power menu, and the automatic restart after an on-device update) calls `boardctl(BOARDIOC_RESET, 0)`.
On the 52 that is a watchdog reset and boots the installed image. On the 1390 it is the warm restart into the m5
copy in RAM, which stays in the monitor; use NSH `reboot 9` to boot the installed image there.

### Folders: the same names on every unit

Programs use two folders and never ask which unit they run on. The board start-up code provides them with
`nuvi_folders(settings, media)` (`nuttx/arch/arm/src/common/nuvi_folders.c`):

| Folder | For | 52, 1390 | 350 | 200 |
|---|---|---|---|---|
| `/mnt/cfg` | settings and small state | link to `/mnt/garmin` | link to `/mnt/sd` | its own LittleFS volume in flash; link to `/mnt/sd` if that volume does not mount |
| `/mnt/media` | everything else: music, pictures, plugins, programs, logs, updates | link to `/mnt/garmin` | link to `/mnt/sd` | link to `/mnt/sd` |

- The links are entries in the NuttX pseudo file system (`CONFIG_FS_LINKS`, selected by the boards). They hold only a
  name, looked up at each open, so they may point at a volume that is not mounted (yet): opening a file then fails with
  `ENOENT`. They do not keep a volume busy, so USB drive mode can still unmount it.
- `/mnt/garmin` and `/mnt/sd` are the real mount points. They keep their names for the PC tools, the shell and the
  drivers (`crash.txt`, `.bt_pair.bin`, the 350's and 200's clock file).
- Settings are read from `/mnt/cfg`, then from `/mnt/sd`: the card is the fallback on the 52, and holds the older file on
  the 200.
- A new board: mount the volumes, call `nuvi_folders()`, `select FS_LINKS` in `boards/Kconfig`. The apps need no change.

`tools/folders_test/run.sh OUTDIR` tests this on the PC with the NuttX simulator: FAT on a RAM disk, through the links and
through the real paths, with volumes missing, inserted late, busy and unmounted.

### Files on the GARMIN drive (`/mnt/garmin`; 350, 200: the SD card)

| File | Written by | Content |
|---|---|---|
| `nuvi52.cfg` (200: `nuvi200.cfg`; in `/mnt/cfg`, fallback `/mnt/sd`) | `settings_write()` in `settings.c`: writes `nuvi52.new`, unlinks the old file, renames (FAT rename does not replace); `settings_load()` falls back to `nuvi52.new` | text lines: `brightness N`, `volume N`, `indoor 0|1`, `gpssim 0|1`, `screenoff MIN`, `units 0|1`, `utcoff MIN`, `batcap N` (52 gauge, 300..900), `calib a b c d e f` |
| `utcoff` (or `/mnt/sd/utcoff`) | `tools/nuvi52/nuvi.py settime` | minutes local - UTC; imported into `nuvi52.cfg` by the launcher |
| `nuvi52_update.nvu` / `nuvi1390_update.nvu` | the PC (USB drive mode) | staged update; `.nvu.done` after a successful on-device install |
| `gpslog.txt`, `gpslog.old` | `gps_sta.c` (1390) | GPS session log: **contains fixes, private** |
| `.gps_state.bin` | `gps_state.c` (1390) | warm-start state including the last position: **private** |
| `.bt_pair.bin` | `sta206x_bc5.c` (`bt pairsave`) | Bluetooth link keys: **private** |
| `btlog.txt` | `bt_vm.c` | VM message log: **private** |
| `crash.txt` | `sta206x_crash.c` | appended crash records (console tail: review before sharing) |
| `rundown.txt`, `rundown.old` | `rundown.c` | battery run-down log ([testing_and_debugging.md](testing_and_debugging.md)) |
| `powerlog.txt` | `powertest.c` | power-test log ([testing_and_debugging.md](testing_and_debugging.md)) |

## 6. Self-update and crash recovery (summary)

`.nvu` = 64-byte header (`NUVIUPD1`, HWID, payload size, payload CRC32, version, header CRC32) + a complete region
0x0e image. `/dev/fwupdate` re-checks everything in RAM, invalidates sector 0 of the region, writes the other
sectors (skipping identical ones), writes sector 0 last and reads everything back. Tools, modes and safety rules:
[flashing_and_updates.md](flashing_and_updates.md).

1390 crash/hang path (`sta206x_crash.c`, `CONFIG_STA206X_WDOG`): an assert/panic copies the console tail into the
crash record and boots region 0x0e from flash like `reboot 9`; an 8 s SP805 watchdog in interrupt-only mode (FIQ,
never its reset output) does the same for hangs. The next boot appends the record to `/mnt/garmin/crash.txt`.

## Drivers shared by both units

These live in `nuttx/arch/arm/src/common/`. A fix there reaches both units, so build and test both.

| File | What | What stays per chip |
|---|---|---|
| `musbdev.c`, `musbdev_regs.h` | USB device controller driver | `musbdev_port.h`: base address, IRQ, timer, endpoint and FIFO sizes |
| `nuvi_fwupdate.c` | `/dev/fwupdate`: file checks, install steps, status | `struct nuvi_fwu_ops_s` in `mt3351_emmc.c` / `sta206x_mnand.c`: sector access, **the write window**, the boot loader's image check |
| `nuvi_crash.c` | crash record, `/dev/crash`, `/mnt/garmin/crash.txt` | `mt3351_crash.c` / `sta206x_crash.c`: how hangs are caught and how the unit restarts |
| `nuvi_touch.c` | touch polling, lift-off filter, calibration, `/dev/input0`, `/dev/tsinject` | `mt3351_touch.c` / `sta206x_touch.c`: reading the panel |
| `nuvi_fb.c` | `/dev/fb0` | `NUVI_FB_*` in `chip.h` |
| `nuvi_folders.c` | `/mnt/cfg` and `/mnt/media` (section 5; also 350 and 200) | the board's `*_appinit.c` says where they point |

`tools/fwupdate_test/run.sh OUTDIR` runs the update code on the PC with both units' settings, a simulated card, injected
read/write faults and damaged files. Run it after every change to `nuvi_fwupdate.c` or to a unit's `g_fwu_ops`.
