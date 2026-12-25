# nuvi 1390 Dynamic App SDK

Build storage-backed apps for the Garmin nuvi 1390 without reflashing firmware:

- **LVGL UI plugins (`.so`)** -> `/mnt/garmin/apps/`
  Loaded in-process via `dlopen()` inside **Apps -> My Apps**.
- **Standalone ELF binaries** -> `/mnt/garmin/bin/`
  Executable from NSH/SSH (`PATH=/mnt/garmin/bin`) and launched full-screen
  from **Apps -> My Apps** (with LVGL paused until exit).

## Prerequisites

- `arm-none-eabi-gcc` and `arm-none-eabi-ld`
- A configured repo checkout with `nuttx/include` and `apps/graphics/lvgl/lvgl`
  (defaults to `../..` relative to `sdk/nuvi1390`, override with `NUTTX_DIR`
  and `APPS_DIR`).

## Building Examples

```sh
make -C sdk/nuvi1390/examples/hello_elf
make -C sdk/nuvi1390/examples/fb_bounce
make -C sdk/nuvi1390/examples/sysinfo_plugin
```

## Deploying

Over USB NSH (`1209:0002`, verifies CRC32 via `home b64dec`):

```sh
python3 tools/nuvi1390/pushfile1390.py sdk/nuvi1390/examples/hello_elf/hello /mnt/garmin/bin/hello
python3 tools/nuvi1390/pushfile1390.py sdk/nuvi1390/examples/fb_bounce/fb_bounce /mnt/garmin/bin/fb_bounce
python3 tools/nuvi1390/pushfile1390.py sdk/nuvi1390/examples/sysinfo_plugin/sysinfo.so /mnt/garmin/apps/sysinfo.so
```

For large assets (e.g. data or media files), use USB drive mode or `scp -O`
over the Bluetooth SPP proxy.
