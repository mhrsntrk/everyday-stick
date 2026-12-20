// Small shared UI pieces for the BLE + NOTIFY apps (implemented in ble_apps.cpp).
#pragma once
#include "ui.h"
#include "ble_core.h"
#include "sys.h"
#include <string.h>

// Cheap change signature (FNV-1a) of everything a screen shows: rebuild only when it changes.
struct BlSig {
    uint32_t h = 2166136261u;
    void add(const void* p, size_t n) { const uint8_t* b = (const uint8_t*)p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; } }
    void i(int v) { add(&v, sizeof v); }
    void s(const char* x) { if (x) add(x, strlen(x)); i(-1); }
    void addr(const ble_addr_t& a) { add(a.val, 6); i(a.type); }
    void rssi(int r) { i(r >> 1); }   // 2 dB steps
};
// Screen on/off edge detector for scan apps (call from tick): +1 just went off, -1 just woke, 0 no change.
struct BlScreen {
    bool off = false;
    void reset() { off = false; }   // at enter: a screen that is already off reports +1 on the first poll
    int poll() { bool o = power_screen_off(); if (o == off) return 0; off = o; return o ? 1 : -1; }
};

// 24px two-line list row (DESIGN.md list-row). Returns the row object.
lv_obj_t* bl_row(lv_obj_t* parent, int y, bool sel, const char* top, const char* top_r,
                 const char* bot, const char* bot_r, const char* stamp = nullptr, lv_color_t stamp_c = lv_color_hex(0x1B1B1B));
// Clip a string to n characters (rotating buffer).
const char* bl_clip(const char* s, int n);
// Keep `sel` inside a window of `vis` rows starting at `top`.
void bl_scroll(int sel, int count, int vis, int* top);
// Body text for an empty list (centered-ish soft lines, '\n' separated).
void bl_empty(lv_obj_t* body, int y, const char* big, const char* soft);

// Scrolling page of 18-char lines (detail screens).
struct BlLines {
    char l[40][19];
    int n = 0, off = 0;
    void clear() { n = 0; off = 0; }
    void add(const char* s);                       // clipped to 18 chars
    void addf(const char* f, ...);
    void kv(const char* k, const char* v);         // label left, value right-aligned in 18 columns
    void hex(const uint8_t* d, int len);           // 9 bytes per line
    void wrap(const char* s);                      // word-wrap a long string
};
void bl_lines_render(lv_obj_t* parent, int y, int rows, BlLines& L);   // soft labels where a line starts with '~'
void bl_lines_page(BlLines& L, int rows);                              // advance one page (wraps)

// Hand a target to the FINDER app and open it.
void ble_find_open(const ble_addr_t& a, const char* label);
// Shared snapshot buffer (PSRAM), BLEC_MAX_DEVS entries; valid on the UI thread.
BleDev* bl_snapbuf();
// Decode advertising data of a device into readable lines (scanner detail).
void bl_decode_adv(const BleDev& v, BlLines& L);
// Device label: name, else beacon/tracker hint, else company, else "UNKNOWN".
const char* bl_dev_label(const BleDev& v);

// Register functions of the BLE module files.
void ble_trackers_register();
void ble_detect_register();
void ble_gatt_register();
void ble_media_register();
