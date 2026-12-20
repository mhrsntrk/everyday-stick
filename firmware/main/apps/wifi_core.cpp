// Module 03 WIFI: shared engine. See wifi_core.h.
#include "wifi_core.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <stdarg.h>

// Jobs run on core 1 in parallel with the UI: use the per-core formatter (see wf_fmt in wifi_core.h).
#define fmt wf_fmt

extern const char* const WF_VENDORS[];
extern const uint32_t WF_OUI[];
extern const size_t WF_OUI_N;

WfAp g_aps[WF_MAX_AP];
int g_naps = 0;
volatile uint32_t g_scan_seq = 0;
volatile int g_scan_ms = 0;

static SemaphoreHandle_t s_mx, s_radio_mx;
static std::atomic<uint32_t> s_gen{1};
static std::atomic<int> s_jobs{0};
static bool s_handoff = false;
static int s_ch = 1;
static std::atomic<bool> s_scan_job{false};

static void ensure_locks() {
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    if (!s_radio_mx) s_radio_mx = xSemaphoreCreateMutex();
}

// ---------------- radio lifecycle ----------------
bool wf_up() {
    ensure_locks();
    if (!wifi_up()) return false;
    char cc[4] = "ES";
    cfg_get("wifi_cc", cc, sizeof cc);
    esp_wifi_set_country_code(cc, false);   // ES/TR/EU countries: channels 1-13
    return true;
}
void wf_handoff() { s_handoff = true; }
void wf_push(const App* a) { s_handoff = true; nav_push(a); }

// Cancel jobs and wait (on the UI thread) for them to finish. Jobs sleep and wait in <=200 ms slices that
// check the generation, so the common case returns within one slice. drop_link: the radio is going down,
// so disconnect first: esp_netif then clears the IP, which aborts open lwIP sockets (HTTP, TLS) at once.
static void wf_stop(bool drop_link) {
    s_gen++;
    esp_wifi_scan_stop();                  // a blocking scan in a job returns early
    wf_promisc_off();
    if (s_jobs.load() == 0) return;
    // A job stuck in wifi_connect_known() waits for GOT_IP/FAIL; disconnecting raises FAIL. Only when no
    // link is up (or it is being dropped anyway), so a sub-screen keeps the parent's connection.
    // Repeated every 100 ms: a job in wifi_connect_known() may get past its scan and call esp_wifi_connect()
    // after the first stop/disconnect.
    uint32_t t0 = now_ms(), kick = t0 - 100;
    while (s_jobs.load() > 0 && now_ms() - t0 < 1500) {
        if (now_ms() - kick >= 100) {
            kick = now_ms();
            esp_wifi_scan_stop();
            if (drop_link || !wifi_connected()) esp_wifi_disconnect();
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
void wf_stop_activity() { wf_stop(false); }
void wf_leave() {
    bool keep = s_handoff;
    s_handoff = false;
    wf_stop(!keep);
    if (keep) return;
    wifi_down();
}
bool wf_rescan_due(uint32_t now, uint32_t last, uint32_t period) {
    if (power_screen_off()) return false;
    return now - last > period && !wf_job_running();
}

// ---------------- jobs ----------------
struct JobStart { wf_job_fn fn; void* arg; uint32_t gen; };
static void job_task(void* p) {
    JobStart js = *(JobStart*)p;
    free(p);
    js.fn(js.gen, js.arg);
    s_jobs--;
    vTaskDelete(nullptr);
}
uint32_t wf_gen() { return s_gen.load(); }
bool wf_alive(uint32_t gen) { return gen == s_gen.load(); }
bool wf_sleep(uint32_t gen, int ms) {
    while (ms > 0 && wf_alive(gen)) {
        int d = ms > 100 ? 100 : ms;
        vTaskDelay(pdMS_TO_TICKS(d));
        ms -= d;
    }
    return wf_alive(gen);
}
bool wf_run(wf_job_fn fn, void* arg, const char* name, int stack) {
    ensure_locks();
    JobStart* js = (JobStart*)malloc(sizeof(JobStart));
    if (!js) return false;
    *js = {fn, arg, s_gen.load()};
    s_jobs++;
    // Core 1: the UI loop runs on core 0 at priority 1 and must not be starved by a busy job.
    if (xTaskCreatePinnedToCore(job_task, name, stack, js, 4, nullptr, 1) != pdPASS) { s_jobs--; free(js); return false; }
    return true;
}
bool wf_job_running() { return s_jobs.load() > 0; }
void wf_lock() { ensure_locks(); xSemaphoreTake(s_mx, portMAX_DELAY); }
void wf_unlock() { xSemaphoreGive(s_mx); }
bool wf_lock_alive(uint32_t gen) {
    wf_lock();
    if (wf_alive(gen)) return true;
    wf_unlock();
    return false;
}
void wf_radio_lock() { ensure_locks(); xSemaphoreTake(s_radio_mx, portMAX_DELAY); }
void wf_radio_unlock() { xSemaphoreGive(s_radio_mx); }
bool wf_connect(uint32_t gen, int timeout_ms) {
    if (wifi_connected()) return true;
    wf_radio_lock();
    bool ok = false;
    if (wf_alive(gen)) ok = wifi_connect_known(timeout_ms);
    wf_radio_unlock();
    return ok && wf_alive(gen);
}

// ---------------- scanning ----------------
static uint8_t phy_bits(const wifi_ap_record_t& r) {
    return (r.phy_11b ? 1 : 0) | (r.phy_11g ? 2 : 0) | (r.phy_11n ? 4 : 0) | (r.phy_11ax ? 8 : 0);
}
int wf_scan_full(uint32_t gen) {
    static wifi_ap_record_t recs[WF_MAX_AP];
    static WfAp tmp[WF_MAX_AP];
    wf_radio_lock();
    if (!wf_alive(gen)) { wf_radio_unlock(); return -1; }
    wifi_scan_config_t sc = {};
    sc.show_hidden = true;
    sc.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    sc.scan_time.active.min = 60;
    sc.scan_time.active.max = 110;
    uint32_t t0 = now_ms();
    esp_err_t e = esp_wifi_scan_start(&sc, true);
    uint16_t n = WF_MAX_AP;
    if (e == ESP_OK) esp_wifi_scan_get_ap_records(&n, recs);
    else { n = 0; esp_wifi_clear_ap_list(); }
    int ms = (int)(now_ms() - t0);
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        WfAp& a = tmp[cnt++];
        memset(&a, 0, sizeof a);
        memcpy(a.bssid, recs[i].bssid, 6);
        wf_sanitize(a.ssid, sizeof a.ssid, (const char*)recs[i].ssid, strnlen((const char*)recs[i].ssid, 32));
        a.rssi = recs[i].rssi; a.ch = recs[i].primary; a.auth = recs[i].authmode;
        a.wps = recs[i].wps; a.phy = phy_bits(recs[i]);
    }
    wf_radio_unlock();
    if (e != ESP_OK) return -1;
    // sort by RSSI, strongest first (insertion sort, n <= 64)
    for (int i = 1; i < cnt; i++) { WfAp k = tmp[i]; int j = i - 1; while (j >= 0 && tmp[j].rssi < k.rssi) { tmp[j + 1] = tmp[j]; j--; } tmp[j + 1] = k; }
    wf_compute_twins(tmp, cnt);
    if (!wf_lock_alive(gen)) return -1;
    memcpy(g_aps, tmp, sizeof(WfAp) * cnt);
    g_naps = cnt; g_scan_ms = ms; g_scan_seq = g_scan_seq + 1;
    wf_unlock();
    return cnt;
}
static void scan_job(uint32_t gen, void*) { wf_scan_full(gen); s_scan_job = false; }
void wf_scan_async() {
    bool expected = false;
    if (!s_scan_job.compare_exchange_strong(expected, true)) return;
    if (!wf_run(scan_job, nullptr, "wf_scan", 4096)) s_scan_job = false;
}
int wf_scan_bssid(const uint8_t* bssid, int ch, uint8_t* ch_out) {
    wifi_ap_record_t r;
    wifi_scan_config_t sc = {};
    sc.bssid = (uint8_t*)bssid;
    sc.channel = ch;
    sc.show_hidden = true;
    sc.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    sc.scan_time.active.min = ch ? 30 : 40;
    sc.scan_time.active.max = ch ? 60 : 80;
    wf_radio_lock();
    esp_err_t e = esp_wifi_scan_start(&sc, true);
    uint16_t n = 1;
    if (e == ESP_OK) { if (esp_wifi_scan_get_ap_records(&n, &r) != ESP_OK) n = 0; }
    else { n = 0; esp_wifi_clear_ap_list(); }
    wf_radio_unlock();
    if (n == 0 || memcmp(r.bssid, bssid, 6)) return 0;
    if (ch_out) *ch_out = r.primary;
    return r.rssi ? r.rssi : -1;
}

// ---------------- promiscuous ----------------
bool wf_promisc(uint32_t mask, wifi_promiscuous_cb_t cb, int ch) {
    esp_wifi_set_promiscuous(false);
    wifi_promiscuous_filter_t f = {};
    f.filter_mask = mask;
    esp_wifi_set_promiscuous_filter(&f);
    esp_wifi_set_promiscuous_rx_cb(cb);
    if (esp_wifi_set_promiscuous(true) != ESP_OK) return false;
    return wf_channel(ch);
}
void wf_promisc_off() {
    bool en = false;
    if (esp_wifi_get_promiscuous(&en) == ESP_OK && en) esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
}
bool wf_channel(int ch) {
    if (ch < 1 || ch > 13) ch = 1;
    esp_err_t e = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    if (e == ESP_OK) s_ch = ch;
    return e == ESP_OK;
}
int wf_channel_now() { return s_ch; }
void wf_hop_tick(uint32_t now, uint32_t dwell, const uint8_t* list, int n) {
    static uint32_t last = 0;
    static int idx = 0;
    if (now - last < dwell) return;
    last = now;
    idx = (idx + 1) % n;
    int ch = list ? list[idx] : idx + 1;
    if (!wf_channel(ch)) { idx = 0; wf_channel(list ? list[0] : 1); }
}

// ---------------- helpers ----------------
bool wf_oui_known(const uint8_t* m) {
    if (m[0] & 2) return false;
    uint32_t key = ((uint32_t)m[0] << 16) | ((uint32_t)m[1] << 8) | m[2];
    size_t lo = 0, hi = WF_OUI_N;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        uint32_t k = WF_OUI[mid] >> 8;
        if (k == key) return true;
        if (k < key) lo = mid + 1; else hi = mid;
    }
    return false;
}
const char* wf_vendor(const uint8_t* m) {
    if (m[0] & 2) return "RANDOM";
    uint32_t key = ((uint32_t)m[0] << 16) | ((uint32_t)m[1] << 8) | m[2];
    size_t lo = 0, hi = WF_OUI_N;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        uint32_t k = WF_OUI[mid] >> 8;
        if (k == key) return WF_VENDORS[WF_OUI[mid] & 0xFF];
        if (k < key) lo = mid + 1; else hi = mid;
    }
    return nullptr;
}
const char* wf_mac(const uint8_t* m) { return fmt("%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]); }
const char* wf_mac_tail(const uint8_t* m) { return fmt("%02X:%02X:%02X:%02X", m[2], m[3], m[4], m[5]); }
const char* wf_auth(uint8_t a) {
    switch (a) {
        case WIFI_AUTH_OPEN: return "OPEN";
        case WIFI_AUTH_WEP: return "WEP";
        case WIFI_AUTH_WPA_PSK: return "WPA";
        case WIFI_AUTH_WPA2_PSK: return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
        case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-ENT";
        case WIFI_AUTH_WPA3_PSK: return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
        case WIFI_AUTH_WAPI_PSK: return "WAPI";
        case WIFI_AUTH_OWE: return "OWE";
        case WIFI_AUTH_WPA3_ENTERPRISE: return "WPA3-ENT";
        case WIFI_AUTH_WPA2_WPA3_ENTERPRISE: return "WPA2/3-ENT";
        default: return "OTHER";
    }
}
int wf_level(int rssi) { return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1; }
#undef fmt
const char* wf_fmt(const char* f, ...) {
    static char bufs[2][8][96];
    static std::atomic<uint32_t> idx[2];
    int c = xPortGetCoreID() & 1;
    char* b = bufs[c][idx[c]++ & 7];
    va_list ap; va_start(ap, f); vsnprintf(b, 96, f, ap); va_end(ap);
    return b;
}
#define fmt wf_fmt
const char* wf_clip(const char* s, int n) {
    if (!s || !*s) return "<hidden>";
    static char bufs[2][6][40];
    static std::atomic<uint32_t> bi[2];
    int c = xPortGetCoreID() & 1;
    char* b = bufs[c][bi[c]++ % 6];
    if (n > 39) n = 39;
    int i = 0;
    for (; s[i] && i < n; i++) { unsigned char c = (unsigned char)s[i]; b[i] = (c < 0x20 || c > 0x7E) ? '?' : (char)c; }
    b[i] = 0;
    return b;
}

void wf_sanitize(char* dst, size_t dstsize, const char* src, int srclen) {
    if (!dstsize) return;
    size_t i = 0;
    for (; src && i + 1 < dstsize && (srclen < 0 ? src[i] != 0 : (int)i < srclen); i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c < 0x20 || c > 0x7E) ? '?' : (char)c;
    }
    dst[i] = 0;
}

// Evil-twin heuristic: same SSID, different BSSID, and either a different security mode or two known
// vendor OUIs that differ. Locally administered BSSIDs (mesh / multi-SSID virtual APs) only count on auth.
void wf_compute_twins(WfAp* a, int n) {
    for (int i = 0; i < n; i++) a[i].twin = 0;
    for (int i = 0; i < n; i++) {
        if (!a[i].ssid[0]) continue;
        for (int j = i + 1; j < n; j++) {
            if (strcmp(a[i].ssid, a[j].ssid) || !memcmp(a[i].bssid, a[j].bssid, 6)) continue;
            bool diff = a[i].auth != a[j].auth;
            if (!diff) {
                const char* vi = wf_vendor(a[i].bssid);
                const char* vj = wf_vendor(a[j].bssid);
                bool la = (a[i].bssid[0] & 2) || (a[j].bssid[0] & 2);
                if (!la && vi && vj && strcmp(vi, vj)) diff = true;
            }
            if (diff) { a[i].twin = 1; a[j].twin = 1; }
        }
    }
}
const char* wf_info() {
    if (g_radio != R_WIFI) return "--";
    if (g_naps > 0) return fmt("%d", g_naps > 99 ? 99 : g_naps);
    return "ON";
}

// ---------------- drawing ----------------
lv_obj_t* wf_bars(lv_obj_t* p, int x, int y, int level, lv_color_t c) {
    static char rows[7][12];
    for (int yy = 0; yy < 7; yy++) {
        int k = 0;
        for (int i = 0; i < 4; i++) {
            float h = 2 + i * 1.67f;
            bool on = (7 - yy) <= h;
            rows[yy][k++] = on ? '1' : '0';
            rows[yy][k++] = on && i < level ? '1' : '0';
            if (i < 3) rows[yy][k++] = '0';
        }
        rows[yy][k] = 0;
    }
    const char* rp[7] = {rows[0], rows[1], rows[2], rows[3], rows[4], rows[5], rows[6]};
    return ui_bits(p, x, y, rp, 7, c, 1);
}
void wf_hist(lv_obj_t* p, int y, const int* vals, int live, int px, int max_h) {
    for (int i = 0; i < 13; i++) {
        int x = 4 + i * 10;
        int h = vals[i] * px; if (h > max_h) h = max_h; if (vals[i] > 0 && h < 1) h = 1;
        bool lv = live == i + 1;
        if (h) ui_rect(p, x, y + 3 + max_h - h, 7, h, lv ? P.orange : P.ink);
        if (i == 0 || i == 5 || i == 10 || i == 12) {
            char d[4]; snprintf(d, sizeof d, "%d", i + 1);
            int w = ui_pnum_w(d);
            ui_pnum(p, x + (7 - w) / 2, y + 3 + max_h + 2, d, lv ? P.ink : P.soft);
        }
    }
    ui_hline(p, 0, y + 3 + max_h + 8, SCR_W, P.ink);
}
lv_obj_t* wf_stamp_verdict(lv_obj_t* p, int rx, int y, int v) {
    switch (v) {
        case 1: return ui_stamp(p, rx, y, "PASS", P.green, true);
        case 2: return ui_stamp(p, rx, y, "WARN", P.ink, true);
        case 3: return ui_stamp(p, rx, y, "FAIL", P.redtext, true);
        case 4: return ui_stamp(p, rx, y, "SKIP", P.soft, true);
        default: return ui_text_r(p, rx, y, "...", S11, P.soft);
    }
}
