# nuvi-nuttx

Two old Garmin car GPS units, a **nüvi 52** and a **nüvi 1390**, given a second life: their Garmin software is
replaced by the open-source real-time OS [Apache NuttX](https://nuttx.apache.org/) with an
[LVGL](https://lvgl.io/) touch interface written from scratch.

![nüvi 52 (left, GPS simulator) and nüvi 1390 (right) running the same NuttX + LVGL launcher](docs/images/nuvi52_nuvi1390_launcher.jpg)

The two units have completely different chips inside (MediaTek on the 52, ST on the 1390) but run the same OS,
the same launcher and the same GPS position solver. Garmin's own recovery loader is never touched, so a unit
can always be put back to stock.

## What works

| | nüvi 52 | nüvi 1390 |
|---|---|---|
| Touch screen launcher (clock, settings, paint, file browser) | yes | yes |
| GPS position from the built-in receiver | yes | yes |
| Hands-free phone calls over Bluetooth | no (the 52 has no Bluetooth hardware) | yes: answer, reject, mute; dial-out from the screen and phonebook not yet |
| Sound | yes | yes |
| Battery gauge, charging, power off | yes | yes |
| Internet, for the Weather app and clock sync | yes, over USB through a small ESP32-S3 board | yes, over USB (ESP32-S3) or Bluetooth |
| Shows up as a USB drive on a PC | yes | yes |
| Updates itself from a file copied onto the unit | yes | yes |
| Turn-by-turn navigation / maps | no | no |

This is a hobby project for hardware you own. It is not a replacement navigator, it does not touch map
licensing, and it does not include any Garmin, MediaTek, ST or CSR firmware: the few coprocessor files the GPS
and Bluetooth chips need are extracted on your own machine from Garmin's official update file.

## Before you try it: the risks

- **This replaces the software on your unit.** Back up the unit's GARMIN USB drive first. Going back to stock
  firmware is possible and documented in [docs/recovery.md](docs/recovery.md).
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

### Screenshots

| | |
|---|---|
| ![Boot monitors: nüvi 52 v11 and nüvi 1390 m5](docs/images/boot_monitors.jpg) | ![nüvi 1390 launcher](docs/images/nuvi1390_launcher.jpg) |
| Boot screens on both units, counting down to start NuttX | nüvi 1390 launcher with the Bluetooth Phone app |
| ![3D GPS globe on the nüvi 1390](docs/images/nuvi1390_gps_globe.jpg) | ![Hands-free call on the nüvi 1390](docs/images/nuvi1390_phone_call.jpg) |
| 3D GPS globe (fed by the GPS simulator) | Hands-free call through the Bluetooth chip (number redacted) |

---

## Repository at a glance

- `nuttx/`, `apps/`: NuttX and NuttX-apps forks (submodules, branch `nuvi`) with the two chip ports, the board
  support and the apps (launcher, GPS, Bluetooth, Weather).
- `baremetal/`: small boot monitors that start NuttX and offer a USB debug link.
- `tools/`: host tools (USB monitor client, update packager, blob extractor, per-unit flashers).
- `docs/`: the documentation.

## License

Original code and documentation are licensed under the **Apache License 2.0** (see [LICENSE](LICENSE)). The
bitmap font in `baremetal/common/font.h` is derived from DejaVu Sans Mono ([LICENSE-DejaVu](LICENSE-DejaVu)),
and the globe texture in `apps/examples/nuvihome/earth512.rgb565` is derived from NASA Visible Earth Blue Marble
(public domain).
