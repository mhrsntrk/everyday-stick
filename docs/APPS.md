# Writing apps for everyday-stick

Firmware: ESP-IDF v5.5.7 + LVGL 9.2 + M5Unified, target M5StickS3 (ESP32-S3, 8 MB flash, 8 MB octal PSRAM).
Screen 135x240 portrait. Read `DESIGN.md` (visual rules) and `PRODUCT.md` (feature list) at the repo root.

## Build

```
tools/fetch-deps.sh          # once per checkout: pinned M5Unified/M5GFX into firmware/components
tools/build.sh               # prints only diagnostics + "BUILD OK"
```
Do not flash or open the serial port; the integrator owns the single device.

## Files and registration

Each module owns `firmware/main/apps/<module>_apps.cpp` (plus extra `<module>_*.cpp` files if needed) and one
register function `<module>_apps_register()`, already listed in `apps/apps.cpp`. Register each app with
`modules_add_child(<module number>, &APP)`. Module numbers: 1 MEMO, 2 NOTIFY, 3 WIFI, 4 BLE, 5 IR, 6 GLANCE,
7 UTILS, 8 GROVE. Use `modules_set_info(n, fn)` for the launcher's right-column live value (max 3 chars).
Do not edit core/ or ui/ files; if you need a core change, describe it in your report.

## App struct (core/app.h)

```c++
static const App APP = {"wifi.scan", "WIFI SCAN", 3, enter, leave, key, tick, /*modal*/false, /*tick_ms*/500};
```
- `enter(lv_obj_t* root)`: root is the 135x210 area between the status band and key strip. Call
  `ui_title(root, module, "NAME", "sub")` first, then build into `ui_body(root)` (135x191, y=0 at body top).
  Set the key strip with `ui_keys("A LABEL", a_is_hold, "B LABEL", b_is_hold)` (labels max ~7 chars each).
- `key(Key k)`: return true if handled. Keys: `K_A_TAP, K_A_HOLD, K_A_UP, K_A_DOWN, K_B_TAP, K_B_HOLD, K_B_UP,
  K_B_DOWN`. HOLD fires once at 600 ms; UP follows a hold on release.
- `tick(now_ms)`: periodic, on the UI thread. `leave()`: stop radios/tasks/timers you started.
- Everything LVGL must run on the UI thread. Background FreeRTOS tasks hand results over with `ui_post(fn, arg)`
  or by writing into a mutex/volatile struct that `tick` reads.

## Key grammar (binding, from DESIGN.md)

Filled keycap = tap, hollow keycap = hold. **Hold B is BACK on every app screen; never use K_B_HOLD for an app
action** (return false so the framework navigates back). Destructive or recording actions are holds on A.
A modal screen (incoming call) sets `modal=true` and handles both holds itself.
There is no tilt input: every action must be reachable with A tap, A hold and B tap (hold B is always back).
A single click of the power key is BACK too (main.cpp injects K_B_HOLD unless the app is modal); it also wakes the
screen. Holding it 2 s powers off (OFF screen, battery log flushed). The PM1's own single-click reset, double-click
power-off and long-press download mode are all disabled at boot (BTN_CFG 0x49/0x4A); the key is polled from
BTN_STATUS 0x48. Because no hardware escape is left, the UI loop is on the task watchdog (15 s, panic = reboot).
USB flashing does not need the PM1 download mode. The green LED (PM1 LED_EN, on/off only) is off with the screen on
and pulses 30 ms every 30 s with it off (cfg led / `led on|off|pulse`).

## UI helpers (ui/ui.h)

`ui_text(parent,x,y,txt,S11|S22|S44,color)`, `ui_text_r` (right-aligned at x), `ui_set_text/ui_set_textf`,
`ui_stamp`, `ui_rect`, `ui_box` (1px outline), `ui_hline`, `ui_dash`, `ui_bits` (pixel art rows),
`ui_pnum` (3x5 numerals), `ui_icon(IC_WIFI...)`, `Menu` + `menu_build/menu_set/menu_render/menu_next/menu_prev`
(18-19px rows, orange selection, scroll marker), `fmt(...)` (rotating static printf buffer).
Palette `P.paper, P.console, P.key, P.ink, P.soft, P.rule, P.orange, P.red, P.redtext, P.green, P.onOrange`.
Fonts: Departure Mono 11/22/44 px only (7/14/28 px advance). Body width 127 px = 18 chars at 11px,
9 chars at 22px, 4 chars at 44px. Text on orange uses `P.onOrange`. Red fill only for alerts; red text uses
`P.redtext`. Rows/lines: 1px. No gradients, shadows, emoji.

Full-screen apps (torch, screen test) may call `ui_keys_hidden(true)` and `ui_status_hidden(true)`; the next
app always gets both back, because `ui_clear_app()` restores them.

Rebuilding a screen: `lv_obj_clean(container)` and redraw is fine (screens are tiny). Avoid creating thousands
of objects per tick; for graphs use a few `ui_rect` bars or an `lv_canvas`.

## System services (core/sys.h)

- Settings: `cfg_get/cfg_set/cfg_get_int/cfg_set_int` (NVS, keys max 15 chars).
- Files: LittleFS at `/fs` (dirs `/fs/memo`, `/fs/ir`, `/fs/pcap`, `/fs/logs`), ~1.9 MB total.
- Radios: `wifi_up()` (STA started, no connect), `wifi_connect_known(ms)`, `wifi_connected()`, `wifi_down()`;
  `ble_up()` (NimBLE host synced), `ble_down()`. Only one radio at a time; call down in `leave()`.
  `g_radio` drives the status band; `g_dirty_status = true` to refresh it.
- Time: `time(nullptr)` is UTC; local = + `tz_offset_min()*60`. `time_valid()`.
- `power_info()` (pct, volts, charging, usb), `now_ms()`.
- Audio: `M5.Speaker` and `M5.Mic` share the ES8311 codec; call `M5.Mic.begin()` / `M5.Speaker.begin()` when
  needed and `.end()` in `leave()`. Never run both at once. IR receive requires the speaker amp off.
- IMU: `M5.Imu.getAccel(&ax,&ay,&az)` (g), `getGyro`. No magnetometer.
- Pins: IR TX G46, IR RX G42 (use RMT), Grove G9 (yellow) / G10 (white), internal I2C SDA G47 / SCL G48
  (BMI270 0x68, M5PM1 0x6E, ES8311 0x18; use `M5.In_I2C`), Grove I2C via `M5.Ex_I2C` on G9/G10.

## Memory

Internal RAM is the scarce resource: Wi-Fi and BLE drivers need contiguous internal DMA buffers when a
radio starts. `main/linker.lf` places every zero-initialised static of this component (and LVGL's 64 KB
pool) in PSRAM, so a `static` buffer costs no internal RAM. Rules:
- Never hand a static buffer to hardware as a DMA target or touch it from an IRAM interrupt handler.
  Drivers (I2S, RMT, SPI) keep their own internal buffers; pass yours to their copy APIs only.
- Big runtime allocations: `heap_caps_malloc(n, MALLOC_CAP_SPIRAM)` unless a driver needs internal memory.
- `stat` prints `heap` (internal free), `big` (largest internal block) and `minheap`. Keep `big` above
  ~60 KB after exercising your app, or Wi-Fi may fail to start (`esf_buf_setup_static: alloc eb fail`).

## Radios and capture

- `wifi_down()` deinits the Wi-Fi driver to hand its RAM back; `wifi_up()` reinits it. Netif and event loop
  stay. Don't cache driver state across apps.
- IR receive: while `g_ir_capture` (apps/ir_core.h) is true, the main loop stops polling the PMIC (status band,
  power key, `stat`) because PMIC I2C traffic causes false pulses on G42. Keys are read from GPIO directly.
- Modal pushes (incoming call, BLE pairing, alarm ring) run the current app's `leave()`. An app must survive
  that: save state in `leave()` (memo saves a take in progress) and restore in `enter()`.

## CLI hooks

`cli_register("name", fn, "help")` (core/cli.h) adds a serial command for testing/config, e.g. `ir send nec 0x20DF10EF`.
The integrator tests apps over serial with `open <id>`, `key a tap`, `key b hold`, `shot`. `open` resets to the
launcher first, so a script can open apps in any order. Test scripts live in `tools/tests/*.txt` and run with
`tools/py run tools/tests/<module>.txt` (lines: a command, `sleep <s>`, or `shot <png>`). `lvdbg` prints LVGL
memory, object counts and a forced full-redraw time.
Print machine-readable lines prefixed with `#EVT` for asynchronous results worth asserting in tests.

## Performance and power

Measured on the device (`tools/perf.sh <app>`, `lvdbg`, `pm`), 2026-12-20:

| | before | after |
|---|---|---|
| Main loop, launcher idle (share of core 0) | 31% | 3.6% |
| Main loop, METRONOME / TIMER open | 60% / 51% | 3.4% / 3.8% |
| Full-screen redraw (render + SPI) | 39.4 ms | 24.0 ms (10.7 + 13.3) |
| Time at 80 MHz, screen on, launcher | 0% (fixed 240) | ~72% |

Rules that keep it there:
- `cfg_get_int` is served from a RAM cache; `cfg_set_int` skips unchanged values. Every write to the `cfg`
  namespace must go through `cfg_set_int`/`cfg_set`/`cfg_erase`.
- `ui_set_text`/`ui_set_textf`/`ui_title_sub` skip identical text. Ticks should still return early when
  nothing they show has changed, and update widgets in place instead of `lv_obj_clean` + rebuild.
- Screen off: LVGL invalidation is disabled (timers still run), the loop polls every
  25 ms. Apps pause scans and redraws while `power_screen_off()`; TRACKERS keeps a 2% duty scan.
- DFS 240/80 MHz with no lock of our own: FreeRTOS boosts a busy core. No light sleep (USB console, key wake).
- PSRAM 80 MHz, I-cache 32 KB, D-cache 64 B lines. The SPI push (13.3 ms at 40 MHz) is the redraw floor.
- `fmt()` keeps one buffer ring per core; Wi-Fi jobs run on core 1.
- Standby saver (`core/saver.cpp`): screen off, on battery, and one of the apps in `quiet_app()` open. The loop
  waits up to 100 ms; keys A and B wake it through a level interrupt that is also a light-sleep wake source. The
  BMI270 samples at 25 Hz into its FIFO with the gyro off, and `utils_steps_sample()` drains it once a second.
  An LVGL timer shorter than 100 ms still sets the pace, so do not leave one running in the background. On USB,
  `saver force` turns it on without light sleep.
- Low battery (`core/lowbatt.cpp`): smoothed millivolts, warnings at 3420 and 3340 mV, power-off at 3300 mV
  (cfg `lowbatt_mv`). The banner lives on `lv_layer_top()` and never takes keys or interrupts an app; the
  power-off runs the open app's `leave()` first. `batt fake <mv>` drives it on USB without powering off.
- Comparing power settings: `abtest on`, a day on battery, then compare the voltage slope per `var` in
  `batt dump`. Wakes per second alone do not predict drain.
- Wi-Fi apps leave in under ~200 ms: jobs sleep in 100 ms slices (`wf_sleep`) and `wf_stop` disconnects.
