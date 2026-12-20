// 04 BLE detectors: SPAM WATCH, FLIPPER, SKIMMER, REMOTE ID. All passive (scan only).
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "ble_core.h"
#include "ble_ui.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static uint32_t addr_hash(const ble_addr_t* a) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; i++) { h ^= a->val[i]; h *= 16777619u; }
    return h ^ a->type;
}

// =====================================================================
// SPAM WATCH: floods of pairing pop-up adverts from many throwaway addresses.
// =====================================================================
enum { SP_APPLE, SP_FASTPAIR, SP_SWIFT, SP_SAMSUNG, SP_N };
static const char* k_sp_name[SP_N] = {"APPLE", "FASTPAIR", "SWIFT", "SAMSUNG"};
#define SP_RING 160
#define SP_WIN_MS 10000
#define SP_ALERT 10            // distinct addresses per 10 s that make a flood
struct SpEv { uint32_t h, t; };
static struct {
    SemaphoreHandle_t mx;
    SpEv ring[SP_N][SP_RING]; int head[SP_N];
    uint32_t pkts[SP_N];
} sp;
static struct {
    lv_obj_t* body; bool ok; int cur[SP_N]; uint32_t pkt_prev[SP_N]; float pps[SP_N];
    int peak; int peak_cat; uint32_t peak_t; bool alerted;
    uint32_t sig; BlScreen scr;
} spu;

static int sp_classify(const uint8_t* d, int len) {
    uint16_t c; int l; const uint8_t* m = ad_manuf(d, len, &c, &l);
    if (m && c == 0x004C && l >= 1 && (m[0] == 0x07 || m[0] == 0x0F)) return SP_APPLE;   // proximity pairing / nearby action
    if (ad_svc_data16(d, len, 0xFE2C, &l)) return SP_FASTPAIR;                            // Google Fast Pair
    if (m && c == 0x0006 && l >= 2 && m[0] == 0x03) return SP_SWIFT;                       // Microsoft Swift Pair beacon
    // Samsung EasySetup pop-ups (buds 42 09 .., watch 01 00 02 00 ..): pattern from public spam tooling, unverified
    if (m && c == 0x0075 && l >= 3 && ((m[0] == 0x42 && m[1] == 0x09) || (m[0] == 0x01 && m[1] == 0x00 && m[2] == 0x02))) return SP_SAMSUNG;
    return -1;
}
static void sp_hook(const ble_addr_t* a, int8_t, uint8_t evtype, const uint8_t* d, uint8_t len) {
    if (evtype == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) return;
    int c = sp_classify(d, len);
    if (c < 0 || !sp.mx) return;
    xSemaphoreTake(sp.mx, portMAX_DELAY);
    sp.ring[c][sp.head[c]] = {addr_hash(a), now_ms() | 1};
    sp.head[c] = (sp.head[c] + 1) % SP_RING;
    sp.pkts[c]++;
    xSemaphoreGive(sp.mx);
}
static void sp_compute() {
    // Copy the in-window hashes under the lock (O(n)); the O(n^2) dedupe runs after releasing it, so the
    // NimBLE task's sp_hook never waits on it.
    static uint32_t hs[SP_N][SP_RING];
    int hn[SP_N]; uint32_t pk[SP_N];
    uint32_t now = now_ms();
    xSemaphoreTake(sp.mx, portMAX_DELAY);
    for (int c = 0; c < SP_N; c++) {
        hn[c] = 0;
        for (int i = 0; i < SP_RING; i++) {
            const SpEv& e = sp.ring[c][i];
            if (!e.t || now - e.t > SP_WIN_MS) continue;
            hs[c][hn[c]++] = e.h;
        }
        pk[c] = sp.pkts[c];
    }
    xSemaphoreGive(sp.mx);
    for (int c = 0; c < SP_N; c++) {
        int n = 0;
        for (int i = 0; i < hn[c]; i++) {
            bool dup = false; for (int j = 0; j < n; j++) if (hs[c][j] == hs[c][i]) { dup = true; break; }
            if (!dup) hs[c][n++] = hs[c][i];
        }
        spu.cur[c] = n;
        spu.pps[c] = spu.pps[c] * 0.5f + (pk[c] - spu.pkt_prev[c]) * 0.5f;
        spu.pkt_prev[c] = pk[c];
    }
    for (int c = 0; c < SP_N; c++)
        if (spu.cur[c] > spu.peak) { spu.peak = spu.cur[c]; spu.peak_cat = c; spu.peak_t = blec_clock_s(); }
}
static int sp_top() {
    int top = 0;
    for (int c = 1; c < SP_N; c++) if (spu.cur[c] > spu.cur[top]) top = c;
    return top;
}
static void sp_alert() {   // #EVT on the rising edge of a flood; runs every tick, screen on or off
    int top = sp_top();
    bool flood = spu.cur[top] >= SP_ALERT;
    if (flood != spu.alerted) {
        spu.alerted = flood;
        if (flood) printf("#EVT ble.spam %s %d\n", k_sp_name[top], spu.cur[top]);
    }
}
static void sp_render(bool force = true) {
    if (!spu.ok) { if (force) { lv_obj_clean(spu.body); bl_empty(spu.body, 30, "BLE FAIL", nullptr); } return; }
    sp_alert();
    int top = sp_top();
    bool flood = spu.cur[top] >= SP_ALERT;
    float pps = 0; for (float p : spu.pps) pps += p;
    BlSig g; g.add(spu.cur, sizeof spu.cur); g.i(top); g.i(flood); g.i((int)lroundf(pps));
    g.i(spu.peak); g.i(spu.peak_cat); g.i(spu.peak_t); g.i(time_valid());
    g.i((int)(blec_clock_s() - now_ms() / 1000));   // test-clock skew moves the MAX hh:mm label
    if (!force && g.h == spu.sig) return;
    spu.sig = g.h;
    lv_obj_clean(spu.body);
    if (flood) {
        lv_obj_t* band = ui_rect(spu.body, 0, 0, SCR_W, 46, P.red);
        ui_text(band, 4, 5, "SPAM", S22, P.key);
        ui_text(band, 4, 33, fmt("%s \xC2\xB7 %d ADDR", k_sp_name[top], spu.cur[top]), S11, P.key);
    } else {
        ui_text(spu.body, 4, 5, "QUIET", S22, P.ink);
        ui_text(spu.body, 4, 33, fmt("%.0f POPUP PKT/S", pps), S11, P.soft);
        ui_stamp(spu.body, SCR_W - 4, 9, "CLEAR", P.green, true);
        ui_hline(spu.body, 0, 46, SCR_W, P.ink);
    }
    ui_text(spu.body, 4, 52, "ADDRESSES / 10 S", S11, P.soft);
    for (int c = 0; c < SP_N; c++) {
        int y = 68 + c * 22;
        ui_text(spu.body, 4, y, k_sp_name[c], S11, P.ink);
        ui_text_r(spu.body, SCR_W - 4, y, fmt("%d", spu.cur[c]), S11, P.ink);
        int w = spu.cur[c] * (SCR_W - 8) / 30;
        if (w > SCR_W - 8) w = SCR_W - 8;
        ui_rect(spu.body, 4, y + 13, SCR_W - 8, 1, P.rule);
        if (w > 0) ui_rect(spu.body, 4, y + 12, w, 3, c == top && !flood ? P.orange : P.ink);
    }
    ui_dash(spu.body, 4, 160, SCR_W - 8);
    if (spu.peak) ui_text(spu.body, 4, 166, fmt("MAX %d %s %s", spu.peak, bl_clip(k_sp_name[spu.peak_cat], 5), blec_clock_hhmm(spu.peak_t)), S11, P.soft);
    else ui_text(spu.body, 4, 166, "NO FLOOD SEEN", S11, P.soft);
}
static void sp_enter(lv_obj_t* root) {
    ui_title(root, 4, "SPAM WATCH", "");
    spu.body = ui_body(root);
    if (!sp.mx) sp.mx = xSemaphoreCreateMutex();
    spu.scr.reset();
    spu.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(false, BLEC_DUTY_LIST);   // passive: we only need the adverts
    blec_hook_add(sp_hook);
    sp_compute(); sp_render();
    ui_keys("RESET", true, "", false);
}
static void sp_leave() { blec_hook_remove(sp_hook); blec_release(BLEC_SCAN); }
static bool sp_key(Key k) {
    if (k == K_A_HOLD) {
        xSemaphoreTake(sp.mx, portMAX_DELAY); memset(sp.ring, 0, sizeof sp.ring); xSemaphoreGive(sp.mx);
        spu.peak = 0; memset(spu.cur, 0, sizeof spu.cur); sp_render();
        return true;
    }
    return false;
}
static void sp_tick(uint32_t) {
    if (!spu.ok) return;
    int e = spu.scr.poll();
    if (e > 0) blec_scan_stop();   // screen off: stop listening, keep the counters / alert logic running
    sp_compute(); sp_alert();
    if (spu.scr.off) return;
    if (e < 0) { blec_scan_start(false, BLEC_DUTY_LIST); sp_render(true); return; }
    sp_render(false);
}
static const App APP_SPAM = {"ble.spam", "SPAM WATCH", 4, sp_enter, sp_leave, sp_key, sp_tick, false, 1000};

// =====================================================================
// Generic "suspect list" screen used by FLIPPER and SKIMMER
// =====================================================================
struct Suspect { ble_addr_t addr; int8_t rssi; char label[20]; char why[19]; bool strong; };
struct SusList {
    lv_obj_t* body; bool ok; int sel, top, n; ble_addr_t sel_addr;
    Suspect s[24];
    uint32_t sig; BlScreen scr;
};

// Returns true when the list was rebuilt (callers that decorate rows redraw only then).
static bool sus_render(SusList& L, const char* none_big, const char* none_soft, bool force) {
    if (!L.ok) { if (force) { lv_obj_clean(L.body); bl_empty(L.body, 30, "BLE FAIL", nullptr); } return false; }
    int vis = 7;
    if (L.n) {
        for (int i = 0; i < L.n; i++) if (!memcmp(L.s[i].addr.val, L.sel_addr.val, 6)) { L.sel = i; break; }
        if (L.sel >= L.n) L.sel = 0;
        bl_scroll(L.sel, L.n, vis, &L.top);
        L.sel_addr = L.s[L.sel].addr;
    }
    BlSig g; g.i(L.n); g.i(L.sel); g.i(L.top);
    for (int i = 0; i < vis && L.top + i < L.n; i++) {
        Suspect& s = L.s[L.top + i];
        g.addr(s.addr); g.rssi(s.rssi); g.s(s.label); g.s(s.why); g.i(s.strong);
    }
    if (!force && g.h == L.sig) return false;
    L.sig = g.h;
    lv_obj_clean(L.body);
    ui_title_sub(fmt("%d", L.n));
    if (!L.n) { bl_empty(L.body, 30, none_big, none_soft); return true; }
    for (int i = 0; i < vis && L.top + i < L.n; i++) {
        Suspect& s = L.s[L.top + i];
        bl_row(L.body, i * 24, L.sel == L.top + i, bl_clip(s.label, 12), fmt("%d", s.rssi), s.why, nullptr);
    }
    return true;
}
// Shared tick: collect (and its #EVT) every tick; with the screen off stop scanning and skip drawing.
static void sus_tick(SusList& L, void (*collect)(), void (*render)(bool)) {
    if (!L.ok) return;
    int e = L.scr.poll();
    if (e > 0) blec_scan_stop();
    collect();
    if (L.scr.off) return;
    if (e < 0) { blec_scan_start(true, BLEC_DUTY_LIST); render(true); return; }
    render(false);
}
static bool sus_key(SusList& L, Key k, void (*render)(bool)) {
    if ((k == K_B_TAP) && L.n) { L.sel = (L.sel + 1) % L.n; L.sel_addr = L.s[L.sel].addr; render(true); return true; }
    if (k == K_A_TAP && L.n) { ble_find_open(L.s[L.sel].addr, L.s[L.sel].label); return true; }
    return false;
}

// =====================================================================
// FLIPPER: Flipper Zero BLE (name / service UUID / MAC prefix).
// =====================================================================
// UNVERIFIED (community detectors, not SIG-assigned): Flipper advertises 16-bit UUID 0x3081 (black body),
// 0x3082 (white), 0x3083 (transparent); stock MACs start 80:E1:26 / 80:E1:27. Flipper Devices Inc. company ID
// 0x0E29 is SIG-verified but not known to appear in its adverts.
static SusList fl;
static uint32_t fl_seen_total;
static bool fl_match(const BleDev& v, Suspect& s) {
    const char* color = nullptr;
    if (dev_has_uuid16(v, 0x3081)) color = "BLACK";
    else if (dev_has_uuid16(v, 0x3082)) color = "WHITE";
    else if (dev_has_uuid16(v, 0x3083)) color = "CLEAR";
    bool name = !strncasecmp(v.name, "Flipper", 7);
    bool oui = (v.addr.type == BLE_ADDR_PUBLIC) && v.addr.val[5] == 0x80 && v.addr.val[4] == 0xE1 && (v.addr.val[3] == 0x26 || v.addr.val[3] == 0x27);
    uint16_t c; int l; bool mfr = dev_manuf(v, &c, &l) && c == 0x0E29;
    if (!color && !name && !oui && !mfr) return false;
    s.addr = v.addr; s.rssi = v.rssi_avg;
    snprintf(s.label, sizeof s.label, "%s", v.name[0] ? v.name : "FLIPPER?");
    if (color) snprintf(s.why, sizeof s.why, "UUID %s%s", color, name ? " NAME" : "");
    else if (name) snprintf(s.why, sizeof s.why, "NAME%s", oui ? " + MAC" : "");
    else if (mfr) snprintf(s.why, sizeof s.why, "MAKER ID 0E29");
    else snprintf(s.why, sizeof s.why, "MAC 80:E1:%02X", v.addr.val[3]);
    s.strong = color || (name && oui);
    return true;
}
static void fl_collect() {
    BleDev* b = bl_snapbuf();
    int n = blec_snapshot(b, BLEC_MAX_DEVS), prev = fl.n;
    fl.n = 0;
    for (int i = 0; i < n && fl.n < 24; i++) if (now_ms() - b[i].last_ms < 60000 && fl_match(b[i], fl.s[fl.n])) fl.n++;
    if (fl.n > prev) { fl_seen_total += fl.n - prev; printf("#EVT ble.flipper %d\n", fl.n); }
}
static void fl_render(bool force) { sus_render(fl, "NONE", "NO FLIPPER ZERO\nIN RANGE. CHECKS\nNAME, UUID 308x,\nMAC 80:E1:26/27.", force); }
static void fl_enter(lv_obj_t* root) {
    ui_title(root, 4, "FLIPPER", "");
    fl.body = ui_body(root); fl.sel = fl.top = 0; fl.scr.reset();
    // active: the name ("Flipper ...") may only be in the scan response
    fl.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(true, BLEC_DUTY_LIST);
    fl_collect(); fl_render(true);
    ui_keys("FIND", false, "NEXT", false);
}
static void fl_leave() { blec_release(BLEC_SCAN); }
static bool fl_key(Key k) { return sus_key(fl, k, fl_render); }
static void fl_tick(uint32_t) { sus_tick(fl, fl_collect, fl_render); }
static const App APP_FLIPPER = {"ble.flipper", "FLIPPER", 4, fl_enter, fl_leave, fl_key, fl_tick, false, 1000};

// =====================================================================
// SKIMMER: serial Bluetooth modules commonly wired into card skimmers.
// HC-05/HC-06 are classic-BT only and invisible to a BLE scan; the BLE clones (HC-08, HM-10, JDY, AT-09,
// MLT-BT05, CC41-A) are what this can see.
// =====================================================================
static SusList sk;
static const char* k_sk_names[] = {"HC-05", "HC-06", "HC-08", "HC-02", "HM-10", "HMSOFT", "BT05", "BT04", "JDY-", "MLT-BT05",
                                   "AT-09", "CC41", "RNBT-", "LINVOR", "SPP-CA", "ZS-040", "BT-HC", "BLE-SPP"};
static bool sk_match(const BleDev& v, Suspect& s) {
    char up[21]; int i = 0;
    for (; v.name[i] && i < 20; i++) up[i] = toupper((unsigned char)v.name[i]);
    up[i] = 0;
    const char* hit = nullptr;
    for (auto p : k_sk_names) if (!strncmp(up, p, strlen(p))) { hit = p; break; }
    bool uart = dev_has_uuid16(v, 0xFFE0);
    if (!hit && !(uart && !v.name[0])) return false;
    s.addr = v.addr; s.rssi = v.rssi_avg; s.strong = hit != nullptr;
    snprintf(s.label, sizeof s.label, "%s", v.name[0] ? v.name : "NO NAME");
    snprintf(s.why, sizeof s.why, "%s", hit ? (uart ? "NAME+FFE0" : "SERIAL MOD") : "FFE0 ANON");
    return true;
}
static void sk_collect() {
    BleDev* b = bl_snapbuf();
    int n = blec_snapshot(b, BLEC_MAX_DEVS), prev = sk.n;
    sk.n = 0;
    for (int i = 0; i < n && sk.n < 24; i++) if (now_ms() - b[i].last_ms < 60000 && sk_match(b[i], sk.s[sk.n])) sk.n++;
    if (sk.n > prev) printf("#EVT ble.skimmer %d\n", sk.n);
}
static void sk_render(bool force) {
    if (!sus_render(sk, "NONE SEEN", "LOOKS FOR BLE\nSERIAL MODULES.\nCLASSIC HC-05/06\nARE NOT VISIBLE\nTO A BLE SCAN.", force)) return;
    // stamp strong matches
    if (sk.n) {
        int vis = 7;
        for (int i = 0; i < vis && sk.top + i < sk.n; i++) {
            Suspect& s = sk.s[sk.top + i];
            bool sel = sk.sel == sk.top + i;
            ui_stamp(sk.body, SCR_W - 4, i * 24 + 12, s.strong ? "LIKELY" : "MAYBE", sel ? P.onOrange : (s.strong ? P.redtext : P.soft), true);
        }
    }
}
static void sk_enter(lv_obj_t* root) {
    ui_title(root, 4, "SKIMMER", "");
    sk.body = ui_body(root); sk.sel = sk.top = 0; sk.scr.reset();
    // active: module names (HC-08, HMSoft, JDY-..) often sit in the scan response only
    sk.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(true, BLEC_DUTY_LIST);
    sk_collect(); sk_render(true);
    ui_keys("FIND", false, "NEXT", false);
}
static void sk_leave() { blec_release(BLEC_SCAN); }
static bool sk_key(Key k) { return sus_key(sk, k, sk_render); }
static void sk_tick(uint32_t) { sus_tick(sk, sk_collect, sk_render); }
static const App APP_SKIM = {"ble.skimmer", "SKIMMER", 4, sk_enter, sk_leave, sk_key, sk_tick, false, 1000};

// =====================================================================
// REMOTE ID: ASTM F3411 over BLE legacy advertising (service data UUID 0xFFFA, app code 0x0D).
// BT5 long-range extended adverts (and message packs) need CONFIG_BT_NIMBLE_EXT_ADV: not enabled.
// =====================================================================
struct Drone {
    bool used; ble_addr_t addr; int8_t rssi; uint32_t last_ms;
    char id[21]; uint8_t idtype, uatype;
    bool has_loc; uint8_t status; int32_t lat, lon; float alt, height, speed, vspeed; int dir;
    bool has_op; int32_t op_lat, op_lon;
    char op_id[21]; char self[24];
};
static struct { SemaphoreHandle_t mx; Drone d[8]; } rid;
static void rid_str(char* dst, const uint8_t* s, int n) {
    int k = 0;
    for (int i = 0; i < n && s[i]; i++) dst[k++] = (s[i] >= 0x20 && s[i] < 0x7F) ? s[i] : '?';
    dst[k] = 0;
}
static int32_t le32(const uint8_t* p) { return (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24)); }
static uint16_t le16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static void rid_msg(Drone& d, const uint8_t* m) {
    switch (m[0] >> 4) {
        case 0x0: d.idtype = m[1] >> 4; d.uatype = m[1] & 15; rid_str(d.id, m + 2, 20); break;
        case 0x1: {
            d.has_loc = true;
            d.status = m[1] >> 4;
            bool ew = m[1] & 2, mult = m[1] & 1;
            d.dir = m[2] + (ew ? 180 : 0);
            d.speed = mult ? m[3] * 0.75f + 63.75f : m[3] * 0.25f;
            d.vspeed = (int8_t)m[4] * 0.5f;
            d.lat = le32(m + 5); d.lon = le32(m + 9);
            d.alt = le16(m + 15) * 0.5f - 1000.0f;
            d.height = le16(m + 17) * 0.5f - 1000.0f;
            break;
        }
        case 0x3: rid_str(d.self, m + 2, 23); break;
        case 0x4: d.has_op = true; d.op_lat = le32(m + 2); d.op_lon = le32(m + 6); break;
        case 0x5: rid_str(d.op_id, m + 2, 20); break;
    }
}
static void rid_hook(const ble_addr_t* a, int8_t rssi, uint8_t evtype, const uint8_t* d, uint8_t len) {
    int l; const uint8_t* p = ad_svc_data16(d, len, 0xFFFA, &l);
    if (!p || l < 2 + 25 || p[0] != 0x0D || !rid.mx) return;
    xSemaphoreTake(rid.mx, portMAX_DELAY);
    int idx = -1, fr = -1;
    for (int i = 0; i < 8; i++) {
        if (rid.d[i].used && !memcmp(rid.d[i].addr.val, a->val, 6)) { idx = i; break; }
        if (fr < 0 && (!rid.d[i].used || now_ms() - rid.d[i].last_ms > 300000)) fr = i;
    }
    bool fresh = false;
    if (idx < 0 && fr >= 0) { idx = fr; memset(&rid.d[idx], 0, sizeof(Drone)); rid.d[idx].used = true; rid.d[idx].addr = *a; fresh = true; }
    if (idx >= 0) {
        Drone& dr = rid.d[idx];
        dr.rssi = rssi; dr.last_ms = now_ms();
        rid_msg(dr, p + 2);
    }
    xSemaphoreGive(rid.mx);
    if (fresh) printf("#EVT ble.rid new %s\n", blec_addr_str(*a));
}
static const char* ua_name(int t) {
    static const char* n[] = {"UNDECLARED", "AEROPLANE", "MULTIROTOR", "GYROPLANE", "HYBRID VTOL", "ORNITHOPTER", "GLIDER", "KITE",
                              "FREE BALLOON", "CAPT BALLOON", "AIRSHIP", "PARACHUTE", "ROCKET", "TETHERED", "GROUND OBST", "OTHER"};
    return n[t & 15];
}
static const char* st_name(int s) {
    static const char* n[] = {"UNDECLARED", "GROUND", "AIRBORNE", "EMERGENCY", "RID FAILURE"};
    return s < 5 ? n[s] : "RESERVED";
}
static struct { lv_obj_t* body; bool ok, detail; int sel, n; Drone snap[8]; BlLines L; uint32_t sig; BlScreen scr; } ridu;
static void rid_sig_drone(BlSig& g, const Drone& d) {   // what is shown: everything but the arrival time, RSSI in 2 dB steps
    Drone c; memcpy(&c, &d, sizeof c);   // memcpy keeps padding bytes identical, so equal drones hash equal
    c.last_ms = 0; c.rssi = (int8_t)(c.rssi >> 1);
    g.add(&c, sizeof c);
}
static void rid_snapshot() {
    xSemaphoreTake(rid.mx, portMAX_DELAY);
    ridu.n = 0;
    for (auto& d : rid.d) if (d.used && now_ms() - d.last_ms < 120000) memcpy(&ridu.snap[ridu.n++], &d, sizeof d);
    xSemaphoreGive(rid.mx);
}
static void rid_render(bool force = true) {
    if (!ridu.ok) { if (force) { lv_obj_clean(ridu.body); bl_empty(ridu.body, 30, "BLE FAIL", nullptr); } return; }
    rid_snapshot();
    if (!ridu.n) ridu.detail = false;
    if (ridu.n && ridu.sel >= ridu.n) ridu.sel = 0;
    BlSig g; g.i(ridu.n); g.i(ridu.sel); g.i(ridu.detail); g.i(ridu.L.off);
    if (ridu.detail) rid_sig_drone(g, ridu.snap[ridu.sel]);
    else for (int i = 0; i < ridu.n && i < 7; i++) rid_sig_drone(g, ridu.snap[i]);
    if (!force && g.h == ridu.sig) return;
    ridu.sig = g.h;
    lv_obj_clean(ridu.body);
    ui_title_sub(fmt("%d", ridu.n));
    if (!ridu.n) { bl_empty(ridu.body, 30, "NO DRONES", "ASTM REMOTE ID\nOVER BLUETOOTH 4\nLEGACY ADVERTS."); return; }
    Drone& c = ridu.snap[ridu.sel];
    if (ridu.detail) {
        int off = ridu.L.off; ridu.L.clear();
        ridu.L.add("~UAS ID"); ridu.L.add(c.id[0] ? c.id : "--");
        ridu.L.kv("TYPE", ua_name(c.uatype));
        if (c.has_loc) {
            ridu.L.kv("STATUS", st_name(c.status));
            ridu.L.kv("LAT", fmt("%.5f", c.lat / 1e7));
            ridu.L.kv("LON", fmt("%.5f", c.lon / 1e7));
            ridu.L.kv("ALT", fmt("%.0f M", c.alt));
            ridu.L.kv("HEIGHT", fmt("%.0f M", c.height));
            ridu.L.kv("SPEED", fmt("%.1f M/S", c.speed));
            ridu.L.kv("TRACK", fmt("%d", c.dir));
        } else ridu.L.add("~NO POSITION YET");
        if (c.has_op) { ridu.L.add("~OPERATOR AT"); ridu.L.add(fmt("%.5f,%.5f", c.op_lat / 1e7, c.op_lon / 1e7)); }
        if (c.op_id[0]) { ridu.L.add("~OPERATOR ID"); ridu.L.add(c.op_id); }
        if (c.self[0]) { ridu.L.add("~SELF ID"); ridu.L.wrap(c.self); }
        ridu.L.kv("RSSI", fmt("%d dBm", c.rssi));
        ridu.L.off = off < ridu.L.n ? off : 0;
        bl_lines_render(ridu.body, 4, 14, ridu.L);
        return;
    }
    for (int i = 0; i < ridu.n && i < 7; i++) {
        Drone& d = ridu.snap[i];
        const char* id = d.id[0] ? d.id : blec_addr_str(d.addr);
        int il = strlen(id);
        bl_row(ridu.body, i * 24, i == ridu.sel, il > 13 ? id + il - 13 : id, fmt("%d", d.rssi),
               d.has_loc ? fmt("ALT %.0fM %.0fM/S", d.alt, d.speed) : "NO POSITION", nullptr);
    }
}
static void rid_keys() { if (ridu.detail) ui_keys("FIND", false, "MORE", false); else ui_keys("INFO", false, "NEXT", false); }
static void rid_enter(lv_obj_t* root) {
    ui_title(root, 4, "REMOTE ID", "");
    ridu.body = ui_body(root); ridu.detail = false; ridu.sel = 0;
    if (!rid.mx) rid.mx = xSemaphoreCreateMutex();
    ridu.scr.reset();
    ridu.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(false, BLEC_DUTY_LIST);
    blec_hook_add(rid_hook);
    rid_render(); rid_keys();
}
static void rid_leave() { blec_hook_remove(rid_hook); blec_release(BLEC_SCAN); }
static bool rid_key(Key k) {
    if (ridu.detail) {
        if (k == K_B_HOLD) { ridu.detail = false; rid_render(); rid_keys(); return true; }
        if (k == K_B_TAP) { bl_lines_page(ridu.L, 14); rid_render(); return true; }
        if (k == K_A_TAP && ridu.n) { ble_find_open(ridu.snap[ridu.sel].addr, "DRONE"); return true; }
        return false;
    }
    if ((k == K_B_TAP) && ridu.n) { ridu.sel = (ridu.sel + 1) % ridu.n; rid_render(); return true; }
    if (k == K_A_TAP && ridu.n) { ridu.detail = true; ridu.L.off = 0; rid_render(); rid_keys(); return true; }
    return false;
}
static void rid_tick(uint32_t) {
    if (!ridu.ok) return;
    int e = ridu.scr.poll();
    if (e > 0) { blec_scan_stop(); return; }   // #EVT ble.rid comes from the hook; nothing to draw while off
    if (ridu.scr.off) return;
    if (e < 0) { blec_scan_start(false, BLEC_DUTY_LIST); rid_render(true); return; }
    rid_render(false);
}
static const App APP_RID = {"ble.rid", "REMOTE ID", 4, rid_enter, rid_leave, rid_key, rid_tick, false, 1000};

void ble_detect_register() {
    modules_add_child(4, &APP_SPAM);
    modules_add_child(4, &APP_FLIPPER);
    modules_add_child(4, &APP_SKIM);
}
void ble_rid_register() { modules_add_child(4, &APP_RID); }
