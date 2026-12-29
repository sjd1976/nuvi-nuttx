# Documentation index

Docs for coding agents and embedded developers working on the NuttX ports for the Garmin nüvi 52 (MediaTek
MT3351), nüvi 1390 (ST STA206x + CSR BlueCore5), nüvi 350 and nüvi 200 (TI OMAP16xx). The code is the source of truth; these pages say where to look
and what must not be broken.

## Files

| File | Contents |
|---|---|
| [architecture.md](architecture.md) | repo layout, boot chain (loader -> region 0x0e -> monitor -> NuttX), monitor USB protocol, RAM maps, the shared `/dev/*` ABI with the implementing file per chip, apps and how they select per-board behaviour, files on the GARMIN drive |
| [building.md](building.md) | toolchain, blobs (`tools/extract_blobs.py`), NuttX configs, bundling monitor + NuttX, `.nvu` packages, host tests, per-agent worktrees (`scripts/wt.sh`), build gotchas with reasons |
| [flashing_and_updates.md](flashing_and_updates.md) | safety rules with reasons, preboot loader protocol, the flashers, `.nvu` format, `/dev/fwupdate`, `nuvupdate1390.py` + `reboot 9`, `nuvi.py stage/fwu` |
| [testing_and_debugging.md](testing_and_debugging.md) | `nuvimon.py` (all subcommands), RAM testing, USB console and drive mode, screenshots, profiler, crash capture, GPS simulator and host tests, 1390 power test, new-image validation checklist |
| [recovery.md](recovery.md) | golden rules, GARMIN backup, host udev setup, corner-hold recovery, restoring stock firmware, failure cases |
| [nuvi52.md](nuvi52.md) | nüvi 52 hardware: MT3351 peripheral map, preboot loader, eMMC layout, charger/gauge, port notes |
| [nuvi52_drivers.md](nuvi52_drivers.md) | nüvi 52 NuttX drivers in `arch/arm/src/mt3351` |
| [nuvi52_gps.md](nuvi52_gps.md) | MT3351 on-chip GPS core protocol (DSP download, epochs, packets) |
| [nuvi1390.md](nuvi1390.md) | nüvi 1390 hardware: STA206x peripheral map, region 0x0e header, PMIC, BC5 audio path, GPS coprocessor overview |
| [nuvi1390_bluetooth.md](nuvi1390_bluetooth.md) | BlueCore5: BCSP, PS keys (RAM store only), RoadTunes VM protocol, `nuvibt` |
| [nuvi1390_gps.md](nuvi1390_gps.md) | STA2062 GPS coprocessor: boot, RPCs, measurement conversion, warm start |
| [nuvi350_200.md](nuvi350_200.md) | nüvi 350 and 200: hardware, start from the SD card, preparing the card, **200: installing to flash, updates, recovery**, open points |
| [networking.md](networking.md) | internet over USB (ESP32) or Bluetooth, SSH, the Weather app |
| [apps_on_drive.md](apps_on_drive.md) | 1390: loading plugins and programs from the GARMIN drive |

## Reading order for a new agent

1. The repository's agent rules file, if your checkout has one (hard safety rules, workflow). Local private
   context, if present, overrides any unit-state snapshot.
2. [recovery.md](recovery.md) and section 1 of [flashing_and_updates.md](flashing_and_updates.md): what can brick a
   unit and why.
3. [architecture.md](architecture.md).
4. [building.md](building.md), then [testing_and_debugging.md](testing_and_debugging.md).
5. The board pages for the unit you work on (`nuvi52*.md` or `nuvi1390*.md`).

## Which doc for which task

| Task | Read |
|---|---|
| Build an image for a unit | [building.md](building.md) |
| Put an image on a unit (normal update) | [flashing_and_updates.md](flashing_and_updates.md) sections 5-7 |
| First install over stock / restore stock / unit does not boot | [recovery.md](recovery.md), [flashing_and_updates.md](flashing_and_updates.md) sections 2-3 |
| Try a kernel without flashing | [testing_and_debugging.md](testing_and_debugging.md) section 2 |
| Add or change a driver | [architecture.md](architecture.md) section 4 (keep the ABI identical on both chips), the board's hardware and driver pages |
| Change the launcher or another app | [architecture.md](architecture.md) section 5 |
| GPS work | [nuvi52_gps.md](nuvi52_gps.md) / [nuvi1390_gps.md](nuvi1390_gps.md), host tests in [testing_and_debugging.md](testing_and_debugging.md) section 8 |
| Bluetooth / phone (1390) | [nuvi1390_bluetooth.md](nuvi1390_bluetooth.md) |
| Network, SSH, Weather | [networking.md](networking.md) |
| Write an app without a new image (1390) | [apps_on_drive.md](apps_on_drive.md), [the SDK](../sdk/nuvi1390/README.md) |
| Battery / power measurements | [testing_and_debugging.md](testing_and_debugging.md) section 9 (state duration and how to stop before starting) |
| Validate a newly built image | [testing_and_debugging.md](testing_and_debugging.md) section 10 |
| Parallel agents | [building.md](building.md) section 6 |

## Conventions

- Paths are repo-relative. `nuttx/` and `apps/` are submodules on branch `nuvi`.
- "52" = nüvi 52 (HWID 1613), "1390" = nüvi 1390 (HWID 972), "350" = HWID 476, "200" = HWID 660 (350: RAM only; 200: RAM or flash). Region `0x0e` = Garmin's System Software region, the
  only one this project writes.
- Addresses in these docs are SoC registers or RAM locations; nothing here refers to locations inside Garmin's
  firmware.
- Never put GPS coordinates (other than the simulator's default, Greenwich), Bluetooth addresses, phone
  names/numbers, link keys or unit serials/IDs into docs, commits or shared output.
