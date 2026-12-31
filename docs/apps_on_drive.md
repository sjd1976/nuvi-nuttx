# Apps from files on the GARMIN drive (all units)

All launcher builds can load programs from their drive, without a new firmware image. Building and copying them:
[sdk/nuvi1390/README.md](../sdk/nuvi1390/README.md). On the 350 and 200 the SD card (`/mnt/sd`) takes the place of the drive;
`/mnt/media` is the right one of the two on every unit.
Programs are built against the `NUTTX_DIR` of the unit they are for. A missing symbol shows as `command not found`: add it
to `nuttx/arch/arm/src/common/nuvi_exports.c`.

| | Screen plugin | Standalone program |
|---|---|---|
| File | `/mnt/garmin/apps/NAME.so` | `/mnt/garmin/bin/NAME` |
| Start | Apps -> My Apps | Apps -> My Apps, or its name in the shell |
| Runs | inside the launcher, with LVGL | as its own task; the launcher waits until it ends |
| Draws with | LVGL | `/dev/fb0` directly |
| Example | `sdk/nuvi1390/examples/sysinfo_plugin` | `hello_elf`, `fb_bounce` |

My Apps lists at most 24 files and skips anything that is not an ELF file or starts with a dot.

## How it works

- `apps/examples/nuvihome/myapps.c` scans the two folders, loads plugins with `dlopen()` and starts programs with
  `posix_spawn()`.
- Loaded code can call the global functions that are in the unit's image: `nuttx/tools/mksymtab_elf.py` builds the table
  during the kernel link. If loading fails because a function is missing, it was not linked in: add it to
  `nuttx/arch/arm/src/common/nuvi_exports.c` (`CONFIG_NUVI_SYMTAB`) and build a new image.
- A plugin exports `nuvi_plugin_info()`, which returns a `struct nuvi_plugin_info_s`
  (`apps/examples/nuvihome/nuvi_plugin.h`): ABI version, name, colour, and the functions `build` and `destroy`. `build`
  gets the screen and a small table of launcher functions.
- `destroy` must delete the plugin's timers and stop its threads. The code is unloaded right after it, so a timer that
  is left over crashes the launcher.

- **The power key closes a program** started from My Apps: the launcher sends SIGTERM and deletes the task 0.7 s later. A
  program with more threads must handle SIGTERM itself. Every program should still show its own way out.
- Touches and key presses made while a program runs are dropped when it ends.

## Limits

- **No protection.** There is no memory protection between apps and the system: a bug in an app can crash the unit.
  The unit then restarts and keeps a record ([testing_and_debugging.md](testing_and_debugging.md)). Only load
  files you trust.
- Build against the headers of the image on the unit. If `struct nuvi_host_api_s` or `struct nuvi_plugin_info_s`
  changes, raise `NUVI_PLUGIN_ABI_VER`: old plugins are then refused instead of crashing. LVGL's own structures are not
  covered by that number, so rebuild plugins after an LVGL update.
- Programs get a 32 KB stack (`CONFIG_ELF_STACKSIZE`).
