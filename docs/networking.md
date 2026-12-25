# Networking: internet over USB or Bluetooth, SSH, Weather

Neither unit has Wi-Fi. NuttX talks IP over SLIP (an old, simple way to send IP packets over a serial link), through
one of two links:

| | USB, through an ESP32-S3 | Bluetooth serial (1390 only) |
|---|---|---|
| Unit | 1390, 52 (`usbdrive` build) | 1390 |
| Interface | 1390 `sl1`, 52 `sl0` | `sl0` |
| Device | `/dev/usbnet` (`drivers/net/usbslip.c`) | `/dev/btspp` (`sta206x_bc5.c`) |
| nüvi / gateway | 10.0.1.2 / 10.0.1.1 | 10.0.0.2 / 10.0.0.1 |
| Other end | `tools/esp32/nuvi-bridge` firmware | a PC running `tools/nuvi1390/btslip_proxy.py` |
| Speed | about 50 KB/s | much slower |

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
- 1390: network packets go over the same two endpoints as the console. 52: over a USB interface of their own. Format,
  both units: nüvi to host `'n', length, 0, 0`, host to nüvi `0xf5, length, flags, 0x5a`, each followed by up to 60 SLIP
  bytes.
- The host announces itself every 250 ms, with a flag for internet access. After 3.5 s of silence the link counts as
  down.
- The nüvi never sends network data to a host that has not announced itself, so a PC on the same port sees a plain
  console.
- Kconfig: `CONFIG_STA206X_USBNET` / `CONFIG_NUVI52_USBNET`, both on top of the shared `CONFIG_NET_USBSLIP`.

Check from a shell: `ifconfig`, `ping -c 3 10.0.1.1` (the ESP32), then `ping -c 3 1.1.1.1`.

## 3. Bluetooth link (1390)

The proxy runs on a Linux PC without root. It answers for 10.0.0.1, passes TCP and UDP on through normal sockets, and
forwards the PC's port 2222 to the unit's SSH port:

    python3 tools/nuvi1390/btslip_proxy.py --bt-addr ADDRESS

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

The 52 has no SSH server.

## 5. Weather

Apps -> Weather (`apps/examples/nuvihome/weather.c`) reads the current weather and five days from
`api.open-meteo.com`, without an account. It fetches in its own thread, so the screen stays usable.
While the screen is open it fetches again after 10 minutes, and 20 s after a failed try.

Places, in this order: the file below, the current GPS position if there is one, then built-in cities.

    # /mnt/garmin/weather.cfg: name,latitude,longitude
    Greenwich,51.48,0.00

The request is plain HTTP: the chosen place, also the GPS position, travels unencrypted, rounded to two decimals (about
1 km). Never log it.

| Message | Meaning |
|---|---|
| No internet link | neither the ESP32 nor Bluetooth reports a connection |
| Offline (N) | the link is there but the request failed; N is the error number |
| HTTP N | the server refused |
| Parse err | the answer was not understood, or longer than the 2560-byte buffer |
