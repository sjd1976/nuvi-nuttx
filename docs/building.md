# Building

Everything builds on a Linux host with the GNU Arm Embedded toolchain. Nothing here talks to a unit; flashing and
updating are in [flashing_and_updates.md](flashing_and_updates.md).

## 1. Host prerequisites

| Need | For | Notes |
|---|---|---|
| `arm-none-eabi-gcc`, `-objcopy`, `-addr2line` | NuttX, monitors, RAM programs, `nuviprof.py` | any recent release (14.x is known to work); NuttX uses `-mcpu=arm1136j-s` (52) / `arm926ej-s` (1390), the bare-metal Makefiles use `-mcpu=arm926ej-s` for both |
| `make`, host `cc` | everything; host tests and `preview` tools use the native compiler | |
| NuttX host deps: `kconfiglib` (`kconfig-conf`), `bison`, `flex`, `gperf`, `genromfs`, `pkg-config` | `tools/configure.sh`, `make` | standard NuttX requirements |
| `python3` + `pyusb` | all USB tools | `pyusb` needs libusb and USB access rights (udev rules in [recovery.md](recovery.md)) |
| `python3` + `Pillow` | `mkfont.py`, `fbsnap.py`, `nuvisnap.py`, `rgb565png.py` | |
| network once | LVGL source archive `apps/graphics/lvgl/v9.2.2.zip` | downloaded on the first LVGL build; `scripts/wt.sh new` copies it into new worktrees |

Clone with submodules; both submodules track branch `nuvi`:

```bash
git clone --recurse-submodules <repo-url> nuvi-nuttx
git -C nuvi-nuttx/nuttx checkout nuvi; git -C nuvi-nuttx/apps checkout nuvi
```

## 2. Vendor blobs (`tools/extract_blobs.py`)

The GPS (both units) and the 1390's Bluetooth/codec need vendor images that are not redistributable. They are cut
from your own official Garmin update file into `blobs/<device>/` (gitignored) and every output is SHA-256-checked.

```bash
python3 tools/extract_blobs.py --device 52                    # downloads the official 4.00 .gcd from Garmin, or:
python3 tools/extract_blobs.py --device 52 --gcd FILE.gcd     #   use a local copy (SHA-256 checked)
python3 tools/extract_blobs.py --device 1390 --gcd FILE.gcd   # HWID 972 sw 6.30 .gcd, NOT the "-MTK" variant
python3 tools/extract_blobs.py --device 1390 --fw SYSTEM.bin  # or an already-unpacked System Software record
# --out DIR overrides blobs/nuvi52 | blobs/nuvi1390
```

| Output | Used by | Missing -> |
|---|---|---|
| `blobs/nuvi52/fw_all.bin` | stock 4.00 region 0x0e image (restore with `flash_52.py`) | nothing in the build |
| `blobs/nuvi52/gps_dsp.bin` | `apps/examples/nuvigps/gps_dsp.S` (`.incbin`, path from `NUVI52_BLOB_DIR`, default `$(APPDIR)/../blobs/nuvi52`); `baremetal/nuvi52/ramprog` `gpsboot.bin` | 52 build with `CONFIG_EXAMPLES_NUVIGPS=y` fails in the assembler |
| `blobs/nuvi1390/fw_02bd.bin` | stock 6.30 region 0x0e image (restore with `flash_1390.py`) | nothing in the build |
| `blobs/nuvi1390/gpsA.bin`, `gpsB.bin` | `sta206x_gps.c` (`.incbin`, `STA206X_BLOB_DIR` in `arch/arm/src/sta206x/Make.defs`) | `$(error CONFIG_STA206X_GPS: GPS images missing ...)` |
| `blobs/nuvi1390/bc5ps.bin` | `sta206x_bc5.c` (`-DSTA206X_BC5_PSFILE`) | optional: the BC5 then runs unconfigured (factory name, no pairing, no Garmin audio tuning) |

`STA206X_BLOB_DIR` is `$(TOPDIR)/../blobs/nuvi1390`, i.e. relative to the `nuttx/` tree in use; in a worktree made
by `scripts/wt.sh`, `blobs/` is a symlink to the main checkout's.

## 3. NuttX

One tree holds one configuration. Switching board or config = `distclean` + `configure`:

```bash
make -C nuttx distclean
(cd nuttx && tools/configure.sh -l nuvi1390:home)        # or nuvi52:usbdrive, ...
make -C nuttx -j"$(nproc)"
arm-none-eabi-objcopy -O binary nuttx/nuttx nuttx/nuttx.bin
```

| Config | Init | What it is |
|---|---|---|
| `nuvi52:usbdrive` | `nuvinit_main` | **shipping 52 build**: LVGL launcher, GPS, composite USB (CDC/ACM NSH + MSC, `1209:0002`), writable GARMIN, charger + gauge, `/dev/fwupdate`, D-cache, `nuvitools`, watchdog keep-alive |
| `nuvi52:usbnsh` | `nsh_main` | LVGL + NSH on CDC/ACM; no GPS/charger/updater |
| `nuvi52:lvgl` | `nsh_main` | LVGL on the monitor's vendor console (`1209:0001`), read-only eMMC, microSD |
| `nuvi52:nsh` | `nsh_main` | minimal NSH + framebuffer + touch + `paint` |
| `nuvi1390:home` | `nuvinit_main` | **shipping 1390 build**: launcher, GPS, Bluetooth/phone (BC5), writable GARMIN, `/dev/fwupdate`, on-demand USB drive (`1209:0003`), crash/hang watchdog (`CONFIG_STA206X_WDOG`, `BOARD_RESET_ON_ASSERT=2`), console on the vendor interface (`1209:0002`) |
| `nuvi1390:usbdrive` | `nuvinit_main` | older variant: composite CDC/ACM + MSC, no GPS/BT |
| `nuvi1390:lvgl` | `nsh_main` | LVGL + writable GARMIN + `/dev/fwupdate`, no GPS/BT |
| `nuvi1390:nsh` | `nsh_main` | minimal NSH + framebuffer + PMIC drivers |
| `nuvi350:home`, `nuvi200:home` | `nuvinit_main` | launcher for the nüvi 350 / 200, started from the SD card or from flash ([nuvi350_200.md](nuvi350_200.md) sections 4 and 5); `tools/nuvi350/mksdimg.py nuttx.bin FOLDER` makes `NUTTX.IMG` / `NUVI200.IMG` for the SD card. A build for one refuses to run on the other |

Check which board a `nuttx.bin` belongs to before bundling it (`grep CONFIG_ARCH_BOARD= nuttx/.config`). Neither
bundler can tell: the 52 monitor Makefile even picks `nuttx/nuttx.bin` up by default.

## 4. Monitors and region 0x0e images

### nüvi 52: monitor v13 with NuttX inside (`baremetal/nuvi52/monitor`)

```bash
make -C baremetal/nuvi52/monitor OS=../../../nuttx/nuttx.bin   # OS is relative to the monitor dir (make -C)
# -> baremetal/nuvi52/monitor/usbdebug.bin (prints its sha256)
make -C baremetal/nuvi52/monitor OS=/dev/null                   # monitor only, no autoboot
```

`OS` defaults to `../../../nuttx/nuttx.bin` if it exists, else `/dev/null` (monitor only). The NuttX binary is
`.incbin`ed by `os_payload.S`, so `usbdebug.bin` depends on it. The image is padded to a multiple of 256 bytes
with `0xff`. `make preview` builds a host program that renders the boot screen (`tools/rgb565png.py` converts its
`.rgb565` output).

### nüvi 1390: m5 + `mkboot1390.py` (`baremetal/nuvi1390/monitor`)

```bash
make -C baremetal/nuvi1390/monitor                                  # -> m5.bin, runs image_check.py, prints sha256
python3 tools/nuvi1390/mkboot1390.py baremetal/nuvi1390/monitor/m5.bin nuttx/nuttx.bin boot_1390.bin
```

`mkboot1390.py` asserts the input is an m5 image (`0x10` = `b +4`, `0x14` = `"M5WR"`) and <= `0x1a000` bytes, pads
to `+0x20000`, appends `{"NXPL", len, crc32, 0x01000000}` + NuttX, pads to even length, appends `0xA55A` and patches
header word `[+4]` to point at it. It prints size, payload CRC, end address and the image sha256. `make m5_ram.bin`
builds a RAM-run variant of the monitor for testing with `nuvimon run m5_ram.bin --addr 0x02000000`. Tests:
`make -C tools/nuvi1390/dualboot_test` (logic), `make -C tools/nuvi1390/dualboot_test emu` (the real binaries in an emulator).

### Update packages (`tools/mkupdate.py`)

```bash
python3 tools/mkupdate.py --device 52   baremetal/nuvi52/monitor/usbdebug.bin VERSION   # -> nuvi52_update.nvu
python3 tools/mkupdate.py --device 1390 boot_1390.bin VERSION                           # -> nuvi1390_update.nvu
python3 tools/mkupdate.py --device 1390 boot_1390.bin VERSION -o out.nvu
python3 tools/mkupdate.py --info FILE.nvu [--device 52|1390]
python3 tools/mkupdate.py --test-corrupt FILE.nvu OUTDIR      # bad_{badcrc,short,hwid,magic,noboot[,noa55a]}.nvu
```

`mkupdate.py` refuses an image that fails the loader's structural check for that device (same check as the
flasher pre-flight and `/dev/fwupdate`). The version string is truncated to 31 bytes. 1390 images must be
<= 3 MB (they must end before the Garmin slot and fit the updater's test area).

### Diag images and RAM programs

| Dir | Build | Output | Use |
|---|---|---|---|
| `baremetal/nuvi52/diag` | `make` | `colorbars.bin` | a region 0x0e image (link `0x10032000`) for first bring-up; replaces the monitor if flashed |
| `baremetal/nuvi1390/diag` | `make` | `diag.bin` | same for the 1390 (link `0x60000`) |
| `baremetal/nuvi52/ramprog` | `make` (+ `make gpsboot.bin`, needs `blobs/nuvi52/gps_dsp.bin`) | `bltest.bin tonetest.bin powertest.bin sdtest2.bin` | RAM programs at `0x10800000` for `nuvimon run` |
| `baremetal/nuvi1390/ramprog` | `make` (+ `make gpsboot.bin`, needs `gpsA/B.bin`) | `hello.bin btbcsp.bin` | RAM programs at `0x01000000` |

## 5. Host tests

```bash
make -C tools/gpsnav_host && tools/gpsnav_host/test_nav -       # "-" = simulated receiver at Greenwich
make -C tools/nuvi1390/gpssim                                   # sim1390 + replay1390
tools/folders_test/run.sh OUTDIR                                # /mnt/cfg and /mnt/media, in the NuttX simulator (~1 GB)
tools/nuvi350/power_test/run.sh OUTDIR                          # nüvi 200 and 350 battery driver
tools/nuvi350/nand_test/run.sh OUTDIR                           # nüvi 200 flash code (configure and build nuvi200:home once)
```

What they do: [testing_and_debugging.md](testing_and_debugging.md).

## 6. Per-agent worktrees (`scripts/wt.sh`)

Parallel agents must never build in each other's tree (one `.config` and one set of objects per tree).

```bash
scripts/wt.sh new NAME     # ../nuvi-nuttx-wt/NAME, branch wt/NAME in superproject, nuttx and apps
scripts/wt.sh list
scripts/wt.sh rm NAME      # refuses with uncommitted changes; branches are kept
```

`nuttx/` and `apps/` in the worktree are linked worktrees of the main checkout's submodule repositories, branched
from `nuvi` (no clone, no network). `blobs/` and local untracked context files are symlinked from the main checkout;
the LVGL zip is copied. `NUVI_WT_ROOT` overrides the parent directory. Merge back from the main checkout:

```bash
git -C nuttx merge wt/NAME; git -C apps merge wt/NAME; git merge wt/NAME   # then commit the updated gitlinks
```

## 7. Build gotchas (with the reason)

| Gotcha | Why |
|---|---|
| After changing `.config`, delete the affected app's `*.o` and `apps/**/.built` (or `make clean`) | the apps build does not track `.config`; stale objects with the old options get linked silently |
| A new app directory under `apps/examples/` needs `../tools/mkkconfig.sh` run in `apps/examples` | regenerates `apps/examples/Kconfig`; without it the new `CONFIG_EXAMPLES_*` symbol does not exist and `configure` drops it |
| Use `CONFIG_BOOT_RUNFROMSDRAM`, never `RUNFROMFLASH` | the image is already in RAM; RUNFROMFLASH copies `.data` "from flash" and shifts it whenever the layout has padding: random-looking hangs that change with every build |
| Bare-metal Makefiles must list every included `.c`/`.h` as a prerequisite | `main.c` `#include`s `bootscr.c`; a missed dependency once produced a stale monitor image that was nearly shipped |
| 52: never raise `CONFIG_RAM_SIZE` above 8 MB (`0x800000`) without relocating the fixed buffers at `0x11100000+` | the heap would overlap FBSNAP, the `/dev/fwupdate` buffer and the non-cacheable rings ([architecture.md](architecture.md) section 3); nothing checks this at build time |
| 1390: `CONFIG_RAM_START + CONFIG_RAM_SIZE` must stay <= `0x03800000` | enforced by `#error` in `sta206x_mnand.c` (update buffer) |
| Reconfiguring for the other board needs `make distclean` | the tree holds one board's `.config`, `include/arch`, board links |
| The 52 monitor bundles whatever `nuttx/nuttx.bin` is there | check `CONFIG_ARCH_BOARD` before `make -C baremetal/nuvi52/monitor` |
| `apps/examples/nuvitools` builds on the 1390 if enabled | its addresses are 52-only; the Kconfig has no board dependency |
| The first image built from a new tree must go through check/test mode on the unit and be watched | see the validation checklist in [testing_and_debugging.md](testing_and_debugging.md) |

## 8. Shared settings, and adding a device

The launcher builds take their common settings from one place, so that a feature added once reaches every device:

| File in `nuttx/boards/arm/common/nuvi/` | Used by |
|---|---|
| `launcher.config` | 1390 `home`, 52 `usbdrive`, 350 `home`, 200 `home` |
| `omap16xx.config` (includes the one above) | 350 and 200 |

- A new device's `defconfig` starts with `#include "../../../../common/nuvi/launcher.config"` and adds only what its
  hardware needs. The path is relative to the configuration's folder, also inside a shared file.
- A feature or size that all devices should get goes into the shared file, not into one `defconfig`.
- `python3 tools/config_gaps.py` lists what one device has and another lacks without a known reason (`-a`: also the known
  ones, with the reason). Run it after every change to the settings.
- `make savedefconfig` writes all settings out again. Copy only the lines you want by hand.
