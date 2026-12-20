# Changelog

## 0.2.0 (2026-12-20)

First public release.

- Signed updates over the air from GitHub releases (SYSTEM, OTA), installed only when newer, with
  rollback if the new image does not run for 30 seconds.
- Clock set from the iPhone over Bluetooth on every connection, and from NTP whenever Wi-Fi
  connects.
- Power key: click goes back (or wakes the screen), hold 2 seconds to power off.
- Power: light sleep on battery with the screen off, also while the iPhone stays connected; the
  Grove 5 V supply runs only while a Grove app is open; the screen also sleeps on USB.
- Battery log on the stick (`batt dump`) for checking battery life after a day unplugged.
- Green LED off with the screen on, a short blink every 30 seconds with it off.
- Tilt navigation removed.
- Teal and red palette, day, night and automatic themes.
