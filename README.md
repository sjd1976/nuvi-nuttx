# nuvi-nuttx

Four old Garmin car GPS units, the **nüvi 52, 1390, 350 and 200**, given a second life: their Garmin software is
replaced by the open-source real-time OS [Apache NuttX](https://nuttx.apache.org/) with an
[LVGL](https://lvgl.io/) touch interface written from scratch.

![nüvi 52 (left, GPS simulator) and nüvi 1390 (right) running the same NuttX + LVGL launcher](docs/images/nuvi52_nuvi1390_launcher.jpg)

The units have three completely different chips inside (MediaTek in the 52, ST in the 1390, TI OMAP in the 350 and 200)
but run the same OS, the same launcher and the same apps. Garmin's own recovery loader is never touched on any of them.
The 350 and 200 can run from an SD card with nothing written to the unit (take the card out and Garmin's software is back),
or be installed to their flash with a start menu that still offers Garmin's software.

## What works

| | nüvi 52 | nüvi 1390 | nüvi 350 | nüvi 200 |
|---|---|---|---|---|
| Runs from | flash | flash | SD card, or flash | SD card, or flash |
| Start menu: NuttX or Garmin's software | yes | yes | when installed to flash | when installed to flash |
| Launcher: clock, settings, Paint, file browser | yes | yes | yes | yes |
| Music player (MP3) | yes | yes | yes | yes |
| Weather, Webcams from around the world | yes | yes | yes | yes |
| Internet | USB (PC or ESP32-S3) | USB (PC or ESP32-S3) or Bluetooth (Android phone or PC) | USB (ESP32-S3) | USB (PC or ESP32-S3) |
| GPS position from the built-in receiver | yes | yes | yes | not confirmed yet |
| Hands-free calls over Bluetooth | no hardware | answer, reject, mute; no dial-out or phonebook yet | no hardware | no hardware |
| Battery reading | yes | yes | yes | rough |
| Shows up as a USB drive on a PC | yes | yes | no | no |
| Restarts by itself after a crash and keeps a report | yes | yes | yes | yes |
| Turn-by-turn navigation / maps | no | no | no | no |

"PC" means a Linux PC running `tools/usbnet_service.py` ([networking](docs/networking.md)). "ESP32-S3" means a small
board that connects the unit to Wi-Fi. On the 1390, the
[Android app](tools/android/nuvi-bt-proxy/README.md) shares the phone's connection over Bluetooth instead.

This is a hobby project for hardware you own. It is not a replacement navigator, it does not touch map
licensing, and it does not include any Garmin, MediaTek, ST or CSR firmware: the few coprocessor files the GPS
and Bluetooth chips need are extracted on your own machine from Garmin's official update file.

## Before you try it: the risks

- **On the 52 and 1390, and on a 350 or 200 installed to flash, this replaces the software on your unit.** Back up the unit's GARMIN USB drive first. Going back to stock
  firmware is possible and documented in [docs/recovery.md](docs/recovery.md).
- **A 350 or 200 installed to flash needs a second backup**: its original firmware, read from the unit itself with
  `backup350.py` or `backup200.py` in `tools/nuvi350/` ([how](docs/nuvi350_200.md)). Writing stock back has not been tried on
  either unit. The SD card start needs none of this.
- **Only one flash area is ever written**, the same one Garmin's own updater replaces. The tools refuse every
  other area, check that both the image and the connected unit are the right model, and only do a dry run unless
  told otherwise. Writing a wrong area could make a unit unrecoverable; those guards exist to prevent exactly that.
- **The first install needs a Linux PC, a USB cable** and some comfort with a terminal.
- **Read [docs/recovery.md](docs/recovery.md) before the first flash.**

## How this project is built and run

This project was developed with AI coding agents, and its documentation is written for them: dense, exact and
complete rather than friendly. The practical way to build, flash or change it is with a coding agent of your
own. Point it at **[docs/README.md](docs/README.md)**: that page says what to read for each task, and the docs
carry the safety rules the tools enforce.

If you prefer to drive it by hand, the same docs are the manual:

| To... | Read |
|---|---|
| understand how it fits together | [docs/architecture.md](docs/architecture.md) |
| build an image | [docs/building.md](docs/building.md) |
| install or update a unit | [docs/flashing_and_updates.md](docs/flashing_and_updates.md) |
| test, debug, take screenshots | [docs/testing_and_debugging.md](docs/testing_and_debugging.md) |
| get back to stock | [docs/recovery.md](docs/recovery.md) |
| nüvi 52 hardware and drivers | [docs/nuvi52.md](docs/nuvi52.md), [docs/nuvi52_drivers.md](docs/nuvi52_drivers.md), [docs/nuvi52_gps.md](docs/nuvi52_gps.md) |
| nüvi 1390 hardware, Bluetooth, GPS | [docs/nuvi1390.md](docs/nuvi1390.md), [docs/nuvi1390_bluetooth.md](docs/nuvi1390_bluetooth.md), [docs/nuvi1390_gps.md](docs/nuvi1390_gps.md) |
| nüvi 350 and 200: hardware, SD card setup, installing to flash, open points | [docs/nuvi350_200.md](docs/nuvi350_200.md) |

### Screenshots

| | |
|---|---|
| ![Boot monitors: nüvi 52 v11 and nüvi 1390 m5](docs/images/boot_monitors.jpg) | ![nüvi 1390 launcher](docs/images/nuvi1390_launcher.jpg) |
| Boot screens before the start menu was added (52: v11), counting down to start NuttX | nüvi 1390 launcher with the Bluetooth Phone app |
| ![3D GPS globe on the nüvi 1390](docs/images/nuvi1390_gps_globe.jpg) | ![Hands-free call on the nüvi 1390](docs/images/nuvi1390_phone_call.jpg) |
| 3D GPS globe (fed by the GPS simulator) | Hands-free call through the Bluetooth chip (number redacted) |

---

## Repository at a glance

- `nuttx/`, `apps/`: NuttX and NuttX-apps forks (submodules, branch `nuvi`) with the three chip ports, the board
  support and the apps (launcher, GPS, Bluetooth, Weather).
- `baremetal/`: small boot monitors that start NuttX and offer a USB debug link.
- `tools/`: host tools (USB monitor client, update packager, blob extractor, per-unit flashers).
- `docs/`: the documentation.

## Thanks

Starting a program from the SD card on the 350, and several of its hardware facts, were first worked out in
[garmin-nuvi-lab](https://github.com/AZ0228/garmin-nuvi-lab). No code was taken from it.

## License

Original code and documentation are licensed under the **Apache License 2.0** (see [LICENSE](LICENSE)). The
bitmap font in `baremetal/common/font.h` is derived from DejaVu Sans Mono ([LICENSE-DejaVu](LICENSE-DejaVu)),
and the globe texture in `apps/examples/nuvihome/earth512.rgb565` is derived from NASA Visible Earth Blue Marble
(public domain).
