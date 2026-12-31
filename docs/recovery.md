# Safety Model, Backups, and Stock Recovery

Written for the 52 and 1390. The golden rules hold for every unit. **The nüvi 200 enters its preboot loader differently
(power switch and RESET, no corner-hold) and needs its own firmware backup first:**
[nuvi350_200.md](nuvi350_200.md) section 4. **The nüvi 350's factory loader cannot write its flash at all**; its way back is in
section 5 of the same page.

## Golden Rules

1. **Only ever write region `0x0e` (System Software).**
   Regions `0x05` (Boot Block version), `0x0c` (Boot Block code / preboot recovery loader), `0x4a`, and `0x4b`
   (boot-block staging) must **never** be erased or written. Garmin's preboot loader does not block writes to those
   regions; our flashers (`tools/nuvi52/flash_52.py`, `tools/nuvi1390/flash_1390.py`) hard-refuse every region but
   `0x0e` in code. As long as the boot block and the recovery loader are intact, any region 0x0e mistake is
   recoverable over USB.
2. **Never mix models.**
   Both loaders enumerate as `091e:0003`. Both flashers check the HWID inside the image (`flash_52.py`: 1613 /
   `0x064d` + the 52's `LEND` header; `flash_1390.py`: 972 / `0x03cc` + the 1390's pointer header).
   Both also ask the connected loader for its product ID and refuse before erasing if it is not the expected unit
   (1613 / 972). Still attach only one unit at a time.
3. **Never write persistent PS keys on the 1390's CSR BlueCore5.**
   `sta206x_bc5.c` writes the RoadTunes configuration and pairing keys only to the volatile RAM store
   (`stores = 0x0008`). A power cycle restores the BC5's own flash state.
4. **1390: no SP805 watchdog reset after NuttX has run** (`nuvimon reboot`, monitor `R`): the loader then takes its
   sleep path and the unit stays dark until the power key is pressed. Use NSH `reboot 9` or `reboot`.

More rules with reasons: [flashing_and_updates.md](flashing_and_updates.md) section 1.

## Back Up Before Your First Flash

Before replacing region `0x0e`, make a raw read-only image of the unit's USB mass-storage volume (`GARMIN`, seen
while the stock firmware runs) and record its SHA-256:

```bash
# Identify the block device first (e.g. via lsblk)
sudo dd if=/dev/sdX of=nuvi_sda.img bs=4M status=progress
sha256sum nuvi_sda.img > nuvi_sda.img.sha256
```

Keep that backup offline and never commit device images to git: they contain unit identifiers, logs and maps. The
GARMIN volume does not contain the firmware regions; the stock region 0x0e image comes from the official update
file (`tools/extract_blobs.py`, below).

## Host setup

Blacklist the legacy `garmin_gps` kernel module and add udev rules so `pyusb` can open the loader and monitors
without root:

```text
# /etc/modprobe.d/nuvi-no-garmin_gps.conf
blacklist garmin_gps

# /etc/udev/rules.d/51-nuvi-nuttx.rules
SUBSYSTEM=="usb", ATTR{idVendor}=="091e", ATTR{idProduct}=="0003", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="1209", ATTR{idProduct}=="0001", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="1209", ATTR{idProduct}=="0002", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="1209", ATTR{idProduct}=="0003", MODE="0666"
```

(`1209:0003` is only needed for `tools/nuvi1390/msctest1390.py`.)

## Entering Preboot Recovery Mode (`091e:0003`)

If a region `0x0e` image fails to boot, Garmin's untouched preboot loader provides USB recovery:

1. Start the flasher first (dry run done, then `--live ...`): it waits up to `--wait` seconds (default 300) for
   `091e:0003`.
2. Power the unit completely off (hold the power key ~10 s if needed).
3. Press and hold the **upper-left corner of the touchscreen** while plugging in USB (or pressing power).
4. Keep holding until the flasher reports the device (`lsusb` shows `091e:0003`, typically after 2-6 s). Once the
   first `0x4b` begin/erase packet is accepted, the loader's countdown stops for the rest of the session and you can
   release the screen (the flasher prints a line saying so).

If region `0x0e` fails its structural `0xA55A` check (for example after an interrupted in-OS update, which
invalidates sector 0 first), the loader stays in USB update mode by itself without the corner-hold.

## Flashing & Restoring Stock Firmware

The stock images are produced locally by `tools/extract_blobs.py` ([building.md](building.md) section 2):
`blobs/nuvi52/fw_all.bin` (52, 4.00) and `blobs/nuvi1390/fw_02bd.bin` (1390, 6.30). Always dry-run first (the
default), then pass `--live` with `--expect-sha256` and the confirmation phrase `write region 0x0e`. Create
`captures/` first: the flashers write their log there and fail at the end if it is missing.

```bash
mkdir -p captures
sha256sum IMAGE.bin

# nuvi 52: flash monitor/NuttX or restore stock 4.00 (blobs/nuvi52/fw_all.bin)
python3 tools/nuvi52/flash_52.py full IMAGE.bin --expect-sha256 <SHA256>
python3 tools/nuvi52/flash_52.py full IMAGE.bin --expect-sha256 <SHA256> --live --confirm "write region 0x0e" --power-off

# nuvi 1390: flash monitor/NuttX or restore stock 6.30 (blobs/nuvi1390/fw_02bd.bin)
python3 tools/nuvi1390/flash_1390.py full IMAGE.bin --expect-sha256 <SHA256>
python3 tools/nuvi1390/flash_1390.py full IMAGE.bin --expect-sha256 <SHA256> --live --confirm "write region 0x0e" --power-off
```

After flashing region `0x0e` the loader does not reboot by itself; `--power-off` sends Garmin Command 8 to power
off cleanly. Then power on normally.

## Common failure cases

| Symptom | Likely cause | Way out |
|---|---|---|
| In-OS update failed, status line showed `bootable=0` | sector 0 was invalidated, the rest not finished | the loader stays in USB update mode: flash the image (or stock) with the preboot flasher. On the 1390 you can also re-run `nuvupdate1390.py --install` while the installer NuttX is still up |
| Boot screen appears, NuttX never starts | autoboot cancelled (touch / power key / host command), or a bad payload (1390: CRC mismatch is reported on screen) | power-cycle without touching; RAM-test a known-good `nuttx.bin` with `nuvimon run`; re-install a known-good image |
| 1390 dark after `nuvimon reboot` / SP805 reset | loader sleep path | press the power key |
| 52 switches off instead of restarting | a watchdog reset on battery powers the unit off | plug in USB, power on |
| 1390 sits in the monitor screen after an update from the launcher (or after Restart) | the launcher's Restart is the warm restart into the m5 copy in RAM, which stays in the monitor | power-cycle, or (before restarting) NSH `reboot 9`; both boot the installed image |
| Nothing works, loader does not appear | not seen in practice | check the cable/USB port, hold the corner earlier and longer, try with the battery charged |
