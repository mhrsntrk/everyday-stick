// System services: storage, settings, power, radios, time.
#pragma once
#include <stdint.h>
#include <stddef.h>

// Settings (NVS namespace "cfg")
void cfg_init();
bool cfg_get(const char* key, char* out, size_t len);
void cfg_set(const char* key, const char* val);
int  cfg_get_int(const char* key, int def);
void cfg_set_int(const char* key, int v);
void cfg_erase(const char* key);

// Files (LittleFS at /fs)
void fs_init();
size_t fs_total();
size_t fs_used();
size_t fs_dir_bytes(const char* dir);

// Power / battery
struct PowerInfo { int pct; float volts; bool charging; bool usb; };
PowerInfo power_info();
void power_activity();          // any user action, resets dim timer
void power_loop(uint32_t now);  // dims/sleeps the screen
void power_off();
bool power_screen_off();
void power_cpu_policy();   // once at boot: DFS 240 MHz busy / 80 MHz idle
int  power_screen_state();      // 2 on, 1 dim, 0 off
bool power_usb();               // cached VBUS state, refreshed every 2 s
bool power_light_sleep();       // automatic light sleep currently allowed
uint32_t power_lit_sleeps();    // light sleeps with the screen lit since boot: anything but 0 is a flicker bug
void power_sleep_stats(uint64_t* slept_us, uint32_t* count);   // totals since boot
void power_sleep_test(int seconds);   // dev: screen off + light sleep even on USB (USB console drops meanwhile)
extern volatile uint32_t g_wakes;     // screen off -> on transitions since boot

// Grove 5 V (PM1 boost converter): off unless an app that powers a Grove unit holds it (refcounted)
void grove_power(bool on);

// Radio state (for status band)
enum Radio { R_NONE, R_WIFI, R_BLE };
extern volatile Radio g_radio;
extern volatile int g_memo_queue;

// Wi-Fi manager
bool wifi_up();                 // start STA stack (no connect)
void wifi_down();
bool wifi_connect_known(int timeout_ms);   // tries saved networks; true if got IP
bool wifi_connected();
void wifi_add(const char* ssid, const char* pass);
int  wifi_saved(char ssids[][33], int max);
void wifi_forget(const char* ssid);

// BLE (NimBLE) host lifecycle
bool ble_up();
void ble_down();

// Time
void time_init();
bool time_valid();
void time_set_epoch(int64_t epoch);
// From any task: set the clock (and the RTC) on the UI thread. tz_min < -900 leaves the zone alone.
// Sources: "phone" (BLE Current Time Service on connect), "ntp" (whenever Wi-Fi gets an IP).
void time_sync(int64_t epoch, int tz_min, const char* src);
int  tz_offset_min();           // local offset from UTC, minutes (cfg "tz")

// Misc
uint32_t now_ms();
extern bool g_dev_no_sleep;
