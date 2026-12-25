# nuvi-bridge: Wi-Fi remote shell for the nüvi 52 / 1390

Firmware for an ESP32-S3 board (tested: N16R8, two USB-C ports). The board is the USB host for the nüvi and
passes its NSH console to a password-protected TCP port on your Wi-Fi.

Status: tested with the 1390 and the 52 (CDC/ACM console, `usbdrive` build).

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

Text goes to the 1390 at most 3 bytes per USB packet. Its USB monitor has the same USB ID and takes binary commands,
but ignores packets shorter than 4 bytes, so shell text can never act as a monitor command.

## Internet for the nuvi

With a NuttX image that has `CONFIG_STA206X_USBNET` (nuvi 1390 `home`) or `CONFIG_NUVI52_USBNET`
(nuvi 52 `usbdrive`), the bridge also shares
its Wi-Fi: the nuvi gets 10.0.1.2 on `sl1` (52: `sl0`), the bridge is 10.0.1.1 and does NAT. Nothing to set up;
`status` shows it. The USB link carries about 50 KB/s.

Updates without moving the cable: write an `.nvu` to the ESP32 with
`esptool write_flash 0x400000 X.nvu`, then on the nuvi `wget -o /mnt/garmin/X.nvu http://10.0.1.1/`,
`home fwu check /mnt/garmin/X.nvu`, `home fwu install /mnt/garmin/X.nvu`, and `reboot 9` once
`cat /dev/fwupdate` says `state=done` with `err=0`. Only the nuvi can fetch it.

Opening the serial port can restart the ESP32, which cuts the nuvi's internet for some seconds. With pyserial, set
`dtr` and `rts` to True before `open()`: then it keeps running.

If the USB side is stuck for 15 s (seen on a poor cable connection and right after a start), the bridge restarts
itself. `status` then shows how often and at which step; the record is lost at a reset or power-off.
