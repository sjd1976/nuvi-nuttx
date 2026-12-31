# nüvi 52 NuttX drivers (`nuttx/arch/arm/src/mt3351`)

One section per driver or subsystem. For each: files, Kconfig, device node and ABI, hardware registers, invariants,
gotchas, how to verify. The memory map, boot chain and board configs are in [nuvi52.md](nuvi52.md).
Items marked *(bring-up notes)* were not re-verified against the current code.

Common facts:

- Every driver is polled or tick-driven. Only two interrupts are used: **IRQ 39** (GPT ch1 tick) and **IRQ 8** (USB,
  only with `CONFIG_MT3351_USBDEV`). There is no DMA, and FIQ is unused on the 52.
- Timeouts use the free-running GPT ch2 counter at `0x8002a068` (914,062 Hz, ~1.094 µs per tick, 32-bit wrap
  ~78 min). The pattern is `t = getreg32(0x8002a068); while (getreg32(0x8002a068) - t < n)`.
- Drivers are registered from `board_late_initialize()` in `boards/arm/mt3351/nuvi52/src/nuvi52_appinit.c`, in this
  order: fb, touch, power, pcm, gps, backlight, procfs mount, eMMC (+ mount `/mnt/garmin`), microSD (+ mount
  `/mnt/sd`), `/dev/usbdrive`. Power and PCM are always built and registered.
- Text-based device nodes collect a full line before acting, because NSH `echo` writes word by word. `/dev/power`
  needs `\n`; `/dev/tsinject` takes `\n` or `;`.

| Node | Driver | Kconfig |
|---|---|---|
| `/dev/console` (monitor endpoints) | `mt3351_usbcon.c` | (always, unless `MT3351_USBDEV`) |
| `/dev/ttyACM0` on the host, NSH USB console | `musbdev.c` + NuttX CDC/ACM | `MT3351_USBDEV`, `CDCACM` |
| `/dev/fb0` | `nuvi_fb.c` | `MT3351_FB`, `VIDEO_FB` |
| `/dev/input0`, `/dev/tsinject` | `mt3351_touch.c` | `MT3351_TOUCH`, `INPUT` |
| `/dev/backlight` | `mt3351_backlight.c` | always |
| `/dev/power` | `mt3351_power.c` | always; `MT3351_CHARGER`, `MT3351_BATGAUGE` |
| `/dev/audio0` | `mt3351_pcm.c` | always (needs `SCHED_HPWORK`) |
| `/dev/gps0` | `mt3351_gps.c` | `MT3351_GPS` |
| RTC (`up_rtc_*`) | `mt3351_rtc.c` | `RTC`, `RTC_DATETIME` |
| `/dev/mmcblk0`, `/dev/garmin`, `/dev/emmctail`, `/dev/fwupdate` | `mt3351_emmc.c` | `MT3351_EMMC`, `MT3351_EMMC_WRITE`, `MT3351_FWUPDATE` |
| `/dev/mmcsd0` | `mt3351_sdcard.c` | `MT3351_SDCARD` |
| `/dev/usbdrive` | `boards/.../nuvi52_composite.c` | `USBDEV_COMPOSITE` + `USBMSC_COMPOSITE` |

---

## 1. CPU start-up, cache and MMU (`mt3351_mmu.c`, `arm_nommuhead.S`, `arm_cache.S`)

- The core is ARM1136J-S. NuttX selects `ARCH_ARM1136J` but **not** `ARCH_USE_MMU` (`arch/arm/Kconfig`): NuttX stays
  a flat no-MMU build. `mt3351_mmu_enable()` (`CONFIG_MT3351_DCACHE`) only turns on the MMU so that the D-cache can be
  used. Without the MMU, ARMv6 treats every data access as uncached.
- Page table: 4096 x 1 MB sections, VA == PA, ARMv6 descriptors (`XP` = c1 bit 23), all domains = manager (no
  permission faults), branch prediction on.
  - `0x10000000-0x11bfffff`: normal, write-back (`0xc0e`)
  - `0x11c00000-0x11ffffff`: normal, non-cacheable (`TEX=001`, `0x1c02`)
  - everything else: strongly ordered (MMIO, ITCM at 0, boot ROM)
- The table is a 16 KB-aligned array in `.bss`. It is set up from `mt3351_earlyinit()` before any other C code that
  matters.
- `arm_cache.S`: under `CONFIG_ARCH_ARM1136J` the ARM926 "test and clean" loop (`mrc p15,0,pc,c7,c14,3`) is replaced
  by `c7,c10,0` (clean all) / `c7,c14,0` (clean and invalidate all) + `c7,c10,4` (drain). The ARM926 form is
  UNDEFINED on ARM11, so never reintroduce it in shared code.
- `mt3351_dcache_clean_all()`: call it before anything that must reach DRAM before a reset. `up_systemreset()` and the
  FBSNAP code already call it.
- I-cache: enabled by the monitor and left on. Vectors live in ITCM (never cached), so copying vectors needs no
  I-cache maintenance. An I-cache invalidate after the vector copy hung the first NuttX boots (it works in the
  monitor). The cause is not understood, so do not add one there.
- Measured effect: LVGL benchmark 8 FPS without the cache, 48 FPS with cache + 1 kHz tick + `LV_DEF_REFR_PERIOD=16`
  *(bring-up notes)*.
- **Invariant:** only the LCD scan-out and the audio block read RAM on their own. Both buffers are in the
  non-cacheable window. A new hardware buffer must go there too, or you must manage the cache by hand.

## 2. Interrupts (`mt3351_irq.c`, `arch/arm/include/mt3351/irq.h`)

CIRQ at `0x80022040`:

| Offset | Function |
|---|---|
| `+0x00` / `+0x04` | write 1 = enable IRQ 0-31 / 32-63 |
| `+0x08` / `+0x0c` | write 1 = disable IRQ 0-31 / 32-63 |
| `+0x20` / `+0x24` | sensitivity *(bring-up notes)* |
| `+0x38` | pending IRQ number in bits 5:0, bit 8 = none |
| `+0x3c` | write the IRQ number = EOI |

- `up_irqinitialize()` disables all 64 sources first (the loader leaves IRQ 39 enabled), acks pending timer status,
  copies `_vector_start.._vector_end` to address 0 (ITCM bank 0) and enables CPU IRQs (FIQ stays masked).
- `arm_decodeirq()` reads `+0x38` and dispatches, then writes the EOI after the handler. `arm_ack_irq()` is empty on
  purpose.
- `NR_IRQS = 64`. Named: 8 USB, 39 GPT tick. Listed but unused: 1 (near LCD/clock), 10 (probably RTC), 47 (probably
  touch). IRQ 3 = GPS UART1 *(bring-up notes; used by `mt3351_gps.c`)*. 5 = debug UART3 and 55 = audio *(bring-up
  notes)* are not used.
- Address 0 is real memory (ITCM). The copy loop hides the null pointer from the optimiser
  (`__asm__("" : "+r"(zero))`). Keep that trick in any code that writes to `0x0`, and build bare-metal code with
  `-fno-delete-null-pointer-checks`.

## 3. System tick and debug hooks (`mt3351_timerisr.c`)

GPT block `0x8002a000`: `+0` IRQ enable (bit 0 = ch1), `+4` status, `+8` ack (write-1-to-clear). Channel 1 at
`+0x10`: CON, CLK (bits 5:4 source, 2 = 58.5 MHz; bits 2:0 prescale 2^p), COUNT `+0x18`, COMPARE `+0x1c`.
Channel 2 count at `+0x68` (prescale 6 -> 914,062 Hz).

- Tick = 58.5 MHz / (COMPARE + 1). `TICK_COMPARE = 58,500,000 / TICK_HZ - 1`. **After you change COMPARE, write
  CON = `0x13`** to restart the count. Otherwise it runs on to the 32-bit wrap (~73 s) before the next interrupt.
- The tick ISR, in order: heartbeat square 8 every 32 ticks (fbdbg); FBSNAP (`CONFIG_MT3351_FBSNAP_SEC`: copies the
  visible screen to `SNAP_BASE = 0x11100000` with header `"FBSN"`, ticks, `272<<16|480`, source, then cleans the
  D-cache); `mt3351_gps_poll()` (drains UART1); watchdog feeding (`WDT_KEEPALIVE`: every second; `WDT_AUTORESET > 10`:
  until N-10 s); profiler sample; ack; `nxsched_process_timer()`; `mt3351_usbcon_poll()`.
- Profiler: always on. Every tick stores (interrupted PC, pid) into a 64K-entry ring at `0x11e00000` (header
  `"PROF"`, n, idx). NSH `prof [s]` (`apps/examples/nuvitools/prof_main.c`) reports per-task shares and hot PCs.
  `tools/nuvi52/nuviprof.py` resolves names. Tasks that run synchronously with the tick (touch) are invisible to it.
  `ps` CPU% (`SCHED_CPULOAD_SYSCLK`) over-charges tick-synchronous tasks: the touch thread shows ~9 % while its
  measured busy time is ~0.006 % *(bring-up notes)*.
- **Invariant:** with `CONFIG_MT3351_GPS` the tick must be 1 kHz (`USEC_PER_TICK = 1000`). Anything that runs long in
  the tick ISR, or keeps IRQs off for more than ~1 ms, loses GPS bytes.

## 4. Watchdog and reset (`mt3351_reset.c`, `mt3351_usbcon.c`)

RGU at `0x80003000`: MODE (key `0x22 << 8`, bit 0 enable, bit 3 IRQ mode = keep 0; the enable bit reads back 0),
`+4` LENGTH = `(n << 5) | 8` with n x 15.6 ms (n = 64 is ~1 s, max ~32 s), `+8` RESTART = `0x1971`.

- `up_systemreset()`: IRQs off, D-cache clean, length 1 tick, enable, spin. The unit is back in the monitor in ~2 s.
  DRAM survives, except `0x10f00000-0x110000ff`.
- `board_reset(status)` (`CONFIG_BOARDCTL_RESET`, NSH `reboot`): status 3 (`reboot bootloader`) first writes the STAY
  marker at `0x11ef0000`, so the monitor does not autoboot.
- `CONFIG_MT3351_WDT_KEEPALIVE`: 10 s watchdog armed in `mt3351_earlyinit()` and fed once per second from the tick.
  It catches a dead tick (IRQs off, crash, panic). It does **not** catch a deadlocked task while interrupts still run.
- `CONFIG_MT3351_WDT_AUTORESET=N` (bring-up aid, mutually exclusive with KEEPALIVE): reset after N s no matter what.
  Combine it with `FBSNAP_SEC` for unattended boot tests.
- **On battery, a watchdog reset powers the unit off** (the power latch is released). On USB power it restarts.
  `/dev/power` `off` relies on this (code comment; on-battery behaviour *(bring-up notes)*).

## 5. Console over the monitor's USB endpoints (`mt3351_usbcon.c`)

Used when `CONFIG_MT3351_USBDEV` is **off** (`nsh`, `lvgl`).

- The monitor has already enumerated `1209:0001`. This driver keeps the EP1 bulk pair, polls the MUSB from the tick
  ISR (no USB IRQ), and still answers EP0 requests (GET_DESCRIPTOR, SET_ADDRESS, SET_CONFIGURATION, GET_STATUS). A host
  bus reset therefore re-enumerates correctly.
- Output (`up_putc`, `/dev/console` writes): bytes go into the 256 KB ring `"NLOG"` at `0x11c00000` (header: magic,
  size, head, sent, dropped; data at `+0x100`). The tick sends at most one 64-byte packet per tick: `'o' 0 0 0` + up
  to 60 bytes, so ~60 KB/s at 1 kHz. **Printing never blocks.** If the host is not reading, the oldest data is
  counted as dropped. The monitor's own `print()` blocks up to 1 s per packet with IRQs off. Using it for the console
  made the system freeze whenever no PC was reading, which is why the ring exists.
- Input: raw bytes from EP1 OUT go into a 256-byte ring, and readers wake on a semaphore. NSH wants LF; the host tools
  convert CR to LF.
- `mt3351_earlyfault()`: called by `mt3351_earlyvec.S` for exceptions before NuttX installs its vectors. It prints
  through the monitor's `print()` (still valid at that point), paints square 14 red and halts.
- Host side: `tools/nuvimon.py console|nsh`, `tools/nuvi52/nuvid.py`.

## 6. USB device controller (`musbdev.c`, `musbdev_regs.h`, board `nuvi52_composite.c`)

Kconfig: `MT3351_USBDEV` (selects `USBDEV`), `MT3351_USBDEV_FLATREGS` (default off; flat endpoint window `+0x100`
**not known to exist**), `MT3351_USBDEV_DISCONNECT_MS` (100), `MT3351_USBDEV_ENUMWDT` (off),
`MT3351_USBDEV_LOGADDR` (`0x11f00000`), `MT3351_USBDEV_LOGSIZE` (64 KB).

- Mentor MUSB, PIO only, **full speed only**, single-buffered 64-byte FIFO slots: EP0 at 0, OUT n at
  `64 + 128(n-1)`, IN n at that + 64. Endpoints 1..4 are usable in each direction. The structure follows
  `arch/risc-v/src/mpfs/mpfs_usb.c`, with register handling in the Linux musb style.
- Endpoint CSRs are accessed through INDEX + the indexed window at `+0x10`, always with IRQs off (the ISR changes
  INDEX). Write-zero-to-clear bits are written as 1 in every read-modify-write unless the code means to clear them.
- EP0 defers ServicedRxPktRdy ("ackpend"), so a class driver's data or STALL can be attached to the SETUP's
  acknowledge.
- Take-over (`arm_usbinitialize()` -> `mt3351_hw_takeover()`): sets `g_mt3351_usbdev_owned` (from then on
  `mt3351_usbcon.c` never touches the MUSB), soft-disconnects (`POWER.SOFTCONN = 0`), clears enables, FADDR, FIFOs and
  toggles, and reads the three read-to-clear interrupt registers. The class driver's pull-up reconnects at least
  `DISCONNECT_MS` later, and the host re-enumerates.
- ISR (IRQ 8): **always read INTRUSB, INTRTX and INTRRX.** All three are read-to-clear, and this MUSB raises the IRQ for
  endpoint events even when the enables are 0. Handles reset (class disconnect + endpoint reset), resume, EP0,
  EP1..4 TX/RX, suspend and disconnect. **Storm guard:** more than 20,000 interrupts in 1 s disables IRQ 8 for good.
- Logging after the take-over: `up_putc`/syslog go to the text ring at `LOGADDR + 0x1100`. Driver events
  (`code << 24 | data`, with a GPT2 timestamp) go to the event ring at `LOGADDR + 0x20` (512 entries), magic
  `0x474f4c55` at `+0`. Dump both through the monitor after a watchdog reset.
- `ENUMWDT`: restarts if the host has not configured the device 20 s after the class driver registered. Leave it off
  for standalone use, because on battery every restart is a power-off.
- Composite (`nuvi52_composite.c`, `usbdrive` config, `1209:0002`, IAD): CDC/ACM (EP1 OUT bulk, EP2 IN interrupt,
  EP3 IN bulk) + mass storage (EP4 IN + EP4 OUT). **Gotcha:** `cdcacm_get_composite_devdesc()` leaves `classobject`
  NULL. The board must set `cdcacm_classobject` / `cdcacm_uninitialize`. Otherwise `composite_initialize()` calls
  address 0, which re-enters `__start` (trapped at `0x11f01060`).
- MSC LUNs: LUN 1 = `/dev/garmin` (read-only by default), LUN 0 = microSD (empty until drive mode).
  `CONFIG_USBMSC_REMOVABLE` and the patched TEST UNIT READY (medium not present / unit attention after a bind) let the
  host see media changes (commit "fs/fat, usbdev/usbmsc ..." in the `nuttx` submodule).
- `/dev/usbdrive`: write `1` = drive mode. It unmounts `/mnt/garmin` and rebinds LUN 1 read-write (only with
  `EMMC_WRITE`), and unmounts `/mnt/sd` and binds it as LUN 0. If a file is open, the unmount fails with `-EBUSY` and
  that medium is not exported. Write `0` = rebind and remount both. Read = `"<on> <sd>\n"`. **The PC and NuttX must
  never have the same FAT mounted read-write at the same time.** That is why drive mode unmounts first. The launcher
  pauses GPS while in drive mode.
- There is no `board_usbmsc_eject()` on the 52. A host eject does not leave drive mode.
- Verify: `lsusb` shows `1209:0002`; the host sees the GARMIN LUN (`/dev/disk/by-id/usb-nuvi52_nuvi52_NuttX_0101-0:1`);
  run `tools/nuvi52/nuvi.py stage` as a round-trip test.

## 7. Framebuffer (`nuvi_fb.c`) and boot squares (`mt3351_fbdbg.c`)

- `/dev/fb0`: 480x272, `FB_FMT_RGB16_565`, stride 960, one plane, no panning, no vsync. `up_fbinitialize()` takes
  the controller's layer-0 address (`0x80130020`) if it lies within `0x11c00000..0x12000000`, otherwise
  `0x11d40000`, and clears the buffer.
- LCD controller `0x80130000`: `+0` control (bits 1/2 = layers *(bring-up notes)*), layer n address `+0x20 + 8n`,
  stride `+0x24 + 8n`. Timing, pixel clock and panel power are set up by Garmin's boot block. The port writes only
  the layer-0 address and stride (monitor). If you need a second layer or a different buffer, keep it in the
  non-cacheable window.
- LVGL uses this framebuffer directly (`LV_USE_NUTTX`, fbdev). The LVGL patch
  `0001-nuttx-fbdev-use-virtual-framebuffer-offset` lives in `apps/graphics/lvgl`.
- `mt3351_fbdbg(step, rgb565)` (`CONFIG_MT3351_FBDBG`, default y): paints 24x20 squares along the top (steps 0..15
  row 1, 16..31 row 2) **directly at `0x11d40000`**, and records steps outside 8/12/13 at `0x11f01080` (colour per
  step) and `0x11f010c0` (last 16 as `seq << 8 | step`). Steps >= 32 are recorded only (checkpoints 40..50 come from
  `nx_start` / `clock_initialize` via `CKP()`). Step meanings are the comments at each call site; for example 1
  yellow irq init, 2 green vectors, 3 cyan timer, 4 magenta serialinit, 5 grey late init, 14 red early exception,
  16..22 USB init / composite / register / bind, 24 bus reset, 27 red enum watchdog, 28/29 SD / late init done.
- Verify: `fb` example, or `nuvi.py snap`. The screen must not show a vertical shift (wrong stride) or colour swap.

## 8. Backlight (`mt3351_backlight.c`)

PWM block `0x8002b000`: `+0` enable (bit n = channel). Channel n at `0x8002b010 + 0x40n`: CON (bits 14:9 = pattern
length - 1 = 63), `+0x20` / `+0x24` = 64-bit pattern; duty = number of one bits. The boot block leaves both channels
enabled in 64-bit pattern mode. **The driver writes only the pattern words** (`0x8002b030/34`, `0x8002b070/74`).

| Channel | Frequency | Meaning |
|---|---|---|
| ch0 | 100 Hz | brightness duty: 0 bits = LEDs off, 64 = full |
| ch1 | 100 kHz | inverted LED current limit: more one bits = less current (64 = off) |

- Level 0..100 (default 37): levels 0..50 move ch0 exponentially from 1/64 to 64/64 with ch1 at 60 %; levels 50..100
  lower ch1 linearly from 60 % to 11 % (about 2.2x brighter). The curve is our own, not a copied table.
- `/dev/backlight`: read `"NN\n"`; write `NN`; `off` (ch0 = 0, level kept); `on` (restore). `mt3351_backlight_set()`
  is also called by the power driver.
- The battery gauge estimates backlight current from these pattern registers. If you change the encoding, update
  `gg_load_ma()` in `mt3351_power.c`.
- Pin mux `0x8000170c = 9` and clock gate bit 10 are set by the boot block *(bring-up notes)*. RAM test:
  `baremetal/nuvi52/ramprog/bltest.c`.

## 9. Touch (`mt3351_touch.c`)

AUXADC/touch block `0x80034000`: `+0x3c` command (`ch << 4`; X = 5, Y = 1, Z1 = 3, Z2 = 4), `+0x40` control
(bit 0 start/busy, bit 1 pen down), `+0x44` 10-bit result. A conversion is ready when GPIO 54 (`0x36`, X) or GPIO 57
(`0x39`, Y/Z) goes high (input bank `0x80002410`).

- Kernel thread `touch` (priority 100, 2 KB stack) polls every 10 ms. A sample is X, Y, X, Y. It is accepted only if
  both pairs agree within `TS_TOL = 20` raw counts and the pen is still down. A value of 8 needed hard presses.
- Lift-off filter (`TS_DELAY = 1`): a sample is reported only after one more good sample follows. On pen-up the held
  sample is dropped, which removes the noisy lift-off readings. The cost is one sample (10 ms) of latency.
- Calibration: `x = (a*X + b*Y + c) >> 16`, `y = (d*X + e*Y + f) >> 16`, clamped to 0..479 / 0..271.
  `TSIOC_SETCALIB` / `TSIOC_GETCALIB` take `int32_t[6]`. The compiled-in default is one unit's own 5-point fit. Every
  unit should run Settings -> Touch -> Calibrate (`home calibrate`). The launcher stores the result as
  `calib a b c d e f` in `nuvi52.cfg`. Raw X grows left to right, raw Y top to bottom.
- `/dev/tsinject` (write-only, for automated tests): `t X Y [MS]` tap (default 80 ms), `s X1 Y1 X2 Y2 [MS]` swipe
  (default 300 ms, 10 ms steps), `d X Y`, `m X Y`, `u`. Samples go through the same `touch_event()` path as the pen.
  After a screen rebuild, leave ~1 s between injected taps *(bring-up notes)*.
- The ADC block is shared with the battery readings (section 11). Both drivers take the mutex `g_mt3351_adclock`. Never
  use a critical section here: a conversion can take up to ~10 ms, and that long without interrupts loses GPS bytes.
- Verify: `tc` example or `home touch`. `nuvimon.py touch` (monitor `T` command) shows raw X/Y/Z1/Z2 without NuttX.

## 10. eMMC, GARMIN volume and self-update (`mt3351_emmc.c`)

Kconfig: `MT3351_EMMC` (read), `MT3351_EMMC_WRITE` (GARMIN volume + tail), `MT3351_FWUPDATE` (depends on
`EMMC_WRITE`).

MSDC host 0 `0x8002e000`:

| Offset | Register |
|---|---|
| `+0x00` | MSDC_CFG: bits 31:28 mode (1 = PIO); bit 3 = controller reset |
| `+0x04` | MSDC_STA: bit 0 FIFO full, bit 1 FIFO empty, bit 14 clear |
| `+0x08` | interrupt status (read-to-clear) |
| `+0x0c` | data FIFO |
| `+0x10` | pin status |
| `+0x20` | SDC_CFG: bits 11:0 block length |
| `+0x24` | SDC_CMD: 6:0 cmd, 9:7 response type, 12:11 data (1 single / 2 multi), 13 write, 14 stop, 10 ID timing |
| `+0x28` / `+0x2c` | SDC_ARG / SDC_STA (bit 0 cmd busy, bit 1 data busy) |
| `+0x30..` | RESP0..3 |
| `+0x40` / `+0x44` | CMD / DATA status: bit 0 done, bit 1 timeout, bit 2 CRC |

- The loader leaves the card initialised: RCA 1, `tran` state, sector addressing, 512-byte blocks. The driver never
  re-initialises it. Every access starts with CMD13 and requires state `tran` (4).
- **Command whitelist in `emmc_cmd()`**: CMD13, CMD17, plus (with `EMMC_WRITE`) CMD24 and CMD12. CMD24 is refused with
  `-EPERM` outside `[118784, 7733248)`, unless the self-update window `[13824, 118776)` is open. Everything else is
  refused. This is the lowest layer. Every caller (FAT, MSC, fwupdate) goes through it.
- Reads: PIO, 128 words, 3 retries per sector, 1 s timeouts, ~2.4 MB/s *(bring-up notes)*. Unaligned buffers go
  through a bounce buffer.
- Writes (single block):
  1. **Reset the controller (MSDC_CFG bit 3 pulse) before every write.** After any read, the data path otherwise
     silently drops CPU FIFO writes and the card stays in `rcv`. Doing it only before the first write was not enough.
  2. Set MSDC_CFG to `(cfg & 0x0fddffff) | 0x10000000`: PIO, bits 17 and 21 clear, the same as the SD host.
  3. CMD24, R1 checked against `0x62d80000`; 128 words; data done (3 s); restore CFG; CMD13 until READY_FOR_DATA in
     `tran` with no bits 23..19 (2 s).
  4. Read back and compare (3 read attempts).
  - On failure: reset if data is still busy, then CMD13. If the card is not in `tran`, CMD12 and poll until ready.
  - The stock firmware's GDMA path (`0x80023900`) stalled after 4 words and is not used.
- Post-mortem records (non-cacheable, survive a watchdog reset): `0x11ef0100` `"EMWD"` last-write record (step 1..7,
  `0x10` = ok, ret, R1, status registers, timings) and the write log at `0x11ef0200` (16 x sector, ret; index at
  `0x11ef01fc`). **NuttX FAT does not propagate a failed sector write from `close()`/`sync()`**: `echo > file` can
  report success while the file stays empty. Check syslog (`emmc: write of sector N failed`) or the write log.
- Devices: `/dev/mmcblk0` (whole device, mode 0444, writes `-EROFS`); `/dev/garmin` (sector 118784.., 0666 with
  `EMMC_WRITE`, else 0444); `/dev/emmctail` (sector 7633632.., test device). Without `EMMC_WRITE` the write method
  still exists and returns `-EROFS` without touching hardware, because FAT needs a write method to mount. The board
  mounts `/mnt/garmin` with `MS_RDONLY` in that case.
- `BIOC_FLUSH` is a no-op (no write cache).

### `/dev/fwupdate` (`CONFIG_MT3351_FWUPDATE`)

ABI in `boards/arm/mt3351/nuvi52/include/board.h`. The update file (`.nvu`, made by `tools/mkupdate.py --device 52`)
is `struct nvu_header_s` (64 bytes: `"NUVIUPD1"`, header size 64, HWID 1613, payload size, payload CRC32 (zlib),
version[32], flags 0, header CRC over bytes 0..59) followed by the region 0x0e image.

| Operation | Effect |
|---|---|
| `write()` | append to the RAM buffer `0x11200000..0x11afffff` (9 MB max, outside the heap) |
| `FWUIOC_RESET` | empty the buffer |
| `FWUIOC_CHECK` | header magic/size/CRC, HWID, exact length, payload size (even, >= 256, fits), payload CRC, and the **loader's boot check** (`0xa55a` at `[+4]`, `LEND` at `[+0x10]`, HWID `0x064d` at `[+8]`, base `0x10032000`). Nothing is written before this passes |
| `FWUIOC_INSTALL FWU_REAL` | region at 13824: (1) invalidate sector 0 (all `0xff`), so a power cut leaves a non-bootable region and the loader falls back to USB recovery; (2) write sectors 1..n-1, skipping identical ones; (3) write sector 0 last; (4) read back everything. Two write attempts per sector |
| `FWUIOC_INSTALL FWU_TEST` | the same at sector 96000 (an unused part of region 0x0e), only if that area is erased or already holds this image |
| `read()` | `state=... len= version= done= total= written= unchanged= err= sector= bootable=` (`bootable=0` = sector 0 is currently invalid) |

- The write window is open only during the updater (`fwu_begin()`..`fwu_end()`) under the driver mutex. While an install runs, every other
  operation returns `-EBUSY`.
- The launcher (`apps/examples/nuvihome/fwu.c`) looks for `nuvi52_update.nvu` in `/mnt/media` (= `/mnt/garmin`), then `/mnt/sd`. The UI
  requires USB power and blocks Home/Restart during the install, and it renames the file to `.done` afterwards. The
  CLI `home fwu ...` does not check for USB power.
- A power cut during an install leaves region 0x0e unbootable. Recovery is the corner-hold loader
  ([nuvi52.md](nuvi52.md) section 5). Prefer USB power, and always run `test` first.

## 11. Power key, battery, charger and gauge (`mt3351_power.c`)

Kernel thread `power` (priority 100), 20 ms loop: power key every pass, battery every 1 s, charger every 500 ms.

Registers:

| Register | Meaning |
|---|---|
| `0x80061420` PSTAT | bit 0 power key (0 = pressed), bit 3 external (USB) power, bit 13 deeply discharged, bit 12 pre-charge range, bits 15/2/1 faults |
| `0x80061428` PSTAT2 | bits 1:0 == 2 or 3: pause charging for this pass |
| `0x80061378` CHGCON | bit 1 enable, bits 8:5 current code 0..9 = 50/88/150/225/300/450/650/800/900/1000 mA. Write sequence with IRQs off: `0x80061418` = 0, `0xaf26`, write CHGCON, 0. A system reset clears the enable bit |
| `0x80061414` | charger watchdog: kick `0xa250`, `0xa250`, ~115 µs, `0xa251`; stop `0xa256`. It does **not** stop charging when not kicked (150 s live test, *bring-up notes*) |
| AUXADC `0x80034000` | GPIO 53 low (DOUT `0x80002310` bit 21), wait ~56 µs, clear `+0/+4/+8`, set bit ch in `+4`, wait for `+0xc` bit 0 clear (10 ms timeout), raw = `+0x10 + 4ch` & 0x3ff, GPIO 53 high. mV = (2800 raw + 512) / 1023. ch0 x1 pack thermistor, ch6 x2 battery, ch7 x2 other side of the 0.2 ohm sense resistor, ch8 x5 USB voltage |

- Power key: short press = released after 40 ms..1 s (`presses++`); long press = held 1.5 s (`longs++`, counted while
  still held). There is no key interrupt. The launcher polls `/dev/power` every 100 ms: a short press toggles the
  screen, a long press opens the power menu.
- Battery voltage: 4-sample average, ~32 s exponential filter, held for 30 s after plug/unplug. Without the gauge,
  the percentage comes from a generic Li-ion curve and only moves the physically plausible way (down on battery; up
  on USB at <= 1 % per 30 s).
- Low battery: on battery, a filtered voltage in 2000..3450 mV for 30 s starts a 15 s countdown (`low=N`), then
  `sync()`, backlight off and a watchdog reset (= off on battery). Plugging in or recovery cancels it. Below 2000 mV
  counts as "no battery".
- `/dev/power` write `off`: the same power-off at once. On USB this restarts the unit. The launcher instead shows an
  "Off" screen on USB power and powers off for real on unplug.

### Charger (`CONFIG_MT3351_CHARGER`, `CONFIG_MT3351_CHARGER_MA` default 450)

Each 500 ms pass requires USB 4.0..6.0 V, thermistor 484..1481 mV (≈ 0..45 °C *(bring-up notes)*), no PSTAT fault
bits and no PSTAT2 pause. Otherwise state `pause` with `why=usb_voltage|temperature|status|flag`.

| State | Rule |
|---|---|
| `pre` | PSTAT bit 13 or 12: 50 mA. Fault after 30 min (`pre_timeout`). Gauge set to 0. A pack whose protection switch opened (reads ~0-1 V) only recovers if software enables this |
| `charge` | code from `CHARGER_MA`, rounded down to the steps, max code 5 = 450 mA; `chgma N` changes it at run time. Fault after 8 h (`total_timeout`) |
| `full` | running averages (8 passes) >= 4150 mV and < 45 mA for 30 s. Recharge after 10 passes in a row below 4000 mV |
| `fault` | > 4250 mV three times with less than 60 s between them (`over_voltage`; each one stops the charger at once, state `pause`), or > 700 mA for 3 s (`over_current`), or a timeout. Latched until USB is unplugged |
| `off` | no USB power; all timers reset |

- ADC readings are the average of the middle two of four samples: single samples can be far off. After changing this code
  run `tools/charger_test/run.sh OUTDIR` (the real code against a simulated cell, on the PC).
- Guard: every `chg_on()` restarts a 5 s NuttX watchdog. If the power thread stalls, the timer callback switches the
  charger off from interrupt context (`guard=` counts trips). The 10 s hardware keepalive covers a dead system.
- The charge current reading is (sense - battery) x 5 (0.2 ohm). It is only meaningful in normal charging, because
  pre-charge bypasses the sense resistor.
- Test hooks: `nokick S` (skip charger-watchdog kicks), `hang S` (stall the thread; the guard must cut in),
  `sim MV` (pretend to be on battery at MV; `sim 0` ends it).

### Gauge (`CONFIG_MT3351_BATGAUGE`, default y, depends on the charger)

- Counts charge in mA·s. On USB the measured charge current x 0.97 goes in (50 mA in pre-charge). On battery the
  discharge cannot be measured (the sense resistor is in the charge path only), so it is **estimated**:
  110 mA base + backlight (60 mA at level 50, scaled by the ch0 duty and the ch1 limit) + 35 mA when GPIO 60 (GPS) is
  on + 40 mA while audio plays (`mt3351_pcm_busy()`). These constants are estimates.
- Anchors: pre-charge or the low-battery shutdown = 0; the transition to `full` = capacity. Charge counted from empty
  to full, or used from full to empty, teaches the capacity (50 % blend, clamped to 300..900 mAh, default 600).
- On battery, after 30 s settling, the count is nudged towards the charge implied by the IR-compensated voltage
  (`v + load x 0.37 ohm`), at most 0.5 %/min (5 %/min when more than 25 % apart). The displayed % moves by at most
  1 per 10 s.
- State `"GAUG"` with a checksum lives at `0x11ef0400` and survives a watchdog reset, not a power cut. The learned
  capacity persists through the launcher (`batcap` in `nuvi52.cfg`, restored with `cap N`).

`/dev/power` read (one line): `bat_mv bat_pct ext chg_ma key presses longs raw_mv low`, then with the charger
`chg why chg_s chg_now_ma bat_now ntc vbus chg_set_ma chgcon guard`, then with the gauge `soc_mah cap_mah load_ma`.
The launcher parses the first fields with `sscanf`. Append new fields at the end of the line.

## 12. Audio (`mt3351_pcm.c`)

- `/dev/audio0` (write-only): 16-bit signed little-endian **mono** PCM. `ioctl(PCMIOC_SETRATE = _AUDIOIOC(0x70), hz)`
  takes 48000, 44100, 32000, 24000, 22050, 16000 (default), 12000, 11025 or 8000 (rate codes 0..8).
  `PCMIOC_SETVOL = _AUDIOIOC(0x71)` takes 0..100 (default 50, 0 = mute). `PCMIOC_DRAIN = _AUDIOIOC(0x72)` waits for
  the queue to empty, at most 6 s. The same ABI exists on the 1390.
- Hardware: the audio block plays a RAM ring by itself. Channel 0 at `0x8004b000`: `+0` start, `+4` end, `+8` read
  pointer, `+0x10` rate code | bit 5 mono | bit 6 16-bit, `+0x14` channel volume (`0xe38` here), `+0x18` IRQ period.
  `+0x100` bit 0 global + bit 4 channel enable, `+0x200` bit 0 DAC, `+0x204` bits 9:4 digital gain. Analog L/R gain
  and mute at `0x80061200`; power-up sequence over `0x8006110c`, `0x80061204..0x8006120c`. Clock gates 45/46/51
  (`0x86000` -> `0x80001344` on, `0x80001324` off). Speaker amplifier = GPIO 47, active high.
- Ring: 32 KB at `0x11dd0000` (non-cacheable). A 10 ms HPWORK item follows the read pointer and zeroes played data,
  so an underrun plays silence instead of looping old audio. After 1.5 s without data it powers everything down.
  `write()` powers up on demand, blocks (5 ms sleeps) while the ring is full, and skips ahead 1 KB after an underrun.
  The audio IRQ (55) is not used.
- Volume curve (our own): 1..19 raise the digital gain from `0x10` to `0x1f`; 20..100 keep `0x20` and raise the
  analog gain 0..8.
- Shutdown order: amplifier off first, then the block, so the speaker does not pop.
- Requires `CONFIG_SCHED_HPWORK`. RAM test: `baremetal/nuvi52/ramprog/tonetest.c`. On the unit: `home` Settings ->
  Sound -> test chime, or play a WAV from Files.

## 13. GPS UART (`mt3351_gps.c`)

- `/dev/gps0` is a raw byte pipe to the GPS core on UART1 `0x80026000`. Registers (32-bit stride): RBR/THR/DLL `+0`,
  IER/DLM `+4`, FCR/EFR `+8`, LCR `+0xc`, MCR `+0x10`, LSR `+0x14`, HIGHSPEED `+0x24`, sample count `+0x28`,
  sample point `+0x2c`. **UART clock = 58.5 MHz.**

| Baud | Setting |
|---|---|
| 38400 | HIGHSPEED 2, DLL `0x7d`, DLM 1 (58.5 MHz / (4 x 381)) |
| 115200 | HIGHSPEED 3, DLL 2, DLM 0, `+0x28 = 0xfd`, `+0x2c = 0x7e` (58.5 MHz / (2 x 254)) |

- `ioctl`: `GPSIOC_POWER = _BOARDIOC(0x60)` (1 = clock gate bit 6 on, 38400, GPIO 60 low 100 ms then high, 20 ms
  wait; 0 = GPIO 60 low); `GPSIOC_BAUD = _BOARDIOC(0x61)` (0 = 38400, 1 = 115200; waits for TX empty, flushes RX);
  `GPSIOC_STATS = _BOARDIOC(0x62)` -> `{rxbytes, overruns, dropped, irqs}`.
- RX: UART1 interrupt (IRQ 3) at 4 bytes in the 16-byte FIFO, plus `mt3351_gps_poll()` in the 1 kHz tick as a safety
  net, into a 16 KB ring. At 115200 baud ~11.5 bytes arrive per ms, so **interrupts blocked for more than ~1 ms still
  overflow the FIFO** (`overruns`). `gps` prints the counters. `interrupts` 0 while bytes arrive means that the
  interrupt never fired or was switched off after 64 empty ones in a row; reception then relies on the tick.
  `read()` blocks for at most 100 ms and then returns 0, so callers can run timers; `O_NONBLOCK` returns `-EAGAIN`.
- TX: polled. 16 bytes per THRE (FIFO empty), mutex-protected.
- The protocol (DSP download, epochs) is in user space: [nuvi52_gps.md](nuvi52_gps.md),
  `apps/examples/nuvigps/gps_proto.c`. The DSP image `blobs/nuvi52/gps_dsp.bin` (32,764 bytes) is built into the app.
  `gps_boot()` refuses an image that is not `0x7ffc` bytes or does not start with `fa 3f`.
- Verified on a unit (2026-12-25): no overruns while drawing on the screen, indoors without a fix.

## 14. RTC (`mt3351_rtc.c`)

- `0x8002c000`. Key bytes `a3 57 67 d2` at `+0x04..+0x10` and `0x5a` at `+0x14` mark the RTC as valid. `+0x18` bit 6
  = busy (wait for 0, 100 ms timeout). Binary fields: `+0x1c` year - 2000 (7 bits), `+0x20` month, `+0x24` day,
  `+0x28` weekday, `+0x2c` hour, `+0x30` minute, `+0x34` second.
- Kept in **UTC**. Reads are done twice and retried on mismatch (rollover). Writes: wait for busy to clear, write the
  fields, then `0x5a` into the low byte of `+0x14` (commit). Years 2000..2099 only.
- If the key bytes are missing, `up_rtc_getdatetime()` returns `-EIO` and NuttX starts at `CONFIG_START_*`. The clock
  runs from the main battery while the unit is off; with a dead battery it is lost at every power cut.
- Set it with NSH `date -s`, `tools/nuvi52/nuvi.py settime`, or from GPS time (launcher, see nuvi52.md section 8).
  The RTC IRQ (10) is not used.

## 15. microSD (`mt3351_sdcard.c`)

- MSDC **host 2** at `0x80030000`, clock gate bit 16. Host 1 (`0x8002f000`) never answers on this board, and host 0
  is the eMMC, which this file never touches. Same register layout as section 10, plus `+0x14` IOCON and `+0x70`.
  There is no card-detect, and the card is initialised only at boot (no hot-plug).
- Init: host reset, `CFG = 0x15400061`, PS/IOCON set-up, force 1-bit (4-bit survives a warm restart), ~300 kHz
  (SCLKF 49), CMD0, CMD8 (`0x1aa` echo = v2), ACMD41 loop (HCS), CMD2, CMD3, CMD9 (size), CMD7, CMD16 for SDSC.
- Clock = source / (4 x SCLKF). **IOCON[31:24] must be exactly 2 x SCLKF**; the stock value 7 for SCLKF 1 fails.
  Bus modes are tried fastest first and accepted only if two reads of sector 0 match a reference read taken at
  300 kHz: 4-bit 14.6 MHz (SCLKF 1), 4-bit 3.7 MHz, 1-bit 3.7 MHz. Two all-`0xff` reads are not proof of a working bus.
- Reads: **every sector is read twice.** If the copies differ, up to 5 more reads follow and the majority wins
  (`unstable` counter, syslog warning). Some cards return different data ~1 read in 50 with no CRC or status error.
  Writes: CMD24 single block, R1 mask `0x62d80000`, wait for programming. 3 attempts per sector.
- `/dev/mmcsd0` is the whole card; FAT finds the first MBR partition, and the board mounts it at `/mnt/sd`. **exFAT
  cards must be reformatted as FAT32.** Some no-name cards acknowledge writes and keep nothing *(bring-up notes)*.
- Range check: `blkcnt_t` may be 32-bit, so `start + n` is compared without overflow. FAT once requested sector -1
  at boot and hung.
- RAM test (read-only): `baremetal/nuvi52/ramprog/sdtest2.c`.

## 16. Common FAT / USBMSC changes in the `nuttx` submodule

The commit "fs/fat, usbdev/usbmsc: cache coherence, syncfs, WRMULTIPLE and eject fixes" touches `fs/fat/*` and
`drivers/usbdev/usbmsc*`, and both boards depend on it. Among other things, it contains: mounting write-disabled
media read-only instead of failing; opening 12-character 8.3 names without an LFN entry; TEST UNIT READY / unit
attention for empty or changed LUNs; a WRMULTIPLE overrun fix; `syncfs`; and the `board_usbmsc_eject()` hook (weak
no-op default; the 52 does not implement it). If you rebase onto a newer upstream, re-test drive mode both ways and a
FAT write with read-back.

## Crash log (`mt3351_crash.c`, `common/nuvi_crash.c`, `MT3351_CRASHLOG`)

- **Crash** (assert or panic): the record is saved in RAM at `0x11e90000` (uncached, survives a reset) and the unit restarts.
  `BOARD_RESET_ON_ASSERT=2`: this includes a failed assertion inside an app.
- **Hang** with interrupts off: the hardware watchdog resets the unit after 10 s. The next boot finds the "was running"
  marker at `0x11ef0500` and builds the record from the console log and the last sampled PCs, which survive the reset.
  A reset from the PC looks the same. A thread that spins with interrupts on is not caught.
- The next boot appends new records to `/mnt/garmin/crash.txt` once. `/dev/crash`: read = last record; write `assert` or
  `hang` to test, `clear` to forget it.
