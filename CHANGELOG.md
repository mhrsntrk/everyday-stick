# Changelog

## 0.3.1 (2026-12-20)

- Deleting a memo while it plays stops playback first; before, the delete failed because the file
  was still open.

## 0.3.0 (2026-12-20)

- Voice memos are recorded as Opus (16 kbps, about 2 KB per second) instead of IMA ADPCM: about
  14 minutes fit on the stick instead of 3, and uploads are four times smaller. Files are Ogg
  Opus (`.opus`); the upload contract changed accordingly (`docs/MEMO_UPLOAD.md`).
- Reference memo server in `server/`: receives uploads on the home network, transcribes them
  locally with whisper.cpp (language auto-detected, silence skipped) and writes Markdown notes.
- Memo uploads now run while the iPhone is connected; the iPhone link comes back by itself a few
  seconds later.
- iPhone notifications come back automatically after any app used Wi-Fi (net tools, glance,
  updates). Before, they stayed off until NOTIFY was opened.
- Fixed: a saved `memo_url` longer than 7 characters was reported as not set.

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
