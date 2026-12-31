# Testing and debugging

Everything here runs from the host over USB, or on the host alone. Before any test that keeps a unit busy for a
long time (battery runs, soak tests) state the duration and how to stop it early.

Privacy when sharing output: never paste GPS coordinates or raw GPS logs with fixes (`gps` status, `gpslog.txt`,
`test_nav` on real logs), Bluetooth addresses, phone names or numbers (`bt`, `btlog.txt`), link keys
(`.bt_pair.bin`), or unit serials / unit IDs (`probe_loader.py` logs, some console output). Filter first.

## 1. `tools/nuvimon.py`

Host side of both monitors and of the NuttX vendor console. Device selection: `--device 52|1390|auto` (or
`NUVIMON_DEVICE`); `auto` picks `1209:0002` -> 1390 profile, else `1209:0001` -> 52, and exits if both are present.
Caution: a 52 running the composite `usbdrive`/`usbnsh` build is also `1209:0002` (CDC/ACM, not the vendor
protocol): do not use `nuvimon` for it.

```text
nuvimon.py OP [ARGS] [--device 52|1390|auto] [--width 1|2|4] [--interval S] [--count N] [--seconds S]
                     [--force] [--addr ADDR] [--send LINE]... [--send-after S]
```

| OP | Needs | What |
|---|---|---|
| `version` | monitor | print the `V` string |
| `peek ADDR...` | monitor | 32-bit reads; addresses outside the known-good regions need `--force`; `0x20000000..0x7fffffff` refused (52 bus hang) |
| `dump ADDR LEN [--width]` | monitor | hex dump |
| `watch ADDR... [--interval 0.25] [--count 40]` | monitor | poll addresses, `^` marks changes |
| `heartbeat [--seconds 10]` | monitor | print heartbeat packets with the timer value |
| `touch [--interval] [--count]` | 52 monitor (`T`) | raw X/Y/Z1/Z2, pen state, PSTAT registers |
| `irq [--count] [--interval]` | 52 monitor (`I`) | interrupt statistics |
| `run PROG.bin [--addr A] [--seconds 10] [--send LINE] [--send-after 5]` | monitor | upload to RAM (52: `W`, 52-byte packets; 1390: `L` stream), compare CRC, `X`, print program output; reconnects if the program re-enumerates USB; `--send` types lines into the console after `--send-after` s, 3 s apart. Default address = start of the RAM window (52 `0x10800000`, 1390 `0x01000000`) |
| `console` | NuttX on the vendor console | interactive terminal, Ctrl-] quits |
| `nsh "CMD" [--seconds S]` | NuttX on the vendor console | send one line, print everything that arrives within `--seconds` (default 10, shared with the other ops; the docstring's `3` is only an example) |
| `reboot` | 1390 monitor (`R`) | SP805 reset. **Never after NuttX has run** on that boot (unit goes dark until the power key). The 52 monitor has no `R`: the command gets no reply and returns silently |

Note: the module docstring still describes the old read-only 52 monitor; the table above follows the code.

## 2. RAM testing from the monitor (no flashing)

1. Get the unit into its monitor: at power-on, cancel the countdown (hold the power key for 2 s
   from the countdown on, or touch the screen and choose the USB monitor in the menu) or just send any `nuvimon` command during the countdown. From a running
   NuttX: 52 `reboot bootloader` (or `tools/nuvi52/nuvi.py reboot`); 1390 `reboot` (warm restart, stays in m5).
2. Run the image:

   ```bash
   python3 tools/nuvimon.py run nuttx/nuttx.bin --device 1390 --seconds 30
   python3 tools/nuvimon.py run baremetal/nuvi52/ramprog/tonetest.bin --device 52
   ```

3. NuttX started this way runs only from RAM; a reset or power cycle returns to the installed image. On the 1390,
   stay in m5 between runs with NSH `reboot`; do not use `nuvimon reboot`.

NuttX builds that take the USB controller over (52 with `CONFIG_MT3351_USBDEV`, 1390 `usbdrive`) re-enumerate under
a different interface; `nuvimon run` then loses the output (it only reconnects to the same VID:PID).

## 3. USB console

| Unit / build | Console | Host side |
|---|---|---|
| 1390 `home`, `lvgl`, `nsh` | vendor interface `1209:0002` | `nuvimon.py console`, `nuvimon.py nsh "CMD"` |
| 52 `lvgl`, `nsh` | vendor interface `1209:0001` | same |
| 52 `usbdrive`, `usbnsh`; 1390 `usbdrive` | CDC/ACM `1209:0002` -> `/dev/ttyACM*` | any serial terminal; NSH starts its session after the host sends Enter |

The console drops data on large outputs (a `cat` of a multi-MB file over NSH returns a fraction of it): copy big
files through USB drive mode instead.

nüvi 52 helper pair:

- `tools/nuvi52/nuvid.py &` owns the 52 console (vendor `1209:0001`, or the first `ttyACM` whose device is
  `1209:0002`), appends everything to `captures/console.log` with host timestamps, and listens on
  `$XDG_RUNTIME_DIR/nuvid.sock` (`send TEXT`, `release`, `claim`, `status`). One instance.
- `tools/nuvi52/nuvi.py` (needs `nuvid`):

| Command | What |
|---|---|
| `sh "CMD" [-w SECS]` | run an NSH command, print the new console output (waits for `nsh>`, max 10 s) |
| `tap X Y [MS]`, `swipe X1 Y1 X2 Y2 [MS]` | synthetic touch via `/dev/tsinject` |
| `snap [OUT.png]` | screenshot (below) |
| `prof [SECS]` | profiler report with function names (below) |
| `log [N]` | last N lines of `captures/console.log` (default 40) |
| `run IMG [CMD...]` | `nuvid release` -> `nuvimon run IMG` -> `claim` -> send CMDs (e.g. `"home &"`) |
| `reboot` | NSH `reboot bootloader`: watchdog reset, stay in the monitor |
| `settime` | set the unit's clock to UTC from the PC and write the PC's UTC offset to `/mnt/garmin/utcoff` |
| `stage FILE.nvu [--as NAME] [--force]`, `fwu status|check|test|install [FILE]` | updates, see [flashing_and_updates.md](flashing_and_updates.md) |

Since `nuvid` holds the device, use `nuvi.py run` (or `release` first) instead of calling `nuvimon` directly.

## 4. USB drive mode

The unit exports its GARMIN volume as USB mass storage; NuttX unmounts it meanwhile (NuttX and the PC never have
the volume at the same time). Start: Settings -> Storage -> USB drive, or NSH `echo 1 > /dev/usbdrive`; stop:
eject on the PC (the 1390 takes the volume back by itself, `eject_worker` in `nuvi1390_usbdrive.c`) or `echo 0 > /dev/usbdrive`. `cat /dev/usbdrive` = `ON SD`.
It fails with `EBUSY` while a file on the volume is open (e.g. a GPS log being written).

| | nüvi 52 (`usbdrive`) | nüvi 1390 (`home`) |
|---|---|---|
| USB | composite `1209:0002`: LUN 0 microSD, LUN 1 GARMIN | MSC-only `1209:0003`; the console is gone until mode 0 |
| host | e.g. a `user` fstab entry for `/dev/disk/by-id/usb-nuvi52_nuvi52_NuttX_0101-0:1` (see `nuvi.py`) | desktop automount / `udisksctl mount` |

`tools/nuvi1390/msctest1390.py [--vid 0x1209] [--pid 0x0003] [--lba N] [--chunk 64] [--count 16] [--readonly]
[--eject]` exercises the 1390 MSC path at user level: reads sectors, writes back exactly the bytes it read
(idempotent), re-reads and compares, and prints throughput. It detaches `usb-storage` itself; do not run it while
the volume is mounted on the host.

## 5. Screenshots

| Method | Unit | How |
|---|---|---|
| `nuvi.py snap OUT.png` | 52 (`nuvitools` built) | NSH `snap` prints the visible framebuffer as `SNAP 480 272`, one `row:base64(RLE)` line per row, `SNAPEND`; `tools/nuvi52/nuvisnap.py LOG OUT.png` decodes the last block (a damaged row stays black). Create `captures/dbg/` first if you use the default output path |
| `tools/nuvi52/fbsnap.py OUT.png` | 52, NuttX built with `CONFIG_MT3351_FBSNAP_SEC=N` | the kernel copies the screen to `0x11100000` (header `"FBSN"`) N s after boot; after a watchdog reset (e.g. `CONFIG_MT3351_WDT_AUTORESET`) the monitor reads it back with `D`. `fbsnap.py OUT.png --raw ADDR` reads a headerless 480x272 RGB565 buffer instead |
| `nuvimon.py dump` of the framebuffer | both, from the monitor | 52 `0x11d40000`, 1390 `0x03f80800`; 480x272x2 bytes, convert with `tools/rgb565png.py` (expects raw `.rgb565` files) |
| `home NAME` | both | open a screen directly before taking the shot |

## 6. Profiler (52)

The tick ISR samples the interrupted PC and task into a ring at `0x11e00000` (`mt3351_timerisr.c`). NSH
`prof [SECS]` (default 5) prints the CPU share per task and the hottest PCs of the last SECS; `nuvi.py prof [SECS]`
runs it, saves the output to `captures/dbg/prof.log` and resolves the PCs with
`tools/nuvi52/nuviprof.py LOG [ELF]` (`arm-none-eabi-addr2line` on `nuttx/nuttx`, so the ELF must be the build
that is running). `ps` CPU% over-charges tasks that wake on the tick; prefer `prof`.

## 7. Crash capture (1390) and post-mortem RAM

1390 (`CONFIG_STA206X_WDOG`, in `nuvi1390:home`):

- An assert/panic prints its dump to the console ring; `board_crashdump()` copies the ring tail into the crash
  record at `0x03d80000` and `board_reset(10)` boots region 0x0e from flash. A hang (no kick of the 8 s SP805
  interrupt-mode watchdog: IRQs off for good, runaway high-priority thread, interrupt storm) writes a `watchdog`
  record via FIQ and does the same.
- Next boot, after `/mnt/garmin` is mounted, the record is appended once to `/mnt/garmin/crash.txt`.
- `cat /dev/crash` = last record. Test triggers: `echo assert > /dev/crash`, `echo hang > /dev/crash` (IRQ-off
  hang), `echo taskhang > /dev/crash` (priority-255 spin); `echo clear > /dev/crash` forgets the record. The test
  triggers really crash the unit: only use them while watching it.

Stuck launcher (both units): the launcher writes `alive 120` to `/dev/crash` every few seconds. If it stops for 120 s
although the task still exists, the kernel records what it was waiting for (and which task holds that lock) and
restarts the unit. The watchdog above cannot see this case, because the rest of the system still runs. A self-update that
is being written is never interrupted. `alive 0` cancels. A plugin that blocks the launcher for 120 s also triggers it.
Tested on both units with `alive 1` (forced expiry); a real freeze of the launcher has not been seen yet.

52: DRAM survives the watchdog reset (except `0x10f00000..0x110000ff`), so after a crash + reset into the monitor
the RAM logs can be dumped: NLOG console ring at `0x11c00000`, USB driver log at `0x11f00000` (`'ULOG'` header,
layout in `arch/arm/src/mt3351/Kconfig`), gauge state at `0x11ef0400`. `CONFIG_MT3351_WDT_KEEPALIVE` resets the
unit if interrupts stop for 10 s; `CONFIG_MT3351_WDT_AUTORESET=N` resets after N s regardless (bring-up aid).

## 8. GPS without the sky

| Tool | Where | What |
|---|---|---|
| `gps sim [LAT LON [ALT]]` | on the unit (NSH) | simulated receiver; default Greenwich. The launcher's `gpssim` setting does the same indoors. The system clock is never set from the simulator |
| `gps replay FILE [speed]` | on the unit | feed a raw log recorded with `gps start FILE` through the decoder without hardware |
| `tools/gpsnav_host/test_nav` | host | `make -C tools/gpsnav_host`; `test_nav -` runs the solver on a simulated receiver at Greenwich and prints fixes and satellite az/el; `test_nav LOG.bin [every]` replays a raw 52 capture (prints positions: private if the log is real). Running it without an argument crashes (no argument check) |
| `tools/nuvi1390/gpssim/sim1390 CAPTURE.bin` | host | `make -C tools/nuvi1390/gpssim`; synthesizes the 1390 coprocessor's measurement blocks and subframes from real broadcast ephemerides in a local raw capture (not in git) and runs the real `gps_sta_meas.c` + `gps_nav.c`; prints only errors. Requires the capture argument |
| `tools/nuvi1390/gpssim/replay1390 gpslog.txt [--since-convention] [--drain-tick] [--warm] [--stale]` | host | replays a unit's `gpslog.txt` through the same code; prints statistics only, never coordinates. `--warm` replays again with the saved warm-start state, `--stale` ages it 5 h (must reproduce the cold result) |

Background and results: `tools/nuvi1390/gpssim/README.md`, [nuvi1390_gps.md](nuvi1390_gps.md),
[nuvi52_gps.md](nuvi52_gps.md).

## 9. 1390 power test (Apps -> Power test)

The 1390 has no current sensor, so the load is estimated from the battery's discharge (`powertest.c`).

- Phases: A baseline (screen on, GPS on, WFI idle on), B WFI off, C GPS off, D backlight off, E backlight + LCD
  controller off, F minimal (dark, LCD off, GPS off), W 2 min warm-up ("unplug USB now", not analysed).
- A round is `A x A x A x A x A x` with B..F in a new random order, 10 phases x `phase_min` (Start button: 10 min ->
  100 min per round). It repeats until the kernel's low-battery shutdown (below 3300 mV for 30 s, then 15 s) turns
  the unit off: a full run from a charged battery takes several hours; one round gives a first estimate.
- Start: the Start button, or NSH `home powertest:N` (N min per phase). Stop: the power key, or
  `home powertest:stop`. Touches are swallowed for the whole test.
- Log: `/mnt/garmin/powerlog.txt`, one `t=... ph=... cyc=... pt=... mv=...` line per 30 s (mean of six 5 s readings
  of `/dev/power` `mv10`), `# phase start/end`, `# step ... pre= post=` (voltage just before and 10 s after each
  switch), `# stop`. Opened and fsync'd per line, so it survives the power-off. Any external power marks the phase
  invalid. Fetch it through USB drive mode (the console truncates large files).

Analysis:

```bash
python3 tools/nuvi1390/powerlog1390.py powerlog.txt [--cap 1250] [--settle 120] [--min-points 6] [--per-phase]
```

How to read the output:

- **Neighbour slope ratios are the reliable numbers.** Each feature phase is compared with the A phases right
  before and after it (within 1 h). Neighbours share the state of charge, so the open-circuit curve's dV/dQ cancels:
  the ratio of mV/h slopes is the current ratio, and `saving` = 1 - ratio.
- **Absolute mA are approximate** (the tool says +-30 % at best): they come from a coarse mV -> % curve (same table
  as `sta206x_power.c`) and an assumed capacity `--cap` (default 1250 mAh). All currents scale with C/1250; the
  relative savings do not.
- **Voltage steps give relative loads**: a load change dI moves the battery voltage by dI x R_int at the switch.
  The tool fits R_int (least squares through the origin) to the phases that have both estimates and converts the
  mean steps to mA. ADC resolution is 5.86 mV/LSB with 16 samples per reading, so steps below ~2 mV are noise.
- `--settle` drops the first seconds of each phase (the voltage needs time after a load step); phases with fewer
  than `--min-points` 30 s points, the W phase and invalid phases are skipped.

### Battery run-down test (all units, Settings -> Battery)

Measures the real battery curve (`rundown.c`). Charge to full, open Settings -> Battery -> Run-down test, tap Start, unplug USB.
Screen and GPS stay on until the battery is empty (hours). Time counts from unplugging; the power key or Stop ends it.
Console: `home rundown`, `home rundown:start`, `home rundown:stop`.

- Log: `rundown.txt` on the GARMIN drive or SD card, without a card in `/mnt/cfg` (nuvi 200). One line per 30 s:
  `t=<s on battery> mv=<30 s mean> n= last= pct= ma= load_ma= temp=`; `-` = the unit cannot measure it. `ma` is measured
  on the 350, `load_ma` is an estimate on the 52. The previous log is kept as `rundown.old`.
- With this steady load, the charge at a voltage is the time left until the last line, divided by the total time.
- The percentages shown by the units come from generic lithium-ion curves; none has been checked with a full run yet.

## 10. Checklist: validating a new image

Do this for the first image from a new tree, toolchain, or config change on either unit.

Build and package:

1. Correct board in `.config` (`CONFIG_ARCH_BOARD`), clean rebuild if the config changed (stale app objects).
2. Monitor bundle built from this `nuttx.bin`; note the image sha256 (`mkboot1390.py` / monitor Makefile print it).
3. `mkupdate.py --info FILE.nvu` says `OK` for the right HWID.

RAM test (nothing written):

4. `nuvimon run nuttx/nuttx.bin` from the monitor; boot log clean, NSH answers (`uname -a`, `free`, `ps`).
5. Launcher draws, touch hits where tapped (Settings -> Touch), backlight levels, sound (Settings -> Sound).
6. `cat /dev/power` plausible (battery mV, `ext` toggles when USB is unplugged/plugged).
7. GARMIN mounted read-write (`ls /mnt/garmin`, settings saved and reloaded), USB drive mode on and off.
8. GPS: `gps sim` gives a fix on the GPS screen; outdoors (if possible) a real cold start.
9. 1390: `bt` shows the service up and the BC5 linked; a phone call if a paired phone is at hand.

Update path:

10. Check mode on the unit (52 `nuvi.py stage` / `fwu check`; 1390 `nuvupdate1390.py FILE.nvu`).
11. Test mode (`FWU_TEST`) passes.
12. Install with the pinned sha256; watch the reboot: boot screen -> countdown (5 s) -> NuttX ->
    launcher. `home fwu status` / `cat /dev/fwupdate` shows `bootable=1`.
13. Power-cycle once and confirm a cold boot from flash (1390: also confirm the launcher's version in Settings ->
    Storage).
14. 1390: `cat /dev/crash` and `crash.txt` show no new record after a soak of normal use.
15. Record version + sha256 of the installed image.

If anything fails: [recovery.md](recovery.md).
