// Module 03 WIFI: shared engine (radio lifecycle, background jobs, scan cache,
// promiscuous dispatch, OUI lookup, drawing helpers). Passive / defensive only.
#pragma once
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "esp_wifi.h"
#include <stdint.h>
#include <stddef.h>

#define WF_MOD 3

// ---------- scan cache ----------
struct WfAp {
    uint8_t bssid[6];
    char ssid[33];
    int8_t rssi;
    uint8_t ch;
    uint8_t auth;      // wifi_auth_mode_t
    uint8_t wps;
    uint8_t phy;       // bit0 b, bit1 g, bit2 n, bit3 ax
    uint8_t twin;      // evil-twin heuristic flag
};
#define WF_MAX_AP 64
extern WfAp g_aps[WF_MAX_AP];      // sorted by RSSI, strongest first (UI thread reads, job writes under wf_lock)
extern int g_naps;
extern volatile uint32_t g_scan_seq;   // bumps after each completed scan
extern volatile int g_scan_ms;         // duration of the last full scan

// ---------- radio lifecycle ----------
bool wf_up();                 // wifi_up() + country code (13 channels); safe from any task
void wf_handoff();            // the next wf_leave() keeps the radio up (pushing a wifi sub-screen)
void wf_push(const App* a);   // wf_handoff() + nav_push(a)
void wf_leave();              // cancel jobs, stop scan/promisc, wifi_down() unless handed off
void wf_stop_activity();      // cancel jobs + stop scan/promisc, radio stays up

// ---------- background jobs ----------
// A job runs in its own FreeRTOS task with the generation that was current when it started.
// wf_leave() bumps the generation; a stale job must stop without touching radio or UI state.
typedef void (*wf_job_fn)(uint32_t gen, void* arg);
uint32_t wf_gen();
bool wf_alive(uint32_t gen);
bool wf_run(wf_job_fn fn, void* arg, const char* name, int stack = 8192);
bool wf_job_running();
// Job-side sleep in 100 ms slices; returns false as soon as gen goes stale (caller should stop).
bool wf_sleep(uint32_t gen, int ms);
// UI-side: true when a periodic rescan is due. Rescans pause while the screen is off; on wake the
// overdue period makes the next call fire at once.
bool wf_rescan_due(uint32_t now, uint32_t last, uint32_t period_ms);
void wf_lock();
void wf_unlock();
bool wf_lock_alive(uint32_t gen);    // takes the lock; returns false (unlocked) if gen is stale
void wf_radio_lock();                // serialises scans / connect between jobs
void wf_radio_unlock();
bool wf_connect(uint32_t gen, int timeout_ms);   // job-side: wifi_connect_known under the radio lock

// Full scan inside a job; fills g_aps under wf_lock. Returns AP count or -1.
int wf_scan_full(uint32_t gen);
void wf_scan_async();         // spawn a full scan job unless one is running
// Scan one channel for one BSSID (hunter). Returns RSSI or 0 if not seen. ch 0 = all channels.
int wf_scan_bssid(const uint8_t* bssid, int ch, uint8_t* ch_out);

// ---------- promiscuous ----------
bool wf_promisc(uint32_t filter_mask, wifi_promiscuous_cb_t cb, int ch);
void wf_promisc_off();
bool wf_channel(int ch);
int wf_channel_now();
void wf_hop_tick(uint32_t now, uint32_t dwell_ms, const uint8_t* list = nullptr, int n = 13);  // channel hopper (UI thread)

// ---------- helpers ----------
const char* wf_vendor(const uint8_t* mac);   // short vendor name or nullptr; LA bit -> "RANDOM"
bool wf_oui_known(const uint8_t* mac);
const char* wf_mac(const uint8_t* m);        // "AA:BB:CC:DD:EE:FF" (rotating buffer)
const char* wf_mac_tail(const uint8_t* m);   // "CC:DD:EE:FF"
const char* wf_auth(uint8_t a);              // short auth label
int wf_level(int rssi);                      // 1..4
const char* wf_clip(const char* s, int n);
// fmt() with per-core rotating buffers. ui's fmt() buffers are shared and unlocked; with jobs on core 1
// running truly parallel to the UI on core 0, a render could overwrite a job's string before it is printed.
// Files whose jobs format text #define fmt wf_fmt after their includes. wf_mac/wf_ip/wf_clip use it too.
const char* wf_fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
// Copy an air/network-sourced string (SSID, mDNS name, HTTP field, cert DN...) into dst, replacing bytes
// outside 0x20..0x7E with '?' and bounding the length (srclen < 0: NUL terminated). Use at the point of storage.
void wf_sanitize(char* dst, size_t dstsize, const char* src, int srclen = -1);   // clip to n chars (rotating buffer), "<hidden>" for empty
void wf_compute_twins(WfAp* aps, int n);
const char* wf_info();                       // launcher value

// Drawing
lv_obj_t* wf_bars(lv_obj_t* p, int x, int y, int level, lv_color_t c);   // 11x7 signal bars
// 13-channel histogram at y (27 px incl. bottom rule). vals[13], live = 1-based channel drawn orange (0 none).
void wf_hist(lv_obj_t* p, int y, const int* vals, int live, int px_per_unit, int max_h = 15);
lv_obj_t* wf_stamp_verdict(lv_obj_t* p, int right_x, int y, int v);   // 0 pending, 1 pass, 2 warn, 3 fail

// Current app's state dump for the `wifi.dump` CLI command (set in enter, cleared in leave)
extern void (*g_wf_dump)();

// Apps defined in the per-app files
extern const App WF_CHECK, WF_DEAUTH, WF_LAN, WF_TOOLS, WF_PCAP, WF_CROWD, WF_QR, WF_FLOCK, WF_RID;
void wifi_cli_register();

// Hunter target handoff from SCAN detail
extern uint8_t g_hunt_bssid[6];
extern bool g_hunt_preset;
extern const App WF_HUNT;
