# nuvi-bt-proxy (Android Companion Proxy)

Unrooted Android foreground service that bridges a Garmin nüvi 1390 running NuttX SLIP (`sl0` over `/dev/btspp`, IP `10.0.0.2`) to:

1. **Internet access** over Bluetooth Classic SPP (DNS redirected to the phone's active IPv4 DNS server, outbound UDP/TCP NAT for weather/APIs).
2. **HTTPS pages** for Webcams: the unit has no TLS, so `HttpsRelay.java` answers `http://10.0.1.1/get?https://...`.
3. **SSH**: forwards TCP port `2222` on the phone to `10.0.0.2:22` (Dropbear on the 1390). Phone-only by default; tick **Allow SSH from other devices on this Wi-Fi** to reach it from a PC.

Zero external Gradle dependencies; pure Java 11 + Android SDK (`minSdk 26`, `targetSdk 34`).

## Architecture

```
PC        ──SSH :2222──▶ Android phone (nuvi-bt-proxy) ──BT SPP / SLIP──▶ nuvi 1390 (10.0.0.2:22)
Internet  ◀──DNS/HTTP──  SlipProxyEngine (Java NAT)    ◀──BT SPP / SLIP── nuvi 1390 (Settings → Network)
```

`SlipProxyEngine.java` is a 1:1 port of `tools/nuvi1390/btslip_proxy.py` and uses standard `BluetoothSocket` with SPP UUID `00001101-0000-1000-8000-00805F9B34FB` (auto-resolves RoadTunes `Dev B`, RFCOMM channel 3). No root and no `VpnService` required.

## Build & Install

### Option A: Zero-Gradle CLI script (Android SDK command-line tools only)

```bash
./build_apk.sh
adb install -r build/nuvi-bt-proxy-debug.apk
```

Requires `ANDROID_SDK_ROOT` (defaults to `~/Android/Sdk`) with `platforms;android-34` and `build-tools;34.0.0` (or `35.*`), plus Java 11+.

### Option B: Android Studio / Gradle

Open `tools/android/nuvi-bt-proxy` in Android Studio, or with the Android SDK + Gradle installed:

```bash
gradle assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

## Usage

1. Pair your Android phone with **RoadTunes** (PIN `1234`) in Android Bluetooth settings.
2. On the 1390, open **Settings → Network** and tap **Enable** (brings up `sl0` at `10.0.0.2`), then optionally **Start** for SSH (requires `/mnt/garmin/.passwd`).
3. Open **nuvi BT Proxy** on the phone, select **RoadTunes**, and tap **Start Proxy**.
4. Tap **Weather** on the 1390 screen. For SSH from the phone itself (e.g. Termux): `ssh -p 2222 nuvi@127.0.0.1`.
   With the Wi-Fi box ticked, from a PC on the same Wi-Fi: `ssh -p 2222 nuvi@<phone-wifi-ip>`.

## Security note

By default the SSH listener binds to `127.0.0.1:2222` (reachable only from the phone). The Wi-Fi option binds `0.0.0.0:2222`, which lets anyone on that network reach the nuvi's password login: use a strong password in `/mnt/garmin/.passwd` and leave the option off on networks you don't control.

## Host unit test

`SlipProxyEngine.java` has zero Android imports and compiles/tests directly on Linux/macOS with standard `javac`/`java` (see `test/SlipProxyEngineTest.java`).
