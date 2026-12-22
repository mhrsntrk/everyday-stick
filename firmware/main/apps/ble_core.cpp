// Shared BLE layer (see ble_core.h). Owned by modules 02 NOTIFY + 04 BLE.
#include "ble_core.h"
#include "sys.h"
#include "app.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" void ble_store_config_init(void);
extern "C" int ble_hs_misc_restore_irks(void);
#include "esp_timer.h"

static const char* TAG = "blec";

// =====================================================================
// AD helpers
// =====================================================================
const uint8_t* ad_find(const uint8_t* d, int len, uint8_t type, int* out_len, int nth) {
    int i = 0;
    while (i + 1 < len) {
        int l = d[i];
        if (l == 0 || i + 1 + l > len) break;
        if (d[i + 1] == type) {
            if (nth-- == 0) { if (out_len) *out_len = l - 1; return d + i + 2; }
        }
        i += l + 1;
    }
    return nullptr;
}
bool ad_has_uuid16(const uint8_t* d, int len, uint16_t uuid) {
    for (uint8_t t = 0x02; t <= 0x03; t++) {
        int l; const uint8_t* p = ad_find(d, len, t, &l);
        if (!p) continue;
        for (int i = 0; i + 1 < l; i += 2) if ((p[i] | (p[i + 1] << 8)) == uuid) return true;
    }
    return false;
}
const uint8_t* ad_svc_data16(const uint8_t* d, int len, uint16_t uuid, int* out_len) {
    for (int n = 0; n < 4; n++) {
        int l; const uint8_t* p = ad_find(d, len, 0x16, &l, n);
        if (!p) return nullptr;
        if (l >= 2 && (p[0] | (p[1] << 8)) == uuid) { if (out_len) *out_len = l - 2; return p + 2; }
    }
    return nullptr;
}
const uint8_t* ad_manuf(const uint8_t* d, int len, uint16_t* company, int* out_len) {
    int l; const uint8_t* p = ad_find(d, len, 0xFF, &l);
    if (!p || l < 2) return nullptr;
    if (company) *company = p[0] | (p[1] << 8);
    if (out_len) *out_len = l - 2;
    return p + 2;
}
bool dev_has_uuid16(const BleDev& v, uint16_t u) {
    return ad_has_uuid16(v.adv, v.adv_len, u) || ad_has_uuid16(v.rsp, v.rsp_len, u) ||
           ad_svc_data16(v.adv, v.adv_len, u, nullptr) || ad_svc_data16(v.rsp, v.rsp_len, u, nullptr);
}
const uint8_t* dev_svc_data16(const BleDev& v, uint16_t u, int* l) {
    const uint8_t* p = ad_svc_data16(v.adv, v.adv_len, u, l);
    return p ? p : ad_svc_data16(v.rsp, v.rsp_len, u, l);
}
const uint8_t* dev_manuf(const BleDev& v, uint16_t* c, int* l) {
    const uint8_t* p = ad_manuf(v.adv, v.adv_len, c, l);
    return p ? p : ad_manuf(v.rsp, v.rsp_len, c, l);
}
bool dev_name(const BleDev& v, char* out, int max) {
    if (v.name[0]) { strncpy(out, v.name, max - 1); out[max - 1] = 0; return true; }
    out[0] = 0; return false;
}

struct IdName { uint16_t id; const char* n; };
static const IdName k_company[] = {
    // Verified against Bluetooth SIG assigned numbers (company_identifiers.yaml), 2026-12.
    {0x004C, "APPLE"}, {0x0006, "MICROSOFT"}, {0x0075, "SAMSUNG"}, {0x00E0, "GOOGLE"}, {0x067C, "TILE"},
    {0x08C3, "CHIPOLO"}, {0x012D, "SONY"}, {0x009E, "BOSE"}, {0x01DA, "LOGITECH"}, {0x027D, "HUAWEI"},
    {0x0171, "AMAZON"}, {0x01AB, "META"}, {0x058E, "META"}, {0x0087, "GARMIN"}, {0x00C4, "LG"},
    {0x0057, "HARMAN"}, {0x05A7, "SONOS"}, {0x072F, "ONEPLUS"}, {0x006B, "POLAR"}, {0x0103, "B&O"},
    {0x038F, "XIAOMI"}, {0x0157, "HUAMI"}, {0x02E5, "ESPRESSIF"}, {0x0059, "NORDIC"}, {0x0499, "RUUVI"},
    {0x0822, "ADAFRUIT"}, {0x0CCB, "NOTHING"}, {0x0E29, "FLIPPER"}, {0x03FF, "WITHINGS"}, {0x0131, "CYPRESS"},
    {0x000D, "TI"}, {0x000F, "BROADCOM"}, {0x0002, "INTEL"}, {0x001D, "QUALCOMM"}, {0x0118, "RADIUS"},
};
const char* blec_company(uint16_t id) {
    for (auto& c : k_company) if (c.id == id) return c.n;
    return nullptr;
}
static const IdName k_uuid16[] = {
    {0x1800, "GAP"}, {0x1801, "GATT"}, {0x180A, "DEVICE INFO"}, {0x180F, "BATTERY"}, {0x1812, "HID"},
    {0x180D, "HEART RATE"}, {0x1810, "BLOOD PRESS"}, {0x1816, "CYCLING"}, {0x1818, "CYCLING PWR"},
    {0x1819, "LOCATION"}, {0x181A, "ENVIRONMENT"}, {0x181C, "USER DATA"}, {0x1805, "TIME"}, {0x1802, "ALERT"},
    {0x1803, "LINK LOSS"}, {0x1804, "TX POWER"}, {0x1811, "ALERT NOTIF"}, {0x1814, "RUNNING"},
    {0x1826, "FITNESS"}, {0x184E, "AUDIO STRM"}, {0x1844, "VOLUME"},
    {0x2A00, "NAME"}, {0x2A01, "APPEARANCE"}, {0x2A04, "CONN PARAMS"}, {0x2A05, "SVC CHANGED"},
    {0x2A19, "BATTERY"}, {0x2A29, "MAKER"}, {0x2A24, "MODEL"}, {0x2A25, "SERIAL"}, {0x2A26, "FIRMWARE"},
    {0x2A27, "HARDWARE"}, {0x2A28, "SOFTWARE"}, {0x2A23, "SYSTEM ID"}, {0x2A50, "PNP ID"},
    {0x2A37, "HR MEASURE"}, {0x2A38, "BODY LOC"}, {0x2A4D, "HID REPORT"}, {0x2A4B, "REPORT MAP"},
    {0x2A4A, "HID INFO"}, {0x2A4E, "PROTO MODE"}, {0x2A6E, "TEMP"}, {0x2A6F, "HUMIDITY"},
    {0x2AA6, "ADDR RES"}, {0x2B29, "CLI FEATS"}, {0x2B2A, "DB HASH"}, {0x2B3A, "SRV FEATS"},
    {0xFEED, "TILE"}, {0xFEEC, "TILE"}, {0xFD84, "TILE"}, {0xFD5A, "SAMSUNG"}, {0xFE33, "CHIPOLO"},
    {0xFEAA, "EDDYSTONE"}, {0xFE2C, "FAST PAIR"}, {0xFCB2, "DULT"}, {0xFD6F, "EXPOSURE"},
    {0xFFFA, "REMOTE ID"}, {0xFE9F, "GOOGLE"}, {0xFD44, "APPLE"}, {0xFE07, "SONOS"}, {0xFE03, "AMAZON"},
    {0xFE95, "XIAOMI"}, {0xFFE0, "UART FFE0"},
};
const char* blec_uuid16_name(uint16_t u) {
    for (auto& c : k_uuid16) if (c.id == u) return c.n;
    return nullptr;
}

static char s_rb[6][24];
static int s_rbi;
static char* rbuf() { s_rbi = (s_rbi + 1) % 6; return s_rb[s_rbi]; }
const char* blec_addr_str(const ble_addr_t& a) {
    char* b = rbuf();
    snprintf(b, 24, "%02X:%02X:%02X:%02X:%02X:%02X", a.val[5], a.val[4], a.val[3], a.val[2], a.val[1], a.val[0]);
    return b;
}
const char* blec_addr_short(const ble_addr_t& a) {
    char* b = rbuf();
    snprintf(b, 24, "\xC2\xB7\xC2\xB7%02X:%02X", a.val[1], a.val[0]);
    return b;
}
const char* blec_addr_type(const ble_addr_t& a) {
    if (a.type == BLE_ADDR_PUBLIC || a.type == BLE_ADDR_PUBLIC_ID) return "PUB";
    switch (a.val[5] >> 6) {
        case 3: return "RND";   // static random
        case 1: return "RPA";   // resolvable private
        case 0: return "NRP";   // non-resolvable private
    }
    return "RND";
}
bool blec_parse_addr(const char* s, ble_addr_t* out) {
    unsigned b[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out->val[5 - i] = (uint8_t)b[i];
    const char* sl = strchr(s, '/');
    out->type = (sl && (sl[1] == 'p' || sl[1] == 'P')) ? BLE_ADDR_PUBLIC : BLE_ADDR_RANDOM;
    return true;
}
int blec_hex(const char* s, uint8_t* out, int max) {
    int n = 0;
    while (s[0] && s[1] && n < max) {
        if (s[0] == ':' || s[0] == ' ' || s[0] == '-') { s++; continue; }
        char t[3] = {s[0], s[1], 0};
        char* e; long v = strtol(t, &e, 16);
        if (*e) break;
        out[n++] = (uint8_t)v; s += 2;
    }
    return n;
}
void blec_ascii(char* dst, const char* src, int max) {
    // Fold UTF-8 into the ASCII glyphs the bitmap font has. Common Latin letters lose their accents.
    static const struct { uint16_t cp; char c; } fold[] = {
        {0xE7, 'c'}, {0xC7, 'C'}, {0x11F, 'g'}, {0x11E, 'G'}, {0x131, 'i'}, {0x130, 'I'}, {0xF6, 'o'}, {0xD6, 'O'},
        {0x15F, 's'}, {0x15E, 'S'}, {0xFC, 'u'}, {0xDC, 'U'}, {0xE1, 'a'}, {0xE0, 'a'}, {0xE2, 'a'}, {0xE4, 'a'},
        {0xE3, 'a'}, {0xE5, 'a'}, {0xC1, 'A'}, {0xC0, 'A'}, {0xC4, 'A'}, {0xE9, 'e'}, {0xE8, 'e'}, {0xEA, 'e'},
        {0xEB, 'e'}, {0xC9, 'E'}, {0xED, 'i'}, {0xEC, 'i'}, {0xEE, 'i'}, {0xEF, 'i'}, {0xCD, 'I'}, {0xF3, 'o'},
        {0xF2, 'o'}, {0xF4, 'o'}, {0xF5, 'o'}, {0xF8, 'o'}, {0xD3, 'O'}, {0xFA, 'u'}, {0xF9, 'u'}, {0xFB, 'u'},
        {0xDA, 'U'}, {0xF1, 'n'}, {0xD1, 'N'}, {0xDF, 's'}, {0x2018, '\''}, {0x2019, '\''}, {0x201C, '"'},
        {0x201D, '"'}, {0x2013, '-'}, {0x2014, '-'}, {0x2026, '.'}, {0xA0, ' '}, {0x2022, '*'},
    };
    int n = 0;
    const unsigned char* s = (const unsigned char*)src;
    while (*s && n < max - 1) {
        uint32_t cp; int k;
        if (*s < 0x80) { cp = *s; k = 1; }
        else if ((*s & 0xE0) == 0xC0 && s[1]) { cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); k = 2; }
        else if ((*s & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); k = 3; }
        else if ((*s & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) { cp = 0x1F000; k = 4; }
        else { cp = '?'; k = 1; }
        for (int i = 0; i < k; i++) if (!s[i]) { k = i ? i : 1; break; }
        s += k;
        char c = 0;
        if (cp == '\n' || cp == '\r' || cp == '\t') c = ' ';
        else if (cp >= 0x20 && cp < 0x7F) c = (char)cp;
        else if (cp == 0x2028 || cp == 0xFE0F || cp == 0x200D || (cp >= 0x1F000)) c = 0;   // emoji / joiners dropped
        else { c = '?'; for (auto& f : fold) if (f.cp == cp) { c = f.c; break; } }
        if (c == ' ' && n > 0 && dst[n - 1] == ' ') continue;
        if (c) dst[n++] = c;
    }
    while (n > 0 && dst[n - 1] == ' ') n--;
    dst[n] = 0;
}
int blec_rssi_bars(int r) { return r >= -60 ? 4 : r >= -70 ? 3 : r >= -80 ? 2 : r >= -90 ? 1 : 0; }

// =====================================================================
// Clock
// =====================================================================
static volatile int32_t s_skew_s = 0;
uint32_t blec_clock_s() { return now_ms() / 1000 + s_skew_s; }
void blec_clock_skew(int32_t add) { s_skew_s += add; }
const char* blec_clock_hhmm(uint32_t cs) {
    char* b = rbuf();
    int32_t delta = (int32_t)cs - (int32_t)blec_clock_s();
    if (time_valid()) {
        time_t t = time(nullptr) + delta + tz_offset_min() * 60;
        struct tm tm; gmtime_r(&t, &tm);
        snprintf(b, 24, "%02d:%02d", tm.tm_hour, tm.tm_min);
    } else {
        snprintf(b, 24, "T+%u", (unsigned)(cs / 60));
    }
    return b;
}

// =====================================================================
// Scan engine
// =====================================================================
static SemaphoreHandle_t s_mx;
static BleDev* s_devs;   // BLEC_MAX_DEVS, in PSRAM when available
static int s_ndevs;
static blec_hook_fn s_hooks[6];
static volatile bool s_scan_want = false, s_scan_active = true;

static void lock() { if (!s_mx) s_mx = xSemaphoreCreateMutex(); xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(s_mx); }
static void ensure_table() {
    if (s_devs) return;
    s_devs = (BleDev*)heap_caps_calloc(BLEC_MAX_DEVS, sizeof(BleDev), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_devs) s_devs = (BleDev*)calloc(BLEC_MAX_DEVS, sizeof(BleDev));
}

static void process(const ble_addr_t* a, int8_t rssi, uint8_t evtype, const uint8_t* d, uint8_t len) {
    if (len > 31) len = 31;
    uint32_t t = now_ms();
    lock();
    ensure_table();
    if (s_devs) {
        int idx = -1;
        for (int i = 0; i < s_ndevs; i++)
            if (s_devs[i].addr.type == a->type && !memcmp(s_devs[i].addr.val, a->val, 6)) { idx = i; break; }
        if (idx < 0) {
            if (s_ndevs < BLEC_MAX_DEVS) idx = s_ndevs++;
            else {   // evict least recently seen
                idx = 0;
                for (int i = 1; i < s_ndevs; i++) if (s_devs[i].last_ms < s_devs[idx].last_ms) idx = i;
            }
            memset(&s_devs[idx], 0, sizeof(BleDev));
            s_devs[idx].addr = *a;
            s_devs[idx].first_ms = t;
            s_devs[idx].rssi_avg = rssi;
        }
        BleDev& v = s_devs[idx];
        v.last_ms = t; v.pkts++;
        v.rssi = rssi;
        v.rssi_avg = (int8_t)((v.rssi_avg * 3 + rssi) / 4);
        if (evtype == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) { memcpy(v.rsp, d, len); v.rsp_len = len; }
        else {
            memcpy(v.adv, d, len); v.adv_len = len; v.evtype = evtype;
            v.connectable = evtype == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || evtype == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND;
        }
        int nl; const uint8_t* np = ad_find(d, len, 0x09, &nl);
        if (!np) np = ad_find(d, len, 0x08, &nl);
        if (np && nl > 0) {
            char raw[32]; if (nl > 31) nl = 31; memcpy(raw, np, nl); raw[nl] = 0;
            blec_ascii(v.name, raw, sizeof v.name);
        }
    }
    blec_hook_fn hooks[6]; memcpy(hooks, s_hooks, sizeof hooks);
    unlock();
    for (auto h : hooks) if (h) h(a, rssi, evtype, d, len);
}
void blec_inject(const ble_addr_t* a, int8_t rssi, uint8_t evtype, const uint8_t* d, uint8_t len) { process(a, rssi, evtype, d, len); }

static int scan_cb(struct ble_gap_event* e, void*) {
    if (e->type == BLE_GAP_EVENT_DISC) {
        process(&e->disc.addr, e->disc.rssi, e->disc.event_type, e->disc.data, e->disc.length_data);
    } else if (e->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        ESP_LOGI(TAG, "disc complete %d", e->disc_complete.reason);
    }
    return 0;
}
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static volatile uint8_t s_scan_duty = BLEC_DUTY_LIST;
static int scan_begin() {
    struct ble_gap_disc_params p = {};
    switch (s_scan_duty) {
        case BLEC_DUTY_FINDER: p.itvl = 0x50; p.window = 0x30; break;    // 50 ms / 30 ms (60 %)
        case BLEC_DUTY_LOW: p.itvl = 0x800; p.window = 0x30; break;      // 1.28 s / 30 ms (~2 %)
        default: p.itvl = 0x100; p.window = 0x30; break;                 // 160 ms / 30 ms (~19 %)
    }
    p.passive = s_scan_active ? 0 : 1;
    p.filter_duplicates = 0;
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, scan_cb, nullptr);
    if (rc) ESP_LOGW(TAG, "disc rc=%d", rc);
    return rc;
}
bool blec_scan_start(bool active, uint8_t duty) {
    if (!blec_ready()) return false;
    bool change = s_scan_active != active || s_scan_duty != duty;
    s_scan_active = active;
    s_scan_duty = duty;
    s_scan_want = true;
    if (ble_gap_disc_active() && !change) return true;
    return scan_begin() == 0;
}
void blec_scan_stop() {
    s_scan_want = false;
    if (blec_ready() && ble_gap_disc_active()) ble_gap_disc_cancel();
}
bool blec_scanning() { return blec_ready() && ble_gap_disc_active(); }
bool blec_scan_active_mode() { return s_scan_active; }
uint8_t blec_scan_duty() { return s_scan_duty; }

int blec_snapshot(BleDev* out, int max) {
    // Sort small (rssi, index) keys under the lock, then copy the 112-byte records once, in order.
    static uint8_t idx[BLEC_MAX_DEVS];
    static int8_t key[BLEC_MAX_DEVS];
    lock();
    int n = 0;
    if (s_devs) {
        int m = s_ndevs < BLEC_MAX_DEVS ? s_ndevs : BLEC_MAX_DEVS;
        for (int i = 0; i < m; i++) {   // stable insertion sort by smoothed rssi, strongest first
            int8_t k = s_devs[i].rssi_avg; int j = i - 1;
            while (j >= 0 && key[j] < k) { key[j + 1] = key[j]; idx[j + 1] = idx[j]; j--; }
            key[j + 1] = k; idx[j + 1] = (uint8_t)i;
        }
        n = m < max ? m : max;
        for (int i = 0; i < n; i++) out[i] = s_devs[idx[i]];
    }
    unlock();
    return n;
}
int blec_snapshot_unsorted(BleDev* out, int max, uint32_t max_age_ms) {
    uint32_t t = now_ms();
    lock();
    int n = 0;
    if (s_devs) for (int i = 0; i < s_ndevs && n < max; i++)
        if (!max_age_ms || t - s_devs[i].last_ms <= max_age_ms) out[n++] = s_devs[i];
    unlock();
    return n;
}
bool blec_dev_get(const ble_addr_t* a, BleDev* out) {
    bool ok = false;
    lock();
    if (s_devs) for (int i = 0; i < s_ndevs; i++)
        if (!memcmp(s_devs[i].addr.val, a->val, 6) && s_devs[i].addr.type == a->type) { *out = s_devs[i]; ok = true; break; }
    unlock();
    return ok;
}
void blec_devs_clear() { lock(); s_ndevs = 0; unlock(); }
int blec_dev_count() { lock(); int n = s_ndevs; unlock(); return n; }
void blec_hook_add(blec_hook_fn f) {
    lock();
    bool have = false; for (auto h : s_hooks) if (h == f) have = true;
    if (!have) for (auto& h : s_hooks) if (!h) { h = f; break; }
    unlock();
}
void blec_hook_remove(blec_hook_fn f) { lock(); for (auto& h : s_hooks) if (h == f) h = nullptr; unlock(); }

// =====================================================================
// GATT server table: DIS, BAS, HID (consumer control). GAP + GATT come from NimBLE.
// =====================================================================
static volatile uint8_t s_batt = 100;
void blec_set_battery(int pct) { s_batt = (uint8_t)(pct < 0 ? 0 : pct > 100 ? 100 : pct); }

// Consumer-control report: 1 byte, 6 used bits, report ID 1.
static const uint8_t k_report_map[] = {
    0x05, 0x0C,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x01,        //   Report ID (1)
    0x15, 0x00,        //   Logical Min 0
    0x25, 0x01,        //   Logical Max 1
    0x75, 0x01,        //   Report Size 1
    0x95, 0x06,        //   Report Count 6
    0x09, 0xCD,        //   Play/Pause      bit0
    0x09, 0xB5,        //   Scan Next       bit1
    0x09, 0xB6,        //   Scan Previous   bit2
    0x09, 0xE9,        //   Volume Up       bit3
    0x09, 0xEA,        //   Volume Down     bit4
    0x09, 0xE2,        //   Mute            bit5
    0x81, 0x02,        //   Input (Data, Var, Abs)
    0x95, 0x02,        //   Report Count 2 (padding)
    0x81, 0x01,        //   Input (Const)
    0xC0,              // End Collection
};
static const uint8_t k_hid_info[] = {0x11, 0x01, 0x00, 0x02};   // bcdHID 1.11, country 0, normally connectable
static const uint8_t k_report_ref[] = {0x01, 0x01};              // report ID 1, input
static const uint8_t k_pnp[] = {0x02, 0x3A, 0x30, 0x01, 0x00, 0x00, 0x01};  // USB VID 0x303A (Espressif), PID 1, v1.0
static uint8_t s_report = 0, s_proto = 1;
static uint16_t s_h_report, s_h_batt;

static int chr_flat(struct ble_gatt_access_ctxt* c, const void* p, int n) {
    return os_mbuf_append(c->om, p, n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}
enum { A_REPORT_MAP = 1, A_HID_INFO, A_CTRL, A_PROTO, A_REPORT, A_REPREF, A_BATT, A_MAKER, A_MODEL, A_PNP, A_FW };
static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt* c, void* arg) {
    int what = (int)(intptr_t)arg;
    bool rd = c->op == BLE_GATT_ACCESS_OP_READ_CHR || c->op == BLE_GATT_ACCESS_OP_READ_DSC;
    switch (what) {
        case A_REPORT_MAP: return chr_flat(c, k_report_map, sizeof k_report_map);
        case A_HID_INFO: return chr_flat(c, k_hid_info, sizeof k_hid_info);
        case A_CTRL: return 0;   // suspend / exit suspend: nothing to do
        case A_PROTO:
            if (rd) return chr_flat(c, &s_proto, 1);
            if (OS_MBUF_PKTLEN(c->om) >= 1) os_mbuf_copydata(c->om, 0, 1, &s_proto);
            return 0;
        case A_REPORT: return rd ? chr_flat(c, &s_report, 1) : 0;
        case A_REPREF: return chr_flat(c, k_report_ref, sizeof k_report_ref);
        case A_BATT: { uint8_t b = s_batt; return chr_flat(c, &b, 1); }
        case A_MAKER: return chr_flat(c, "everyday-stick", 14);
        case A_MODEL: return chr_flat(c, "M5StickS3", 9);
        case A_FW: return chr_flat(c, "0.1.0", 5);
        case A_PNP: return chr_flat(c, k_pnp, sizeof k_pnp);
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static ble_uuid16_t U_HID = BLE_UUID16_INIT(0x1812), U_BAS = BLE_UUID16_INIT(0x180F), U_DIS = BLE_UUID16_INIT(0x180A);
static ble_uuid16_t U_RMAP = BLE_UUID16_INIT(0x2A4B), U_HINFO = BLE_UUID16_INIT(0x2A4A), U_CTRL = BLE_UUID16_INIT(0x2A4C),
                    U_PROTO = BLE_UUID16_INIT(0x2A4E), U_REPORT = BLE_UUID16_INIT(0x2A4D), U_REPREF = BLE_UUID16_INIT(0x2908),
                    U_BLVL = BLE_UUID16_INIT(0x2A19), U_MAKER = BLE_UUID16_INIT(0x2A29), U_MODEL = BLE_UUID16_INIT(0x2A24),
                    U_PNP = BLE_UUID16_INIT(0x2A50), U_FW = BLE_UUID16_INIT(0x2A26);

static struct ble_gatt_dsc_def s_report_dscs[2];
static struct ble_gatt_chr_def s_hid_chrs[6], s_bas_chrs[2], s_dis_chrs[5];
static struct ble_gatt_svc_def s_svcs[4];

static void build_defs() {
    static bool built = false;
    if (built) return;
    built = true;
    const ble_gatt_chr_flags RD = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC;
    s_report_dscs[0] = {};
    s_report_dscs[0].uuid = &U_REPREF.u; s_report_dscs[0].att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC;
    s_report_dscs[0].access_cb = gatt_access; s_report_dscs[0].arg = (void*)A_REPREF;
    s_report_dscs[1] = {};
    auto chr = [](ble_gatt_chr_def& c, ble_uuid16_t* u, int arg, ble_gatt_chr_flags f, uint16_t* vh = nullptr,
                  ble_gatt_dsc_def* d = nullptr) {
        c = {}; c.uuid = &u->u; c.access_cb = gatt_access; c.arg = (void*)(intptr_t)arg; c.flags = f; c.val_handle = vh; c.descriptors = d;
    };
    chr(s_hid_chrs[0], &U_HINFO, A_HID_INFO, RD);
    chr(s_hid_chrs[1], &U_RMAP, A_REPORT_MAP, RD);
    chr(s_hid_chrs[2], &U_CTRL, A_CTRL, BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC);
    chr(s_hid_chrs[3], &U_PROTO, A_PROTO, RD | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC);
    chr(s_hid_chrs[4], &U_REPORT, A_REPORT, RD | BLE_GATT_CHR_F_NOTIFY, &s_h_report, s_report_dscs);
    s_hid_chrs[5] = {};
    chr(s_bas_chrs[0], &U_BLVL, A_BATT, BLE_GATT_CHR_F_READ, &s_h_batt);
    s_bas_chrs[1] = {};
    chr(s_dis_chrs[0], &U_MAKER, A_MAKER, BLE_GATT_CHR_F_READ);
    chr(s_dis_chrs[1], &U_MODEL, A_MODEL, BLE_GATT_CHR_F_READ);
    chr(s_dis_chrs[2], &U_PNP, A_PNP, BLE_GATT_CHR_F_READ);
    chr(s_dis_chrs[3], &U_FW, A_FW, BLE_GATT_CHR_F_READ);
    s_dis_chrs[4] = {};
    s_svcs[0] = {}; s_svcs[0].type = BLE_GATT_SVC_TYPE_PRIMARY; s_svcs[0].uuid = &U_DIS.u; s_svcs[0].characteristics = s_dis_chrs;
    s_svcs[1] = {}; s_svcs[1].type = BLE_GATT_SVC_TYPE_PRIMARY; s_svcs[1].uuid = &U_BAS.u; s_svcs[1].characteristics = s_bas_chrs;
    s_svcs[2] = {}; s_svcs[2].type = BLE_GATT_SVC_TYPE_PRIMARY; s_svcs[2].uuid = &U_HID.u; s_svcs[2].characteristics = s_hid_chrs;
    s_svcs[3] = {};
}

// =====================================================================
// Lifecycle
// =====================================================================
static uint8_t s_owners = 0;
static bool s_setup = false;
static uint8_t s_periph_want = 0;
static uint16_t s_links[2] = {0xFFFF, 0xFFFF};
static bool s_link_enc[2], s_link_sub[2];
static void periph_update();
bool blec_pair_open_now();

static void host_cfg() {
    // Numeric comparison: the stick shows the 6 digits, the user confirms with hold A (never auto-accepted).
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_YESNO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
}

static bool setup() {
    for (int i = 0; i < 40 && !ble_hs_synced(); i++) vTaskDelay(pdMS_TO_TICKS(50));
    if (!ble_hs_synced()) { ESP_LOGE(TAG, "host not synced"); return false; }
    host_cfg();
    if (!ble_hs_cfg.store_read_cb) {
        ble_store_config_init();      // bonds persist in NVS (CONFIG_BT_NIMBLE_NVS_PERSIST)
        ble_hs_misc_restore_irks();   // host synced before the store existed: load peer IRKs into the resolving list now
    }
    build_defs();
    int rc = ble_gatts_reset();
    if (rc) { ESP_LOGE(TAG, "gatts_reset rc=%d", rc); return false; }
    ble_svc_gap_init();
    ble_svc_gatt_init();
    rc = ble_gatts_count_cfg(s_svcs);
    if (!rc) rc = ble_gatts_add_svcs(s_svcs);
    if (!rc) rc = ble_gatts_start();
    if (rc) { ESP_LOGE(TAG, "gatts rc=%d", rc); return false; }
    ble_svc_gap_device_name_set("everyday-stick");
    ble_svc_gap_device_appearance_set(0x03C0);   // generic HID
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    ESP_LOGI(TAG, "ready, own addr type %d, report handle %u", s_own_addr_type, s_h_report);
    return true;
}

bool blec_ready() { return g_radio == R_BLE && s_setup && ble_hs_synced(); }
uint8_t blec_owners() { return s_owners; }

bool blec_acquire(uint8_t who) {
    if (g_radio != R_BLE) {
        // Fresh host (first use, or Wi-Fi took the radio and core called ble_down behind our back).
        s_setup = false;
        s_links[0] = s_links[1] = 0xFFFF;
        s_link_enc[0] = s_link_enc[1] = s_link_sub[0] = s_link_sub[1] = false;
        host_cfg();
        if (!ble_up()) return false;
    }
    if (!s_setup) s_setup = setup();
    s_owners |= who;
    if (s_setup) {
        periph_update();
        if (s_scan_want && !ble_gap_disc_active()) scan_begin();
    }
    return s_setup;
}
// Host teardown is deferred ~1.5 s so hopping between BLE apps (TRACKERS -> FINDER) keeps the host and its table.
static esp_timer_handle_t s_down_tmr;
static void down_ui(void*) {
    if (s_owners || g_radio != R_BLE) return;
    blec_scan_stop();
    s_periph_want = 0;
    periph_update();
    ble_down();
    s_setup = false;
}
static void down_tmr_cb(void*) { ui_post(down_ui, nullptr); }
void blec_release(uint8_t who) {
    s_owners &= ~who;
    if (who & BLEC_SCAN) blec_scan_stop();
    if (who & (BLEC_NOTIFY | BLEC_MEDIA)) blec_periph_want(who, false);
    if (!s_owners && g_radio == R_BLE) {
        blec_scan_stop();
        s_periph_want = 0;
        periph_update();
        if (!s_down_tmr) { esp_timer_create_args_t a = {}; a.callback = down_tmr_cb; a.name = "bledown"; esp_timer_create(&a, &s_down_tmr); }
        esp_timer_stop(s_down_tmr);
        esp_timer_start_once(s_down_tmr, 1500000);
    }
}

// =====================================================================
// Peripheral role
// =====================================================================
static int link_idx(uint16_t h) { for (int i = 0; i < 2; i++) if (s_links[i] == h) return i; return -1; }
void blec_link_params(int* itvl_ms, int* latency) {
    *itvl_ms = *latency = 0;
    if (!blec_ready()) return;
    struct ble_gap_conn_desc d;
    for (auto h : s_links) if (h != 0xFFFF && ble_gap_conn_find(h, &d) == 0) { *itvl_ms = d.conn_itvl * 5 / 4; *latency = d.conn_latency; return; }
}
int blec_periph_links() { int n = 0; for (auto l : s_links) if (l != 0xFFFF) n++; return n; }
int blec_periph_encrypted() { int n = 0; for (int i = 0; i < 2; i++) if (s_links[i] != 0xFFFF && s_link_enc[i]) n++; return n; }
int blec_periph_conn(int i) { return (i >= 0 && i < 2 && s_links[i] != 0xFFFF) ? s_links[i] : -1; }
bool blec_periph_advertising() { return blec_ready() && ble_gap_adv_active(); }
int blec_hid_ready() { int n = 0; for (int i = 0; i < 2; i++) if (s_links[i] != 0xFFFF && s_link_sub[i]) n++; return n; }

static int periph_cb(struct ble_gap_event* e, void*);

// ---- pairing window ----
static volatile uint32_t s_pair_until = 0;      // now_ms() deadline, 0 = closed
static esp_timer_handle_t s_pair_tmr;
static int s_adv_mode = -1;                     // 1 = open (anyone may connect), 0 = bonded peers only
static volatile int s_nc_conn = -1;             // pending numeric comparison
static volatile uint32_t s_nc_key = 0, s_nc_t = 0;
void (*g_blec_numcmp_ui)(uint32_t key) = nullptr;
bool blec_pair_open_now() { return s_pair_until && (int32_t)(s_pair_until - now_ms()) > 0; }
int blec_pair_left_s() { return blec_pair_open_now() ? (int)((s_pair_until - now_ms() + 999) / 1000) : 0; }
static void pair_closed_ui(void*) { s_pair_until = 0; periph_update(); printf("#EVT ble.pair closed\n"); }
static void pair_tmr_cb(void*) { ui_post(pair_closed_ui, nullptr); }
void blec_pair_open(int secs) {
    if (!s_pair_tmr) { esp_timer_create_args_t a = {}; a.callback = pair_tmr_cb; a.name = "blepair"; esp_timer_create(&a, &s_pair_tmr); }
    esp_timer_stop(s_pair_tmr);
    s_pair_until = now_ms() + secs * 1000;
    esp_timer_start_once(s_pair_tmr, (uint64_t)secs * 1000000ULL);
    printf("#EVT ble.pair open %d\n", secs);
    periph_update();
}
void blec_pair_close() { if (s_pair_tmr) esp_timer_stop(s_pair_tmr); pair_closed_ui(nullptr); }
bool blec_numcmp_pending(int* conn, uint32_t* key, uint32_t* since_ms) {
    if (s_nc_conn < 0) return false;
    if (conn) *conn = s_nc_conn;
    if (key) *key = s_nc_key;
    if (since_ms) *since_ms = s_nc_t;
    return true;
}
void blec_numcmp_reply(int shown_conn, uint32_t shown_key, bool accept) {
    int c = s_nc_conn;
    if (c < 0) return;
    // Accept only the exact request the user saw; anything else is rejected.
    if (c != shown_conn || s_nc_key != shown_key || !blec_pair_open_now()) accept = false;
    s_nc_conn = -1;
    struct ble_sm_io io = {}; io.action = BLE_SM_IOACT_NUMCMP; io.numcmp_accept = accept ? 1 : 0;
    ble_sm_inject_io((uint16_t)c, &io);
    printf("#EVT ble.pair %s\n", accept ? "confirmed" : "rejected");
    if (accept) blec_pair_close();
}

static uint32_t s_adv_wl_sig = 0;               // which bonded peers the running bonded-only advert is for
static void adv_stop() { if (ble_gap_adv_active()) ble_gap_adv_stop(); s_adv_mode = -1; }
static void adv_start() {
    int want_mode = blec_pair_open_now() ? 1 : 0;
    uint8_t filt = BLE_HCI_ADV_FILT_NONE;
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)]; int n = 0;
    uint32_t wl_sig = 0;
    if (!want_mode) {
        // Outside the pairing window advertise only for bonded peers that are not connected right now
        // (controller resolves their RPAs via the IRK list); with none left, stay silent.
        int nb = 0;
        ble_store_util_bonded_peers(peers, &nb, MYNEWT_VAL(BLE_STORE_MAX_BONDS));
        wl_sig = 2166136261u;
        for (int i = 0; i < nb; i++) {
            bool linked = false;
            for (auto h : s_links) {
                struct ble_gap_conn_desc d;
                if (h != 0xFFFF && ble_gap_conn_find(h, &d) == 0 && d.peer_id_addr.type == peers[i].type &&
                    !memcmp(d.peer_id_addr.val, peers[i].val, 6)) linked = true;
            }
            if (linked) continue;
            peers[n++] = peers[i];
            for (int k = 0; k < 6; k++) { wl_sig ^= peers[i].val[k]; wl_sig *= 16777619u; }
            wl_sig ^= peers[i].type; wl_sig *= 16777619u;
        }
        if (n == 0) { adv_stop(); return; }
    }
    if (ble_gap_adv_active()) {
        if (want_mode == s_adv_mode && (want_mode || wl_sig == s_adv_wl_sig)) return;
        ble_gap_adv_stop();   // the white list cannot change while an advert uses it
    }
    if (!want_mode) {
        if (ble_gap_wl_set(peers, n) != 0) { s_adv_mode = -1; return; }
        filt = BLE_HCI_ADV_FILT_BOTH;   // strangers get neither a connection nor a scan response
    }
    // ANCS service UUID 7905F431-B5CE-4E99-A40F-4B1E122D00D0, little-endian
    static const ble_uuid128_t ancs = BLE_UUID128_INIT(0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
                                                       0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79);
    static const ble_uuid16_t hid = BLE_UUID16_INIT(0x1812);
    struct ble_hs_adv_fields f = {};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.appearance = 0x03C0; f.appearance_is_present = 1;
    f.uuids16 = &hid; f.num_uuids16 = 1; f.uuids16_is_complete = 0;
    f.sol_uuids128 = &ancs; f.sol_num_uuids128 = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc) { ESP_LOGE(TAG, "adv fields rc=%d", rc); return; }
    struct ble_hs_adv_fields r = {};
    const char* nm = ble_svc_gap_device_name();
    r.name = (const uint8_t*)nm; r.name_len = strlen(nm); r.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&r);
    struct ble_gap_adv_params p = {};
    p.conn_mode = BLE_GAP_CONN_MODE_UND; p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = want_mode ? 48 : 320; p.itvl_max = want_mode ? 96 : 480;   // fast while pairing, 200-300 ms otherwise
    p.filter_policy = filt;
    s_adv_mode = want_mode;
    s_adv_wl_sig = wl_sig;
    rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &p, periph_cb, nullptr);
    if (rc) { ESP_LOGW(TAG, "adv start rc=%d", rc); s_adv_mode = -1; }
}
static void periph_update() {
    if (!blec_ready()) return;
    if (s_periph_want) {
        if (blec_periph_links() < 2) adv_start();
        else if (ble_gap_adv_active()) { ble_gap_adv_stop(); s_adv_mode = -1; }
    } else {
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        s_adv_mode = -1;
        for (auto h : s_links) if (h != 0xFFFF) ble_gap_terminate(h, BLE_ERR_REM_USER_CONN_TERM);
    }
}
void blec_periph_want(uint8_t who, bool on) {
    if (on) s_periph_want |= who; else s_periph_want &= ~who;
    periph_update();
}
void blec_periph_disconnect_all() { if (blec_ready()) for (auto h : s_links) if (h != 0xFFFF) ble_gap_terminate(h, BLE_ERR_REM_USER_CONN_TERM); }
void blec_unpair_all() {
    blec_periph_disconnect_all();
    if (!blec_ready()) return;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    s_adv_mode = -1;
    ble_store_clear();
    printf("#EVT ble.forget\n");
    periph_update();   // no bonds left: silent until the next pairing window
}
static int bond_count_cb(int, union ble_store_value*, void* arg) { (*(int*)arg)++; return 0; }
int blec_bond_count() {
    if (!blec_ready()) return -1;
    int n = 0;
    ble_store_iterate(BLE_STORE_OBJ_TYPE_PEER_SEC, bond_count_cb, &n);
    return n;
}

static int periph_cb(struct ble_gap_event* e, void*) {
    switch (e->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (e->connect.status == 0) {
                for (int i = 0; i < 2; i++) if (s_links[i] == 0xFFFF) { s_links[i] = e->connect.conn_handle; s_link_enc[i] = s_link_sub[i] = false; break; }
                ble_gap_security_initiate(e->connect.conn_handle);   // iPhone shows the pair prompt / bonded peers re-encrypt
                printf("#EVT ble.link up %d\n", e->connect.conn_handle);
            }
            notify_gap_event(e);
            periph_update();
            break;
        case BLE_GAP_EVENT_DISCONNECT: {
            int i = link_idx(e->disconnect.conn.conn_handle);
            if (i >= 0) { s_links[i] = 0xFFFF; s_link_enc[i] = s_link_sub[i] = false; }
            if (s_nc_conn == e->disconnect.conn.conn_handle) s_nc_conn = -1;
            printf("#EVT ble.link down %d reason=%d\n", e->disconnect.conn.conn_handle, e->disconnect.reason);
            notify_gap_event(e);
            periph_update();
            break;
        }
        case BLE_GAP_EVENT_ADV_COMPLETE:
            periph_update();
            break;
        case BLE_GAP_EVENT_ENC_CHANGE: {
            int i = link_idx(e->enc_change.conn_handle);
            struct ble_gap_conn_desc d;
            if (e->enc_change.status == 0 && ble_gap_conn_find(e->enc_change.conn_handle, &d) == 0 && !d.sec_state.authenticated) {
                // Just Works (no numeric comparison) gives an unauthenticated key: refuse it and drop that bond.
                printf("#EVT ble.enc unauthenticated, dropping\n");
                ble_store_util_delete_peer(&d.peer_id_addr);
                ble_gap_terminate(e->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
                break;
            }
            if (i >= 0) s_link_enc[i] = e->enc_change.status == 0;
            printf("#EVT ble.enc %d status=%d\n", e->enc_change.conn_handle, e->enc_change.status);
            notify_gap_event(e);
            periph_update();   // the peer's identity is known now: stop advertising for it if it was the last one
            break;
        }
        case BLE_GAP_EVENT_IDENTITY_RESOLVED:
            periph_update();
            break;
        case BLE_GAP_EVENT_SUBSCRIBE: {
            int i = link_idx(e->subscribe.conn_handle);
            if (i >= 0 && e->subscribe.attr_handle == s_h_report) s_link_sub[i] = e->subscribe.cur_notify;
            break;
        }
        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            // A peer we hold a bond for wants to pair again (e.g. "Forget This Device" on the iPhone).
            // Only inside the user-opened pairing window; the new pairing still needs the hold-A confirmation.
            if (!blec_pair_open_now()) { printf("#EVT ble.pair repeat ignored\n"); return BLE_GAP_REPEAT_PAIRING_IGNORE; }
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(e->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        case BLE_GAP_EVENT_PASSKEY_ACTION: {
            uint16_t ch = e->passkey.conn_handle;
            uint8_t act = e->passkey.params.action;
            if (act != BLE_SM_IOACT_NUMCMP || !blec_pair_open_now() || !g_blec_numcmp_ui) {
                // Only numeric comparison inside the user-opened window. Anything else (display/input passkey,
                // OOB, or any request outside the window) ends the link: never inject a default/zero passkey.
                printf("#EVT ble.pair refused action=%d window=%d\n", act, blec_pair_open_now());
                ble_gap_terminate(ch, BLE_ERR_AUTH_FAIL);
                break;
            }
            if (s_nc_conn >= 0 && s_nc_conn != ch) {
                // One confirmation at a time: a second concurrent request is rejected so the code on screen
                // can never be bound to a different link.
                struct ble_sm_io io = {}; io.action = BLE_SM_IOACT_NUMCMP; io.numcmp_accept = 0;
                ble_sm_inject_io(ch, &io);
                printf("#EVT ble.pair refused concurrent conn=%d\n", ch);
                break;
            }
            s_nc_conn = ch; s_nc_key = e->passkey.params.numcmp; s_nc_t = now_ms();
            printf("#EVT ble.pair numcmp %06u\n", (unsigned)s_nc_key);
            g_blec_numcmp_ui(s_nc_key);    // posts the confirm screen to the UI thread
            break;
        }
        case BLE_GAP_EVENT_NOTIFY_RX:
        case BLE_GAP_EVENT_MTU:
            notify_gap_event(e);
            break;
        default: break;
    }
    return 0;
}

bool blec_hid_press(uint8_t bits) {
    if (!blec_ready() || !s_h_report) return false;
    bool sent = false;
    const uint8_t seq[2] = {bits, 0};
    for (uint8_t v : seq) {
        s_report = v;
        for (int i = 0; i < 2; i++) {
            if (s_links[i] == 0xFFFF || !s_link_sub[i]) continue;
            struct os_mbuf* om = ble_hs_mbuf_from_flat(&v, 1);
            if (om && ble_gatts_notify_custom(s_links[i], s_h_report, om) == 0) sent = true;
        }
        if (v) vTaskDelay(pdMS_TO_TICKS(20));
    }
    return sent;
}
