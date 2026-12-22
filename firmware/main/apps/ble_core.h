// Shared BLE layer for modules 02 NOTIFY and 04 BLE.
// One NimBLE host (core ble_up/ble_down) shared by every BLE app and the background ANCS service:
//  - lifecycle: acquire/release by owner bit; the host goes down only when nobody holds it.
//  - one GATT server table (GAP, GATT, DIS, BAS, HID consumer control) installed after each host start.
//  - one peripheral role (advertising + up to 2 peer links: iPhone for ANCS/HID, Mac for HID).
//  - one scan engine: a single discovery feeding a mutex-guarded device table + per-packet hooks.
// GAP callbacks run on the NimBLE task; nothing here touches LVGL.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "host/ble_hs.h"

// ---------------- lifecycle ----------------
enum : uint8_t { BLEC_SCAN = 1, BLEC_GATT = 2, BLEC_NOTIFY = 4, BLEC_MEDIA = 8 };
bool blec_acquire(uint8_t who);       // UI thread only. Brings the host up if needed.
void blec_release(uint8_t who);       // UI thread only. Host goes down when no owner remains.
bool blec_ready();                    // host synced and our GATT table installed
uint8_t blec_owners();

// ---------------- scan engine ----------------
#define BLEC_MAX_DEVS 96
struct BleDev {
    ble_addr_t addr;
    int8_t rssi;          // last
    int8_t rssi_avg;      // smoothed
    uint8_t evtype;       // last non-scan-rsp PDU type (BLE_HCI_ADV_RPT_EVTYPE_*)
    bool connectable;
    uint32_t first_ms, last_ms, pkts;
    uint8_t adv_len, rsp_len;
    uint8_t adv[31], rsp[31];
    char name[21];
};
// Scan duty (interval/window, 0.625 ms units): FINDER 0x50/0x30 (60 %), LIST 0x100/0x30 (~19 %, lists and
// detectors), LOW 0x800/0x30 (~2 %, TRACKERS while the screen is off).
enum BlecDuty : uint8_t { BLEC_DUTY_FINDER, BLEC_DUTY_LIST, BLEC_DUTY_LOW };
// refcount-free: last caller's mode and duty win; safe to call repeatedly (restarts only on a change)
bool blec_scan_start(bool active, uint8_t duty = BLEC_DUTY_LIST);
void blec_scan_stop();
bool blec_scanning();
bool blec_scan_active_mode();
uint8_t blec_scan_duty();
int  blec_snapshot(BleDev* out, int max);        // copy, sorted by rssi_avg desc
// Unsorted copy (table order); max_age_ms > 0 keeps only devices heard within that many ms.
int  blec_snapshot_unsorted(BleDev* out, int max, uint32_t max_age_ms = 0);
bool blec_dev_get(const ble_addr_t* a, BleDev* out);
void blec_devs_clear();
int  blec_dev_count();

// Per-packet hook (runs on the NimBLE task, or the UI thread for injected packets). Keep it short.
typedef void (*blec_hook_fn)(const ble_addr_t* a, int8_t rssi, uint8_t evtype, const uint8_t* d, uint8_t len);
void blec_hook_add(blec_hook_fn f);
void blec_hook_remove(blec_hook_fn f);
// Feed a synthetic advertisement through the same path (CLI testing).
void blec_inject(const ble_addr_t* a, int8_t rssi, uint8_t evtype, const uint8_t* d, uint8_t len);

// Test clock: seconds, with a CLI-settable skew so 30-minute logic can be exercised over serial.
uint32_t blec_clock_s();
void blec_clock_skew(int32_t add_s);
const char* blec_clock_hhmm(uint32_t clock_s);   // local wall time if valid, else uptime "T+mm"

// ---------------- AD parsing helpers ----------------
const uint8_t* ad_find(const uint8_t* d, int len, uint8_t type, int* out_len, int nth = 0);
bool ad_has_uuid16(const uint8_t* d, int len, uint16_t uuid);       // 0x02/0x03 lists
const uint8_t* ad_svc_data16(const uint8_t* d, int len, uint16_t uuid, int* out_len); // payload after UUID
const uint8_t* ad_manuf(const uint8_t* d, int len, uint16_t* company, int* out_len);  // payload after company
// Same, looking at adv then scan response of a device.
bool dev_has_uuid16(const BleDev& v, uint16_t uuid);
const uint8_t* dev_svc_data16(const BleDev& v, uint16_t uuid, int* out_len);
const uint8_t* dev_manuf(const BleDev& v, uint16_t* company, int* out_len);
bool dev_name(const BleDev& v, char* out, int max);

const char* blec_company(uint16_t id);           // short uppercase name or nullptr
const char* blec_uuid16_name(uint16_t uuid);     // short uppercase name or nullptr
const char* blec_addr_str(const ble_addr_t& a);  // "3F:A1:00:11:22:33" (rotating buffer)
const char* blec_addr_short(const ble_addr_t& a);// "\xB7\xB73F:A1" style tail (UTF-8 middle dots)
const char* blec_addr_type(const ble_addr_t& a); // PUB / RND / RPA / NRP
bool blec_parse_addr(const char* s, ble_addr_t* out);   // "AA:BB:CC:DD:EE:FF[/r]"
int  blec_hex(const char* s, uint8_t* out, int max);    // hex string -> bytes
void blec_ascii(char* dst, const char* src, int max);   // UTF-8 -> printable ASCII (font has ASCII only)
int  blec_rssi_bars(int rssi);                          // 0..4

// ---------------- peripheral (advertising + links) ----------------
void blec_periph_want(uint8_t who, bool on);   // BLEC_NOTIFY / BLEC_MEDIA; advertise while anyone wants it
void blec_link_params(int* itvl_ms, int* latency);   // first peripheral link, zeros without one
int  blec_periph_links();                      // connected peers (peripheral role)
int  blec_periph_encrypted();                  // of which encrypted
bool blec_periph_advertising();
int  blec_periph_conn(int i);                  // conn handle of link i or -1
void blec_periph_disconnect_all();
void blec_unpair_all();
int  blec_bond_count();
void blec_set_battery(int pct);

// Pairing is only possible inside a window the user opens on the device (A tap PAIR in NOTIFY / MEDIA REMOTE).
// Outside it, advertising is connectable for bonded peers only (whitelist); with no bonds the stick stays silent.
// New pairings use LE Secure Connections numeric comparison: the 6 digits show on the stick (and the iPhone),
// the user confirms with hold A. Unauthenticated (Just Works) keys are refused.
void blec_pair_open(int secs);
void blec_pair_close();
bool blec_pair_open_now();
int  blec_pair_left_s();
bool blec_numcmp_pending(int* conn, uint32_t* key, uint32_t* since_ms);
// Accepts only if (shown_conn, shown_key) still match the pending request and the window is open.
void blec_numcmp_reply(int shown_conn, uint32_t shown_key, bool accept);
extern void (*g_blec_numcmp_ui)(uint32_t key);   // set by the BLE module: shows the confirm screen                // value served by Battery Service

// HID consumer-control report (module 04 MEDIA). bit: see HID_* in ble_core.cpp report map.
enum : uint8_t { HID_PLAY = 0x01, HID_NEXT = 0x02, HID_PREV = 0x04, HID_VOLUP = 0x08, HID_VOLDN = 0x10, HID_MUTE = 0x20 };
int  blec_hid_ready();                         // peers subscribed to the input report
bool blec_hid_press(uint8_t bits);             // press + release

// Implemented by the NOTIFY module; the peripheral GAP callback forwards link events there.
void notify_gap_event(struct ble_gap_event* e);
