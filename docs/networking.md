# Networking: internet over USB or Bluetooth, SSH, Weather

Neither unit has Wi-Fi. NuttX talks IP over SLIP (an old, simple way to send IP packets over a serial link), through
one of two links:

| | USB, through an ESP32-S3 | Bluetooth serial (1390 only) |
|---|---|---|
| Unit | 1390, 52 (`usbdrive` build), 350, 200 | 1390 |
| Interface | 1390 `sl1`, others `sl0` | `sl0` |
| Device | `/dev/usbnet` (`drivers/net/usbslip.c`) | `/dev/btspp` (`sta206x_bc5.c`) |
| nüvi / gateway | 10.0.1.2 / 10.0.1.1 | 10.0.0.2 / 10.0.0.1 |
| Other end | `tools/esp32/nuvi-bridge` firmware, or a PC running `tools/usbnet_service.py` | an Android phone (`tools/android/nuvi-bt-proxy`), or a PC running `tools/nuvi1390/btslip_proxy.py` |
| Speed | about 50 KB/s | about 8 KB/s |

Both use a packet size (MTU) of 576 bytes and the DNS server 1.1.1.1.

## 1. Which link is used

`apps/examples/nuvihome/netapp.c` decides: USB if the ESP32 reports internet access, else Bluetooth if a serial
connection is open, else none. `netapp_ensure_up()` brings the chosen interface up and takes the other one down,
because NuttX sends to the first interface that is up. Screens that need the network call it; the user can also
switch it in Settings -> Network, which shows the link, the SSH server and the clock sync.

After the first connection the clock is set by SNTP (`pool.ntp.org`, then `time.cloudflare.com`).

## 2. USB link (ESP32-S3)

Hardware, Wi-Fi setup, the remote shell and updates over this link:
[tools/esp32/nuvi-bridge/README.md](../tools/esp32/nuvi-bridge/README.md). Things to know when changing it:

- The nüvi is a USB device, so the ESP32 is the host. Console and network share the cable.
- 1390, 350, 200: network packets go over the same two endpoints as the console. 52: over a USB interface of their own. Format,
  all units: nüvi to host `'n', length, 0, 0`, host to nüvi `0xf5, length, flags, 0x5a`, each followed by up to 60 SLIP
  bytes.
- The nüvi announces itself with an empty packet every 250 ms. The host stays silent until it has seen one, because
  other images would take its packets as shell input. It then sends at least every second or so, with a flag for
  internet access. After 3.5 s without the host the nüvi counts the link as down and sends no more network data.
- Kconfig: `CONFIG_STA206X_USBNET` / `CONFIG_NUVI52_USBNET` / `CONFIG_OMAP16XX_USBNET`, all on top of the shared `CONFIG_NET_USBSLIP`.

Check from a shell: `ifconfig`, `ping -c 3 10.0.1.1` (the ESP32), then `ping -c 3 1.1.1.1`.

Without an ESP32, a Linux PC can take its place for all four units, without root:

    python3 tools/usbnet_service.py             # as long as it runs
    python3 tools/usbnet_service.py install     # now and at every login (systemd user service nuvi-usbnet)

It serves every nüvi on USB that runs NuttX and asks for the network. `nuvimon.py` and the update scripts take the cable
from it while they run (`tools/usbshare.py`): the link is off for that long. Log: `journalctl --user -u nuvi-usbnet`. To see
the console text or the packets, use `tools/nuvi1390/btslip_proxy.py --usb 4 --verbose` (350, 200; 1390: `--usb 2`).

## 3. Bluetooth link (1390)

The proxy runs on a Linux PC without root. It answers for 10.0.0.1, passes TCP and UDP on through normal sockets, and
forwards the PC's port 2222 to the unit's SSH port:

    python3 tools/nuvi1390/btslip_proxy.py --bt-addr ADDRESS

It also answers `http://10.0.1.1/get?https://...` like the ESP32 bridge, so Webcams works (about 8 KB/s, a new
picture every 4 s).

`--serial /dev/rfcomm0` uses an existing serial device, `--ping` tests the link at the start. Pairing and the chip:
[nuvi1390_bluetooth.md](nuvi1390_bluetooth.md). `/dev/bc5` counts the traffic in its `spp:` line. Treat the address
as private.

## 4. SSH (1390)

Dropbear, port 22, off until started in Settings -> Network. It needs a password file on the GARMIN drive:

    python3 tools/nuvi1390/btslip_proxy.py --mkpasswd USER

prints a line for `/mnt/garmin/.passwd`. Leave the password off the command line, or it ends up in the shell history.
The host key is `/mnt/garmin/.ssh_host_key`. Both files are private and stay on the unit.

- Over Bluetooth: `ssh -p 2222 USER@127.0.0.1` on the PC that runs the proxy. Copy files with `scp -O`.
- Over the ESP32 there is no way in to port 22, only out. Use the ESP32's own password-protected shell (port 2323).

The 52, 350 and 200 have no SSH server yet.

## 5. Weather

Apps -> Weather (`apps/examples/nuvihome/weather.c`) reads the current weather and five days from
`api.open-meteo.com`, without an account. It fetches in its own thread, so the screen stays usable.
While the screen is open it fetches again after 10 minutes, and 20 s after a failed try.

Places, in this order: the file below, the current GPS position if there is one, then built-in cities.

    # weather.cfg on the GARMIN drive (350, 200: on the SD card): name,latitude,longitude
    Greenwich,51.48,0.00

The request is plain HTTP: the chosen place, also the GPS position, travels unencrypted, rounded to two decimals (about
1 km). Never log it.

| Message | Meaning |
|---|---|
| No internet link | neither the ESP32 nor Bluetooth reports a connection |
| Offline (N) | the link is there but the request failed; N is the error number |
| HTTP N | the server refused |
| Parse err | the answer was not understood, or longer than the 2560-byte buffer |
