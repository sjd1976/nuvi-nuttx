# nuvi-bridge: Wi-Fi remote shell and internet for the nüvi 52 / 1390 / 350 / 200

Firmware for an ESP32-S3 board (tested: N16R8, two USB-C ports). The board is the USB host for the nüvi and
passes its NSH console to a password-protected TCP port on your Wi-Fi.

Status: tested with the 1390, the 52 (CDC/ACM console, `usbdrive` build) and the 200. The 350 works like the 200 but
has not been tried yet.

## Hardware

- Bridge the **USB-OTG** pads on the back so the port marked USB supplies 5 V to the nüvi. (IN-OUT on the front only
  feeds the 5Vin pin and is not needed.)
- Power or PC goes to **COM**, the nüvi goes to **USB**. Once bridged, never connect both ports to computers or chargers.

## Build and set up

ESP-IDF 5.5: `idf.py build`, then `idf.py -p PORT flash` on the COM port. On the COM console (115200 baud):

    wifi "network name" "wifi password"
    password SHELL-PASSWORD        (8 characters or more; logins are refused until it is set)
    status

Settings are kept in the ESP32's flash. `nsh COMMAND` runs one command on the nüvi from this console.

## Use

    nc ADDRESS 2323

One client at a time. The connection is not encrypted: use it only on a network you trust.

Text goes to the 1390, 350 and 200 at most 3 bytes per USB packet. Its USB monitor has the same USB ID and takes binary commands,
but ignores packets shorter than 4 bytes, so shell text can never act as a monitor command.

## Internet for the nuvi

With a NuttX image that has `CONFIG_STA206X_USBNET` (nuvi 1390 `home`), `CONFIG_NUVI52_USBNET`
(nuvi 52 `usbdrive`) or `CONFIG_OMAP16XX_USBNET` (nuvi 350 and 200 `home`), the bridge also shares
its Wi-Fi: the nuvi gets 10.0.1.2 on `sl0` (1390: `sl1`), the bridge is 10.0.1.1 and does NAT. Nothing to set up;
`status` shows it. The USB link carries about 50 KB/s.

Updates of the 52 and 1390 without moving the cable: write an `.nvu` to the ESP32 with
`esptool write_flash 0x400000 X.nvu`, then on the nuvi `wget -o /mnt/garmin/X.nvu http://10.0.1.1/`,
`home fwu check /mnt/garmin/X.nvu`, `home fwu install /mnt/garmin/X.nvu`, and `reboot 9` once
`cat /dev/fwupdate` says `state=done` with `err=0`. Only the nuvi can fetch it.

350 and 200: write the card image (`NUTTX.IMG` or `NUVI200.IMG`, made by `tools/nuvi350/mksdimg.py`) to 0x400000 the same
way. Then on the nuvi, here for the 200:

    wget -o /mnt/sd/new.img http://10.0.1.1/        (about 40 s; compare the size with ls -l)
    rm /mnt/sd/NUVI200.OLD
    mv /mnt/sd/NUVI200.IMG /mnt/sd/NUVI200.OLD
    mv /mnt/sd/new.img /mnt/sd/NUVI200.IMG
    reboot

The loader checks the image's checksum before it starts it.

Pages with TLS: the nuvi has none, so `http://10.0.1.1/get?https://...` (only for the nuvi) fetches a page over HTTPS and
passes it on. The launcher's Webcams app uses it for its live cameras.

Opening the serial port can restart the ESP32, which cuts the nuvi's internet for some seconds. With pyserial, set
`dtr` and `rts` to True before `open()`: then it keeps running.

If the USB side is stuck for 15 s (seen on a poor cable connection and right after a start), the bridge restarts
itself. `status` then shows how often and at which step; the record is lost at a reset or power-off.
