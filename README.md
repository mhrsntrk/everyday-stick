# everyday-stick

Pocket multi-tool firmware for the [M5StickS3](https://docs.m5stack.com/en/core/StickS3) (ESP32-S3, 135x240 screen, two keys and a power key). A launcher of small apps that each do one job faster than unlocking a phone, built to be carried every day on battery.

Everything it does on the radio is passive or defensive. There are no attack transmitters: no deauth, no beacon or BLE spam, no BadUSB.

![screens](mockups/mockups-v2-3x.png)

## Modules

| # | Module | Apps |
|---|---|---|
| 01 | Memo | voice memo (offline recording, queued upload), sync |
| 02 | Notify | iPhone notifications and calls over ANCS |
| 03 | Wi-Fi | scanner, channels, signal hunter, net check (captive portal, DNS, TLS, ARP), evil twin and deauth watch, LAN scan, ports, ping, traceroute, DNS, public IP, speed test, pcap, drone Remote ID, Wi-Fi QR |
| 04 | BLE | scanner, tracker detector (AirTag, Find My, DULT), finder, beacons, GATT explorer, spam watch, skimmer check, media remote (HID) |
| 05 | IR | TV, AC and projector remotes, learn and replay, decoder, macros, rooms, sleep timer |
| 06 | Glance | planes overhead (adsb.lol), Wake-on-LAN, Home Assistant |
| 07 | Utils | clock, timers, stopwatch, pomodoro, alarm, metronome, level, step counter, dB meter, tuner, tone, torch, tally, Morse, files, system |
| 08 | Grove | I2C scan, sensors, UART, GPS, continuity |

Keys: front key (A) selects, side key (B) moves, holding B or clicking the power key goes back, holding the power key for 2 s powers off. See [docs/APPS.md](docs/APPS.md) for the app API and [DESIGN.md](DESIGN.md) for the visual system.

## Build

Requires [ESP-IDF 5.5.7](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32s3/get-started/) at `~/esp/esp-idf-v5.5.7`.

```sh
tools/fetch-deps.sh       # pinned M5Unified and M5GFX into firmware/components
tools/build.sh
```

Release images are signed (see Signing), so a build also needs a key at `firmware/signing_key.pem`.

## Flash over USB

Back up the stick's original flash first. `tools/flash.sh` refuses to run without a backup in `hw/backup/`:

```sh
source ~/esp/esp-idf-v5.5.7/export.sh
esptool.py -p /dev/cu.usbmodemXXXX read_flash 0 0x800000 hw/backup/factory-8MB-$(date +%Y%m%d).bin
tools/flash.sh
```

## Updates over the air

SYSTEM > OTA > A checks the latest [GitHub release](https://github.com/mhrsntrk/everyday-stick/releases/latest) and installs it if the version is newer. The image must be signed with the same key as the firmware already on the stick, and a new image that does not run for 30 s rolls back to the previous one. `cfg set ota_url <url>` on the serial console points it at another server.

## Signing

OTA images are checked against an RSA-3072 key (ESP-IDF signed apps without secure boot). This is a software check only: no eFuses are burned, and USB flashing still accepts any image.

A fork needs its own key, flashed once over USB, and its own release URL (`OTA_DEFAULT_URL` in `firmware/main/apps/sys_app.cpp`):

```sh
espsecure.py generate_signing_key --version 2 --scheme rsa3072 ~/.everyday-stick/signing_key.pem
ln -s ~/.everyday-stick/signing_key.pem firmware/signing_key.pem
```

Keep the key out of the repository and back it up. Without it, the firmware on your stick accepts no further OTA updates until it is reflashed over USB.

## Serial console and tests

The firmware has a line-based console on USB serial (`help` lists commands). `tools/py cmd "stat"` sends a command, `tools/py run tools/tests/<suite>.txt` runs a test script, `tools/perf.sh <app>` profiles an app.

## License

MIT, see [LICENSE](LICENSE). The Departure Mono font is under the SIL Open Font License (`mockups/fonts/DepartureMono-1.500/LICENSE`). M5Unified, M5GFX and LVGL are MIT licensed.
