<img src="docs/media/icon.png" alt="" width="120" align="right">

# everyday-stick

Pocket multi-tool firmware for the [M5StickS3](https://docs.m5stack.com/en/core/StickS3). iPhone
notifications, a voice memo recorder, a Wi-Fi, Bluetooth and infrared field kit and two dozen small
utilities on a 135x240 screen with two keys. Each app does one job faster than unlocking a phone.

**[Download the latest release](https://github.com/mhrsntrk/everyday-stick/releases/latest)**: a
signed firmware image, free and MIT licensed. Flash it once over USB; after that it updates itself
over Wi-Fi.

[![release](https://img.shields.io/github/v/release/mhrsntrk/everyday-stick?label=release)](https://github.com/mhrsntrk/everyday-stick/releases/latest)
[![license](https://img.shields.io/badge/license-MIT-blue)](LICENSE)
[![hardware](https://img.shields.io/badge/M5StickS3-ESP32--S3-lightgrey)](#quickstart)
[![built with](https://img.shields.io/badge/ESP--IDF_5.5-LVGL_9.2-lightgrey)](#building-from-source)

everyday-stick started with a question: what would make this stick earn a place in my everyday
carry, next to keys and a phone? The answer was not another attack toolkit. It was the small checks
I kept unlocking a phone for: is this café Wi-Fi intercepting TLS, is that AirTag following me, what
is the TV remote code, who just messaged. Everything it does on the radio is passive or defensive,
it runs on battery all day, and it is built to be glanced at for a few seconds in one hand.

<p align="center">
  <img src="docs/media/screens-day.png" alt="Day theme: launcher, an iPhone message, the TV remote, battery and storage" width="100%">
</p>
<p align="center">
  <img src="docs/media/screens-night.png" alt="Night theme: Wi-Fi tools, a tracker flagged as following, a memo recording, the launcher" width="100%">
</p>

## Honest comparison

The popular firmwares for M5Stack sticks are good at what they are for, and most of them are for
something else.

| Firmware | What it is for | How everyday-stick differs |
|---|---|---|
| [Bruce](https://github.com/pr3y/Bruce), [Nemo](https://github.com/n0xa/m5stick-nemo) | Offensive multi-tools: deauth, beacon and BLE spam, BadUSB, evil portals, TV-B-Gone | None of those transmitters exist here. It detects deauth floods, evil twins and BLE spam instead of sending them. |
| [ESP32 Marauder](https://github.com/justcallmekoko/ESP32Marauder) | Wi-Fi and Bluetooth offensive and recon suite | Overlaps on scanning and pcap capture; adds network checks for the network you are on (captive portal, DNS and TLS interception, ARP spoofing). |
| [M5Launcher](https://github.com/bmorcelli/Launcher) | Boot menu that loads other firmwares from SD | everyday-stick is one firmware with its own launcher; the StickS3 has no SD slot. |
| UIFlow (factory firmware) | MicroPython and block programming | everyday-stick is a finished tool, not a programming environment. |

What you give up: no SD card apps, no scripting, no attack features, and support for exactly one
device. What you get: iPhone notifications and calls over Bluetooth, a voice memo recorder whose
memos end up transcribed in your notes, and a battery-first design (light sleep, radios off when no app needs them, a
battery log you can read back).

## How it works

```mermaid
flowchart LR
    subgraph in["Input"]
        keys["Front key A, side key B,<br/>power key (PMIC)"]
        cli["USB serial console"]
    end
    subgraph core["Core (core/)"]
        nav["Launcher and app stack"]
        radio["Radio owner:<br/>Wi-Fi or BLE, never both"]
        power["Power policy: DFS 240/80 MHz,<br/>light sleep, screen off"]
        cfg["Config cache over NVS"]
    end
    subgraph apps["Apps (apps/)"]
        mods["8 modules, 66 apps"]
    end
    subgraph out["Output"]
        lcd["LVGL 9 on the 135x240 LCD"]
        hw["Speaker, IR LED, LED, Grove port"]
    end
    keys --> nav
    cli --> nav
    nav --> mods
    mods --> radio
    mods --> lcd
    mods --> hw
    power --> lcd
```

Each app is a small struct with enter, leave, key and tick functions ([docs/APPS.md](docs/APPS.md)).
The main loop runs keys, the console, LVGL and the power policy on one core; network and Bluetooth
work runs on jobs on the other core so the screen never waits for the radio. Wi-Fi and Bluetooth share
one antenna, so one module owns the radio at a time and gives it back when its app closes.

## Quickstart

You need an M5StickS3, a USB-C cable and [esptool](https://docs.espressif.com/projects/esptool/)
(`pip install esptool`).

1. Back up the stick's original firmware. It is the only way back to the factory state:
   ```sh
   esptool.py -p /dev/cu.usbmodemXXXX read_flash 0 0x800000 factory-8MB.bin
   ```
2. Download `everyday-stick-full.bin` from the
   [latest release](https://github.com/mhrsntrk/everyday-stick/releases/latest), check it against
   `SHA256SUMS`, and flash it:
   ```sh
   esptool.py -p /dev/cu.usbmodemXXXX write_flash 0 everyday-stick-full.bin
   ```
3. Open a serial console on the same port (115200 baud, or `tools/py` from a checkout).
4. Save your Wi-Fi network: `wifi add <ssid> <password>`.
5. To get iPhone notifications, open NOTIFY on the stick, press A to open a 60 second pairing
   window, pair from the iPhone's Bluetooth settings and confirm the code by holding A.

### Keys

| Key | Tap | Hold |
|---|---|---|
| A (front) | Select, run | Second action, shown hollow in the key bar |
| B (side) | Next item | Back |
| Power | Back (wakes the screen when off) | 2 s: power off |

The first press on a dark screen only wakes it. There is no tilt input: it fires while you are
lying down or walking.

### Updates

SYSTEM, then OTA, then A. The stick checks the
[latest release](https://github.com/mhrsntrk/everyday-stick/releases/latest), installs it only if
the version is newer and the image is signed with the release key, and restarts. An image that
does not run for 30 seconds rolls back to the previous one. The stick drops its Bluetooth link
while it downloads.

## What you get

| # | Module | Apps |
|---|---|---|
| 01 | Memo | Record (hold A), takes, sync: Opus recordings (about 14 minutes fit) queued offline and uploaded to your own server, which transcribes them locally ([server/](server/README.md)) |
| 02 | Notify | iPhone notifications and calls over ANCS: read, clear, answer or decline a call |
| 03 | Wi-Fi | Scan, signal hunter, channels, net check (captive portal, DNS hijack, NXDOMAIN rewriting, TLS interception, ARP spoofing), evil twin and deauth watch, LAN scan, net tools (ping, traceroute, DNS, public IP, speed test), pcap capture, crowd meter, Wi-Fi QR, Flock camera watch, drone Remote ID |
| 04 | BLE | Scan, tracker detector (AirTag, Find My, Tile, DULT), finder, GATT explorer, beacons, BLE spam watch, Flipper detector, skimmer check, media remote (HID volume and playback), Remote ID |
| 05 | IR | TV, AC and projector remotes, learn and replay, decoder, timing, macros, sleep timer, rooms |
| 06 | Glance | Planes overhead (adsb.lol), Wake-on-LAN, Home Assistant |
| 07 | Utils | Clock, stopwatch, timer, pomodoro, alarm, metronome, level, inclinometer, steps, dB meter, tuner, tone, vibration, torch, tally, Morse, screen test, coin, dice, random, files, system |
| 08 | Grove | I2C scan, sensors, UART, GPS, continuity (needs a Grove unit) |

Plus a day, night and automatic theme (night 20:00 to 07:00), a clock set from the iPhone or NTP, and
a battery log on the stick (`batt dump`).

## Privacy and security

- **Nothing leaves the stick unless an app you opened sends it.** There is no analytics, no account
  and no background phone-home. Wi-Fi stays off until an app needs it and is switched off again
  when you leave.
- **Network traffic, by app:** net check talks to `connectivitycheck.gstatic.com`,
  `cloudflare-dns.com` (DNS over HTTPS) and a few well-known sites for TLS checks; net tools to
  `ipinfo.io` and `speed.cloudflare.com`; planes to `api.adsb.lol` with your saved coordinates;
  the clock to `pool.ntp.org`; updates to this repository's releases. Memo upload, Home Assistant
  and Wake-on-LAN talk only to addresses you configure; the reference memo server transcribes on
  your own machine.
- **Notifications stay on the stick** in RAM and are gone when it restarts. Pairing needs a window
  you open on the stick and a numeric code you confirm by holding a key.
- **Updates are signed.** An over-the-air image is installed only if it carries an RSA-3072
  signature from the release key. This is ESP-IDF's signed-app check without secure boot: no
  eFuses are burned, so USB flashing still accepts any image and the stick stays yours to reflash.
- **Your Wi-Fi password is stored in plain NVS.** Flash encryption is off because enabling it burns
  eFuses for good. Anyone holding the stick with a USB cable can read it.
- **Passive by design.** The only transmissions are the ones a normal client makes (scans,
  connections, pings) plus infrared remote codes you send.

Report vulnerabilities as described in [SECURITY.md](SECURITY.md).

## Building from source

Requires [ESP-IDF 5.5.7](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32s3/get-started/)
installed at `~/esp/esp-idf-v5.5.7`.

```sh
tools/fetch-deps.sh     # pinned M5Unified and M5GFX into firmware/components
tools/build.sh          # firmware/build/everyday-stick.bin
tools/flash.sh          # refuses without a factory backup in hw/backup/
```

Builds are signed, so a build needs a key at `firmware/signing_key.pem`. A fork makes its own and
points `OTA_DEFAULT_URL` in `firmware/main/apps/sys_app.cpp` at its own releases:

```sh
espsecure.py generate_signing_key --version 2 --scheme rsa3072 ~/.everyday-stick/signing_key.pem
ln -s ~/.everyday-stick/signing_key.pem firmware/signing_key.pem
```

Keep the key out of the repository and back it up: without it the stick accepts no further
updates over the air until it is reflashed over USB.

Releases are made with `tools/release.sh` after bumping `firmware/version.txt`. It builds, checks
the signature, tags, and publishes the image and its SHA-256 as a GitHub release.

The firmware has a line-based console on USB serial (`help` lists every command). `tools/py`
drives it: `tools/py cmd "stat"`, `tools/py shot out.png`, `tools/py run tools/tests/wifi.txt`.
The scripts in `tools/tests/` open every app, inject Bluetooth advertisements and notifications,
and take screenshots; `tools/perf.sh <app>` profiles one app.

## Project status

Young, and honest about it.

- **Tested on the device:** every app opens and renders in both themes; the test scripts pass;
  Wi-Fi tools on a real network; iPhone notifications and the clock from the iPhone; tracker,
  spam and skimmer detection against injected advertisements; memo recording and playback;
  signed over-the-air updates from GitHub releases with a reboot into the new image.
- **Built but not yet in daily use:** a full day on battery, IR against real TVs and air
  conditioners, Home Assistant, Grove sensors other than GPS. Memo upload and transcription work
  end to end on a home network but are new.
- **One device only.** Pins, the PMIC and the display are StickS3 specific.

Issues and pull requests are welcome; see [CONTRIBUTING.md](CONTRIBUTING.md).

## Non-goals

No attack transmitters, ever: no deauth, beacon or BLE spam, BadUSB, evil portals or TV-B-Gone.
No password vault or TOTP: a stick that is easy to lose should not hold secrets. No games. No
compass (there is no magnetometer). Nothing that only works while plugged in.

## Using an agent

[`AGENTS.md`](AGENTS.md) (also readable as `CLAUDE.md`) carries the build, flash and test commands,
the rules that are not style preferences, and the traps this repository has already hit.

## Documentation

- [docs/APPS.md](docs/APPS.md): writing an app, the UI helpers, system services, memory and power.
- [docs/MEMO_UPLOAD.md](docs/MEMO_UPLOAD.md): the HTTP contract for a memo upload server.
- [server/README.md](server/README.md): the reference memo server (whisper.cpp, Markdown notes).
- [PRODUCT.md](PRODUCT.md) and [DESIGN.md](DESIGN.md): the product brief and the visual system.
- [CHANGELOG.md](CHANGELOG.md): what changed in each release.
- [SECURITY.md](SECURITY.md): reporting a vulnerability.

## License

MIT. See [LICENSE](LICENSE).

## Third-party

The interface is set in [Departure Mono](https://departuremono.com/) by Helena Zhang, converted to
LVGL bitmap fonts in `firmware/main/fonts/`, under the SIL Open Font License 1.1
(`mockups/fonts/DepartureMono-1.500/LICENSE`). Built on
[ESP-IDF](https://github.com/espressif/esp-idf) (Apache 2.0), [LVGL](https://lvgl.io) (MIT) and
[M5Unified](https://github.com/m5stack/M5Unified) and [M5GFX](https://github.com/m5stack/M5GFX)
(MIT), fetched at pinned commits by `tools/fetch-deps.sh`. The Wi-Fi vendor table is generated
from the IEEE OUI registry by `tools/gen_wifi_oui.py`.
