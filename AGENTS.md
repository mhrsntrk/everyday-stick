# Working on everyday-stick with a coding agent

Conventions and traps for anyone, human or agent, changing this repository. Read `PRODUCT.md` for
what the product is, `DESIGN.md` before touching anything with a pixel in it, and `docs/APPS.md`
before writing an app.

Also readable as `CLAUDE.md`; the file is symlinked so both conventions find it.

## Commands

```sh
tools/fetch-deps.sh                     # once: pinned M5Unified + M5GFX into firmware/components
tools/build.sh                          # prints only diagnostics and BUILD OK / FAILED
tools/flash.sh                          # USB flash; refuses without hw/backup/factory-*.bin
tools/py cmd "stat" "ble.dump"          # console commands; every reply ends with #END
tools/py shot out.png                   # framebuffer screenshot at 3x
tools/py run tools/tests/<suite>.txt    # scripted run: open, key, inject, sleep, shot, sync-time
tools/py log 30                         # raw serial for 30 s (#EVT lines are async events)
tools/perf.sh <app-id> [settle]         # CPU and redraw cost of one app
NOTES="..." tools/release.sh            # bump firmware/version.txt first; signed GitHub release
```

ESP-IDF 5.5.7 is expected at `~/esp/esp-idf-v5.5.7`. Changing `firmware/sdkconfig.defaults` only
takes effect after deleting `firmware/sdkconfig`.

## Rules that are not style preferences

**Never flash a stick without a full backup of its flash.** `tools/flash.sh` enforces it. The
factory image is the only way back to UIFlow.

**Never burn eFuses.** No flash encryption, no secure boot, no `espefuse.py`. They are permanent
and the owner's decision. Update signing is the software-only check
(`SECURE_SIGNED_APPS_NO_SECURE_BOOT`).

**The signing key never enters the repository.** `firmware/signing_key.pem` is a gitignored
symlink to a key kept outside the tree. Never print, copy or commit it.

**No attack transmitters.** No deauth, beacon or BLE spam, BadUSB, evil portals, IR jammers. This
is a product decision, stated in the README; pull requests adding one are closed.

**No tilt input.** The IMU drives only the apps that measure motion (level, steps, vibration).
Tilt navigation was removed because it fired while lying down.

**Static RAM is full.** `firmware/main/linker.lf` puts libmain `.bss` and the LVGL pool in PSRAM,
so a plain `static` buffer lives in PSRAM. Anything touched from an ISR, the light-sleep path or
flash-disabled code must be `DRAM_ATTR`. Keep `stat` big= (largest internal block) above 60 KB
after every change; the Wi-Fi and TLS stacks need it.

**One radio at a time.** Wi-Fi and BLE share the antenna and `g_radio` (`core/sys.h`) says which
one is up. Apps bring Wi-Fi up through `wifi_up()` / `wifi_connect_known()` and BLE through
`apps/ble_core.h`, and drop it in `leave()` (`radio_owner_ok()` in `apps/xmod.h` tells a background
job whether it may). Do not call `esp_wifi_*` or start NimBLE directly from an app.

**Never block the UI loop.** Network work runs as jobs off the UI thread (`netjob_submit()` in
`apps/xmod.h`, or the Wi-Fi module's own workers on core 1); results reach the UI with `ui_post()`.
The main loop is on the task watchdog (15 s) because the power key is firmware-owned: a stalled
loop reboots, which is the escape hatch.

**I2C belongs to the UI thread.** The PMIC, IMU, RTC and codec share one bus. Callbacks from
NimBLE or esp_timer hand work to the UI thread with `ui_post`.

**Redraw only on change.** Ticks compare a signature of what they show before touching LVGL
(`ui_set_text` already skips identical text). A full-screen redraw costs about 24 ms.

**Plain text on screen.** Uppercase labels, no em-dashes, terse. The key bar shows a filled cap
for a tap and a hollow cap for a hold.

## Testing

There is no host test suite: the device is the test bench. After a change, flash and run the
suites that touch it (all of them after a core change):

```sh
for t in ble ble_detect ble_follow features wifi utils utils_func memo ir colors night power; do
  tools/py run tools/tests/$t.txt > /tmp/$t.log 2>&1; echo "$t rc=$?"
done
grep -aE "^E \(|Guru|abort|assert" /tmp/*.log
```

Expected noise: path-guard `ERR` lines from deliberate bad input. Suites must leave settings as
they found them (one used to turn notifications off and never back on), and a suite that records
a memo sets `memo_auto 0` and deletes its takes (`memo del last`) before anything can upload them
to a real server.

`sleeptest` on USB can make the stick vanish from USB until replugged; test light sleep on battery
and read `batt dump` afterwards.

## Traps already hit

- `grep` on serial logs needs `-a`: the stream contains binary bytes.
- A task always reads the CPU at 240 MHz: DFS boosts busy cores through FreeRTOS locks, so measure
  with `pm` and `perf`, not from inside a task.
- The PM1 PMIC resets the ESP on a single power-key click by default; `pwrkey_init()` turns that
  off along with double-click power-off and long-press download mode.
- The Grove 5 V boost was on from boot and drew current all day; it now runs only while a Grove
  app is open (`grove_power`).
- BLE blocked light sleep until modem sleep on the main crystal was enabled.
- The stick has no reliable time after power loss: the clock comes from the iPhone (Current Time
  Service) and NTP.
- An OTA image must survive 30 s of the main loop or the bootloader rolls back.
