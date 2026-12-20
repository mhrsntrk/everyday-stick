// 04 BLE: SCANNER, FINDER, BEACONS + shared list/detail helpers, module registration and CLI hooks.
// Trackers: ble_trackers.cpp. Spam/Flipper/Skimmer/Remote ID: ble_detect.cpp. GATT: ble_gatt.cpp. Media: ble_media.cpp.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "ble_core.h"
#include "ble_ui.h"
#include <M5Unified.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include "esp_heap_caps.h"

void ble_rid_register();

// =====================================================================
// Shared helpers
// =====================================================================
const char* bl_clip(const char* s, int n) {
    static char b[4][40]; static int i;
    i = (i + 1) % 4;
    if (n > 39) n = 39;
    strncpy(b[i], s ? s : "", n); b[i][n] = 0;
    return b[i];
}
lv_obj_t* bl_row(lv_obj_t* parent, int y, bool sel, const char* top, const char* top_r,
                 const char* bot, const char* bot_r, const char* stamp, lv_color_t stamp_c) {
    lv_obj_t* r = ui_rect(parent, 0, y, SCR_W, 24, sel ? P.orange : P.paper);
    if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
    lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
    if (top) ui_text(r, 4, 1, top, S11, ink);
    if (stamp) ui_stamp(r, SCR_W - 4, 1, stamp, sel ? P.onOrange : stamp_c, true);
    else if (top_r) ui_text_r(r, SCR_W - 4, 1, top_r, S11, ink);
    if (bot) ui_text(r, 4, 12, bot, S11, soft);
    if (bot_r) ui_text_r(r, SCR_W - 4, 12, bot_r, S11, soft);
    return r;
}
void bl_scroll(int sel, int count, int vis, int* top) {
    if (sel < *top) *top = sel;
    if (sel >= *top + vis) *top = sel - vis + 1;
    if (*top > count - vis) *top = count - vis;
    if (*top < 0) *top = 0;
}
void bl_empty(lv_obj_t* body, int y, const char* big, const char* soft) {
    ui_text(body, 4, y, big, S22, P.ink);
    if (soft) ui_text(body, 4, y + 30, soft, S11, P.soft);
}
void BlLines::add(const char* s) {
    if (n >= 40) return;
    strncpy(l[n], s, 18); l[n][18] = 0; n++;
}
void BlLines::addf(const char* f, ...) {
    char b[64]; va_list ap; va_start(ap, f); vsnprintf(b, sizeof b, f, ap); va_end(ap);
    add(b);
}
void BlLines::kv(const char* k, const char* v) {
    // '~' prefix marks the label part soft when rendered
    char b[40]; int kl = strlen(k), vl = strlen(v);
    if (kl + vl + 1 > 18) vl = 18 - kl - 1;
    if (vl < 0) vl = 0;
    snprintf(b, sizeof b, "~%s%*s%.*s", k, 18 - kl - vl, "", vl, v);
    if (n < 40) { strncpy(l[n], b, 18); l[n][18] = 0; n++; }
}
void BlLines::hex(const uint8_t* d, int len) {
    for (int i = 0; i < len; i += 9) {
        char b[20]; int k = 0;
        for (int j = i; j < len && j < i + 9; j++) k += snprintf(b + k, sizeof b - k, "%02X", d[j]);
        add(b);
    }
}
void BlLines::wrap(const char* s) {
    char line[19]; int ln = 0;
    const char* p = s;
    while (*p) {
        while (*p == ' ') p++;
        const char* w = p; while (*p && *p != ' ') p++;
        int wl = p - w;
        while (wl > 18) {   // hard-split long words
            if (ln) { line[ln] = 0; add(line); ln = 0; }
            memcpy(line, w, 18); line[18] = 0; add(line); w += 18; wl -= 18;
        }
        if (ln && ln + 1 + wl > 18) { line[ln] = 0; add(line); ln = 0; }
        if (ln) line[ln++] = ' ';
        memcpy(line + ln, w, wl); ln += wl;
    }
    if (ln) { line[ln] = 0; add(line); }
}
void bl_lines_render(lv_obj_t* parent, int y, int rows, BlLines& L) {
    for (int i = 0; i < rows && L.off + i < L.n; i++) {
        const char* s = L.l[L.off + i];
        if (s[0] == '~') {
            // label (soft) up to the first double space run, value (ink) right-aligned
            char k[19]; int kl = 0; s++;
            while (s[kl] && !(s[kl] == ' ' && (s[kl + 1] == ' ' || !s[kl + 1])) && kl < 18) { k[kl] = s[kl]; kl++; }
            k[kl] = 0;
            const char* v = s + kl; while (*v == ' ') v++;
            ui_text(parent, 4, y + i * 13, k, S11, P.soft);
            ui_text_r(parent, SCR_W - 4, y + i * 13, v, S11, P.ink);
        } else ui_text(parent, 4, y + i * 13, s, S11, P.ink);
    }
}
void bl_lines_page(BlLines& L, int rows) {
    L.off += rows;
    if (L.off >= L.n) L.off = 0;
}
BleDev* bl_snapbuf() {
    static BleDev* b;
    if (!b) b = (BleDev*)heap_caps_calloc(BLEC_MAX_DEVS, sizeof(BleDev), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) b = (BleDev*)calloc(BLEC_MAX_DEVS, sizeof(BleDev));
    return b;
}
const char* bl_dev_label(const BleDev& v) {
    static char b[4][24]; static int i; i = (i + 1) % 4;
    if (v.name[0]) { strncpy(b[i], v.name, 23); b[i][23] = 0; return b[i]; }
    uint16_t c; int l; const uint8_t* m = dev_manuf(v, &c, &l);
    if (m && c == 0x004C && l >= 1) {
        const char* t = nullptr;
        switch (m[0]) {
            case 0x02: t = "IBEACON"; break; case 0x07: t = "AIRPODS?"; break; case 0x09: t = "AIRPLAY"; break;
            case 0x0C: t = "HANDOFF"; break; case 0x10: t = "APPLE NEARBY"; break; case 0x12: t = "FINDMY"; break;
            case 0x0F: t = "APPLE ACTION"; break; case 0x05: t = "AIRDROP"; break;
        }
        if (t) { snprintf(b[i], 24, "%s", t); return b[i]; }
    }
    static const uint16_t svcs[] = {0xFEED, 0xFEEC, 0xFD84, 0xFD5A, 0xFE33, 0xFE2C, 0xFEAA, 0xFCB2, 0xFFFA, 0xFD6F, 0xFE9F};
    for (uint16_t u : svcs) if (dev_has_uuid16(v, u)) { snprintf(b[i], 24, "%s", blec_uuid16_name(u)); return b[i]; }
    if (m) {
        if (c == 0x0006) { snprintf(b[i], 24, "MICROSOFT"); return b[i]; }
        const char* n = blec_company(c);
        if (n) snprintf(b[i], 24, "%s", n); else snprintf(b[i], 24, "MFR %04X", c);
        return b[i];
    }
    snprintf(b[i], 24, "UNKNOWN");
    return b[i];
}
static void decode_block(const uint8_t* d, int len, BlLines& L) {
    int i = 0;
    while (i + 1 < len) {
        int l = d[i];
        if (l == 0 || i + 1 + l > len) break;
        uint8_t t = d[i + 1]; const uint8_t* p = d + i + 2; int pl = l - 1;
        switch (t) {
            case 0x01: L.addf("FLAGS %02X%s%s", pl ? p[0] : 0, pl && (p[0] & 2) ? " GEN" : pl && (p[0] & 1) ? " LTD" : "",
                              pl && (p[0] & 4) ? " LE" : ""); break;
            case 0x02: case 0x03:
                for (int k = 0; k + 1 < pl; k += 2) {
                    uint16_t u = p[k] | (p[k + 1] << 8); const char* n = blec_uuid16_name(u);
                    L.addf("UUID %04X %s", u, n ? n : "");
                }
                break;
            case 0x06: case 0x07:
                for (int k = 0; k + 15 < pl; k += 16) {
                    L.add("UUID128");
                    char h[40]; int o = 0; for (int j = 15; j >= 0; j--) o += snprintf(h + o, sizeof h - o, "%02X", p[k + j]);
                    L.add(bl_clip(h, 18)); L.add(h + 18);
                }
                break;
            case 0x08: case 0x09: { char raw[32], a[32]; int n = pl > 31 ? 31 : pl; memcpy(raw, p, n); raw[n] = 0; blec_ascii(a, raw, sizeof a); L.addf("NAME %s", a); break; }
            case 0x0A: if (pl) L.addf("TX %d dBm", (int8_t)p[0]); break;
            case 0x16:
                if (pl >= 2) { uint16_t u = p[0] | (p[1] << 8); const char* n = blec_uuid16_name(u); L.addf("SVC %04X %s", u, n ? n : ""); L.hex(p + 2, pl - 2); }
                break;
            case 0x19: if (pl >= 2) L.addf("APPEAR %04X", p[0] | (p[1] << 8)); break;
            case 0x14: case 0x15: L.addf("SOLICIT %d B", pl); break;
            case 0xFF:
                if (pl >= 2) { uint16_t c = p[0] | (p[1] << 8); const char* n = blec_company(c); L.addf("MFR %04X %s", c, n ? n : ""); L.hex(p + 2, pl - 2); }
                break;
            default: L.addf("AD %02X %d B", t, pl); L.hex(p, pl); break;
        }
        i += l + 1;
    }
}
void bl_decode_adv(const BleDev& v, BlLines& L) {
    decode_block(v.adv, v.adv_len, L);
    if (v.rsp_len) { L.add("~SCAN RESPONSE"); decode_block(v.rsp, v.rsp_len, L); }
}

// =====================================================================
// SCANNER
// =====================================================================
static struct {
    lv_obj_t* body; bool ok; bool detail; int sel, top, n; ble_addr_t sel_addr; bool have_sel;
    BlLines L; uint32_t sig; lv_obj_t* l_age; BlScreen scr;
} sc;
static void sc_keys();

// force: rebuild even if nothing visible changed (key presses, wake); ticks pass false.
static void sc_render(bool force = true) {
    if (!sc.ok) { if (force) { lv_obj_clean(sc.body); bl_empty(sc.body, 30, "BLE FAIL", "RADIO DID NOT START"); } return; }
    BleDev* s = bl_snapbuf();
    if (sc.detail) {
        BleDev v;
        if (!blec_dev_get(&sc.sel_addr, &v)) { sc.detail = false; sc_render(true); sc_keys(); return; }
        const char* age = fmt("%s %s  %us", blec_addr_type(v.addr), v.connectable ? "CONN" : "NCONN",
                              (unsigned)((now_ms() - v.first_ms) / 1000));
        BlSig g; g.i(1); g.addr(v.addr); g.rssi(v.rssi); g.i(v.connectable); g.s(v.name); g.i(sc.L.off);
        g.i(v.adv_len); g.add(v.adv, v.adv_len); g.i(v.rsp_len); g.add(v.rsp, v.rsp_len);
        if (!force && g.h == sc.sig) { ui_set_text(sc.l_age, age); return; }   // only the age counter moved
        sc.sig = g.h;
        lv_obj_clean(sc.body);
        ui_title_sub(fmt("%d dBm", v.rssi));
        ui_text(sc.body, 4, 4, bl_clip(bl_dev_label(v), 9), S22, P.ink);
        ui_text(sc.body, 4, 30, blec_addr_str(v.addr), S11, P.ink);
        sc.l_age = ui_text(sc.body, 4, 43, age, S11, P.soft);
        ui_dash(sc.body, 4, 59, SCR_W - 8);
        int off = sc.L.off;
        sc.L.clear();
        bl_decode_adv(v, sc.L);
        sc.L.off = off < sc.L.n ? off : 0;
        bl_lines_render(sc.body, 64, 9, sc.L);
        return;
    }
    sc.n = blec_snapshot(s, BLEC_MAX_DEVS);
    // keep the selected device selected across re-sorts
    if (sc.have_sel && sc.sel > 0) {
        for (int i = 0; i < sc.n; i++) if (!memcmp(s[i].addr.val, sc.sel_addr.val, 6)) { sc.sel = i + 1; break; }
    }
    int count = sc.n + 1;
    if (sc.sel >= count) sc.sel = count - 1;
    int vis = 7, di = sc.sel - 1 < 0 ? 0 : sc.sel - 1;
    bl_scroll(di, sc.n, vis, &sc.top);
    bool act = blec_scan_active_mode();
    const char* co_of[7] = {};
    BlSig g; g.i(0); g.i(sc.n); g.i(sc.sel); g.i(sc.top); g.i(act);
    for (int i = 0; i < vis && sc.top + i < sc.n; i++) {
        BleDev& v = s[sc.top + i];
        uint16_t c; int l; const uint8_t* mf = dev_manuf(v, &c, &l);
        co_of[i] = mf ? blec_company(c) : nullptr;
        g.addr(v.addr); g.rssi(v.rssi_avg); g.s(bl_dev_label(v)); g.s(co_of[i]); g.i(v.name[0] != 0); g.i(v.connectable);
    }
    if (!force && g.h == sc.sig) return;
    sc.sig = g.h;
    lv_obj_clean(sc.body);
    ui_title_sub(fmt("%d %s", sc.n, act ? "ACT" : "PAS"));
    // row 0: scan mode toggle (18px), then 7 device rows
    lv_obj_t* m = ui_rect(sc.body, 0, 0, SCR_W, 18, sc.sel == 0 ? P.orange : P.paper);
    if (sc.sel != 0) ui_hline(m, 0, 17, SCR_W, P.rule);
    ui_text(m, 4, 3, "SCAN MODE", S11, sc.sel == 0 ? P.onOrange : P.soft);
    ui_text_r(m, SCR_W - 4, 3, act ? "ACTIVE" : "PASSIVE", S11, sc.sel == 0 ? P.onOrange : P.ink);
    if (!sc.n) { ui_text(sc.body, 4, 30, "LISTENING...", S11, P.soft); return; }
    for (int i = 0; i < vis && sc.top + i < sc.n; i++) {
        BleDev& v = s[sc.top + i];
        bool sel = sc.sel == sc.top + i + 1;
        const char* co = co_of[i];
        bl_row(sc.body, 19 + i * 24, sel, bl_clip(bl_dev_label(v), 13), fmt("%d", v.rssi_avg),
               fmt("%s %s", blec_addr_short(v.addr), blec_addr_type(v.addr)),
               v.name[0] && co ? bl_clip(co, 6) : (v.connectable ? "CONN" : nullptr));
    }
}
static void sc_keys() {
    if (sc.detail) ui_keys("FIND", false, "MORE", false);
    else ui_keys(sc.sel == 0 ? "MODE" : "INFO", false, "NEXT", false);
}
static void sc_enter(lv_obj_t* root) {
    ui_title(root, 4, "SCANNER", "");
    sc.body = ui_body(root);
    sc.detail = false; sc.sel = 1; sc.top = 0; sc.have_sel = false; sc.scr.reset();
    sc.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(!cfg_get_int("ble_passive", 0), BLEC_DUTY_LIST);
    sc_render(); sc_keys();
}
static void sc_leave() { blec_release(BLEC_SCAN); }
static void sc_select(int d) {
    int count = sc.n + 1;
    sc.sel = (sc.sel + d + count) % count;
    BleDev* s = bl_snapbuf();
    sc.have_sel = sc.sel > 0 && sc.sel - 1 < sc.n;
    if (sc.have_sel) sc.sel_addr = s[sc.sel - 1].addr;
    sc_render(); sc_keys();
}
static bool sc_key(Key k) {
    if (sc.detail) {
        if (k == K_A_TAP) { BleDev v; if (blec_dev_get(&sc.sel_addr, &v)) ble_find_open(v.addr, bl_dev_label(v)); return true; }
        if (k == K_B_TAP) { bl_lines_page(sc.L, 9); sc_render(); return true; }
        if (k == K_B_HOLD) { sc.detail = false; sc_render(); sc_keys(); return true; }   // back to the list
        return false;
    }
    if (k == K_B_TAP) { sc_select(1); return true; }
    if (k == K_A_TAP) {
        if (sc.sel == 0) {
            bool act = !blec_scan_active_mode();
            cfg_set_int("ble_passive", act ? 0 : 1);
            blec_scan_start(act); sc_render();
        } else if (sc.have_sel) { sc.detail = true; sc.L.off = 0; sc_render(); sc_keys(); }
        return true;
    }
    return false;
}
static void sc_tick(uint32_t) {
    if (!sc.ok) return;
    int e = sc.scr.poll();
    if (e > 0) { blec_scan_stop(); return; }   // screen off: nothing to show, stop listening
    if (sc.scr.off) return;
    if (e < 0) { blec_scan_start(blec_scan_active_mode(), BLEC_DUTY_LIST); sc_render(true); return; }
    sc_render(false);
}
static const App APP_SCAN = {"ble.scan", "SCANNER", 4, sc_enter, sc_leave, sc_key, sc_tick, false, 1000};

// =====================================================================
// FINDER
// =====================================================================
static struct {
    lv_obj_t* body; bool ok, locked, muted, have_target, spk;
    ble_addr_t target; char label[24];
    int sel, top, n;
    float ema; int prev_ema; uint32_t last_beep, last_draw, last_seen_ms; int trend;
    lv_obj_t *l_rssi, *l_trend, *l_seen, *bar, *bar_fill;
    uint32_t sig;
} fd;
// The codec/amp is powered only while it can beep: locked and not muted. fd_beep checks fd.spk, so no tone
// call can reach an ended speaker.
static void fd_speaker(bool on) {
    if (on && !fd.spk) { M5.Speaker.begin(); M5.Speaker.setVolume(140); fd.spk = true; }
    else if (!on && fd.spk) { M5.Speaker.stop(); M5.Speaker.end(); fd.spk = false; }
}

void ble_find_open(const ble_addr_t& a, const char* label) {
    fd.target = a; fd.have_target = true;
    snprintf(fd.label, sizeof fd.label, "%s", label ? label : "DEVICE");
    nav_push(apps_find("ble.find"));
}
static void fd_keys() {
    if (fd.locked) ui_keys(fd.muted ? "SOUND" : "MUTE", false, "LIST", false);
    else ui_keys("LOCK", false, "NEXT", false);
}
static void fd_build_locked() {
    lv_obj_clean(fd.body);
    ui_title_sub(blec_addr_short(fd.target));
    ui_text(fd.body, 4, 6, bl_clip(fd.label, 18), S11, P.ink);
    ui_text(fd.body, 4, 19, fmt("%s %s", blec_addr_str(fd.target), ""), S11, P.soft);
    fd.l_rssi = ui_text(fd.body, 4, 40, "--", S44, P.ink);
    ui_text(fd.body, 4 + 4 * 28 - 20, 70, "dBm", S11, P.soft);
    fd.bar = ui_box(fd.body, 4, 96, SCR_W - 8, 11, P.ink);
    fd.bar_fill = ui_rect(fd.bar, 1, 1, 1, 9, P.orange);
    ui_text(fd.body, 4, 110, "FAR", S11, P.soft);
    ui_text_r(fd.body, SCR_W - 4, 110, "NEAR", S11, P.soft);
    ui_dash(fd.body, 4, 128, SCR_W - 8);
    fd.l_trend = ui_text(fd.body, 4, 136, "", S22, P.ink);
    fd.l_seen = ui_text(fd.body, 4, 164, "", S11, P.soft);
}
static void fd_update_locked() {
    BleDev v;
    bool seen = blec_dev_get(&fd.target, &v);
    uint32_t age = seen ? (now_ms() - v.last_ms) / 1000 : 999;
    if (seen && v.last_ms != fd.last_seen_ms) {
        fd.last_seen_ms = v.last_ms;
        fd.ema = fd.ema == 0 ? v.rssi : fd.ema * 0.7f + v.rssi * 0.3f;
    }
    if (!seen || age > 8) {
        ui_set_text(fd.l_rssi, "--");
        ui_set_text(fd.l_trend, "LOST");
        ui_set_text(fd.l_seen, seen ? fmt("LAST SEEN %us AGO", (unsigned)age) : "NOT SEEN YET");
        lv_obj_set_width(fd.bar_fill, 1);
        return;
    }
    int r = (int)lroundf(fd.ema);
    ui_set_textf(fd.l_rssi, "%d", r);
    int w = (r + 100) * (SCR_W - 10) / 70;
    if (w < 1) w = 1;
    if (w > SCR_W - 10) w = SCR_W - 10;
    lv_obj_set_width(fd.bar_fill, w);
    if (now_ms() - fd.last_draw > 1500) {   // trend over ~1.5 s windows
        int d = r - fd.prev_ema;
        fd.trend = d >= 2 ? 1 : d <= -2 ? -1 : 0;
        fd.prev_ema = r; fd.last_draw = now_ms();
        ui_set_text(fd.l_trend, fd.trend > 0 ? "HOTTER" : fd.trend < 0 ? "COLDER" : "STEADY");
    }
    ui_set_text(fd.l_seen, fmt("%s  %u PKT", age ? fmt("%us AGO", (unsigned)age) : "LIVE", (unsigned)v.pkts));
}
static void fd_beep() {
    if (!fd.locked || fd.muted || !fd.spk || fd.ema == 0) return;
    BleDev v;
    if (!blec_dev_get(&fd.target, &v) || now_ms() - v.last_ms > 8000) return;
    int r = (int)fd.ema;
    if (r < -100) r = -100;
    if (r > -30) r = -30;
    uint32_t itv = 1400 - (uint32_t)(r + 100) * 18;   // -100 -> 1400 ms, -30 -> 140 ms
    if (now_ms() - fd.last_beep < itv) return;
    fd.last_beep = now_ms();
    M5.Speaker.tone(1200 + (r + 100) * 20, 35);
}
static void fd_render_list(bool force = true) {
    BleDev* s = bl_snapbuf();
    fd.n = blec_snapshot(s, BLEC_MAX_DEVS);
    if (fd.n && fd.sel >= fd.n) fd.sel = fd.n - 1;
    int vis = 7;
    if (fd.n) bl_scroll(fd.sel, fd.n, vis, &fd.top);
    BlSig g; g.i(fd.ok); g.i(fd.n); g.i(fd.sel); g.i(fd.top);
    if (fd.ok) for (int i = 0; i < vis && fd.top + i < fd.n; i++) { BleDev& v = s[fd.top + i]; g.addr(v.addr); g.rssi(v.rssi_avg); g.s(bl_dev_label(v)); }
    if (!force && g.h == fd.sig) return;
    fd.sig = g.h;
    lv_obj_clean(fd.body);
    ui_title_sub(fmt("%d DEV", fd.n));
    if (!fd.ok) { bl_empty(fd.body, 30, "BLE FAIL", nullptr); return; }
    if (!fd.n) { bl_empty(fd.body, 30, "SCANNING", "PICK A DEVICE TO\nLOCK ON, STRONGEST\nFIRST"); return; }
    for (int i = 0; i < vis && fd.top + i < fd.n; i++) {
        BleDev& v = s[fd.top + i];
        bl_row(fd.body, i * 24, fd.sel == fd.top + i, bl_clip(bl_dev_label(v), 13), fmt("%d", v.rssi_avg),
               blec_addr_short(v.addr), blec_addr_type(v.addr));
    }
}
static void fd_lock() {
    fd.locked = true; fd.ema = 0; fd.prev_ema = -100; fd.last_draw = 0; fd.last_seen_ms = 0;
    fd_speaker(!fd.muted);
    if (fd.ok) blec_scan_start(false, BLEC_DUTY_FINDER);   // locked: only the target's RSSI matters, adverts suffice
    fd_build_locked(); fd_update_locked(); fd_keys();
}
static void fd_unlock() {
    fd.locked = false; fd.have_target = false;
    fd_speaker(false);
    if (fd.ok) blec_scan_start(true, BLEC_DUTY_FINDER);    // list: active, so names from scan responses label rows
    fd_render_list(); fd_keys();
}
static void fd_enter(lv_obj_t* root) {
    ui_title(root, 4, "FINDER", "");
    fd.body = ui_body(root);
    fd.locked = false; fd.sel = 0; fd.top = 0; fd.spk = false;
    fd.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(!fd.have_target, BLEC_DUTY_FINDER);
    if (fd.have_target) fd_lock();
    else { fd_render_list(); fd_keys(); }
}
static void fd_leave() {
    fd_speaker(false);
    fd.have_target = false;
    blec_release(BLEC_SCAN);
}
static bool fd_key(Key k) {
    if (fd.locked) {
        if (k == K_A_TAP) { fd.muted = !fd.muted; fd_speaker(!fd.muted); fd_keys(); return true; }
        if (k == K_B_TAP) { fd_unlock(); return true; }
        return false;
    }
    if (k == K_B_TAP) { if (fd.n) fd.sel = (fd.sel + 1) % fd.n; fd_render_list(); return true; }
    if (k == K_A_TAP && fd.n) {
        BleDev* s = bl_snapbuf();
        fd.target = s[fd.sel].addr; fd.have_target = true;
        snprintf(fd.label, sizeof fd.label, "%s", bl_dev_label(s[fd.sel]));
        fd_lock();
        return true;
    }
    return false;
}
static void fd_tick(uint32_t now) {
    static uint32_t last_ui;
    if (fd.locked) {
        fd_beep();
        if (now - last_ui >= 250) { last_ui = now; fd_update_locked(); }
    } else if (now - last_ui >= 1000) { last_ui = now; fd_render_list(false); }
}
static const App APP_FIND = {"ble.find", "FINDER", 4, fd_enter, fd_leave, fd_key, fd_tick, false, 40};

// =====================================================================
// BEACONS
// =====================================================================
enum BcType : uint8_t { BC_NONE, BC_IBEACON, BC_EDDY_UID, BC_EDDY_URL, BC_EDDY_TLM, BC_EDDY_EID, BC_ALT };
static const char* bc_name(int t) {
    static const char* n[] = {"", "IBEACON", "EDDY UID", "EDDY URL", "EDDY TLM", "EDDY EID", "ALTBEACON"};
    return n[t];
}
static int bc_classify(const BleDev& v, const uint8_t** pp, int* pl) {
    uint16_t c; int l; const uint8_t* m = dev_manuf(v, &c, &l);
    if (m && c == 0x004C && l >= 23 && m[0] == 0x02 && m[1] == 0x15) { *pp = m; *pl = l; return BC_IBEACON; }
    if (m && l >= 24 && m[0] == 0xBE && m[1] == 0xAC) { *pp = m; *pl = l; return BC_ALT; }
    const uint8_t* e = dev_svc_data16(v, 0xFEAA, &l);
    if (e && l >= 1) {
        *pp = e; *pl = l;
        switch (e[0]) {
            case 0x00: return l >= 18 ? BC_EDDY_UID : BC_NONE;
            case 0x10: return l >= 3 ? BC_EDDY_URL : BC_NONE;
            case 0x20: return l >= 14 ? BC_EDDY_TLM : BC_NONE;
            case 0x30: return l >= 10 ? BC_EDDY_EID : BC_NONE;
        }
    }
    return BC_NONE;
}
static void eddy_url(const uint8_t* e, int l, char* out, int max) {
    static const char* scheme[] = {"http://www.", "https://www.", "http://", "https://"};
    static const char* exp[] = {".com/", ".org/", ".edu/", ".net/", ".info/", ".biz/", ".gov/", ".com", ".org", ".edu", ".net", ".info", ".biz", ".gov"};
    int n = snprintf(out, max, "%s", e[2] < 4 ? scheme[e[2]] : "");
    for (int i = 3; i < l && n < max - 8; i++) {
        if (e[i] < 14) n += snprintf(out + n, max - n, "%s", exp[e[i]]);
        else if (e[i] >= 0x21 && e[i] < 0x7F) out[n++] = e[i];
    }
    out[n < max ? n : max - 1] = 0;
}
static float bc_dist(int tx, int rssi) { return powf(10.0f, (tx - rssi) / 20.0f); }   // path-loss exponent 2

static struct { lv_obj_t* body; bool ok, detail; int sel, top, n; ble_addr_t sel_addr; BlLines L; int idx[BLEC_MAX_DEVS]; uint32_t sig; BlScreen scr; } bc;

static void bc_detail_lines(const BleDev& v) {
    bc.L.clear();
    const uint8_t* p; int l; int t = bc_classify(v, &p, &l);
    char b[64];
    switch (t) {
        case BC_IBEACON: {
            snprintf(b, sizeof b, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                     p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15], p[16], p[17]);
            bc.L.add("~UUID"); bc.L.add(bl_clip(b, 18)); bc.L.add(b + 18);
            bc.L.kv("MAJOR", fmt("%u", (p[18] << 8) | p[19]));
            bc.L.kv("MINOR", fmt("%u", (p[20] << 8) | p[21]));
            bc.L.kv("TX @1M", fmt("%d dBm", (int8_t)p[22]));
            bc.L.kv("DIST", fmt("~%.1f M", bc_dist((int8_t)p[22], v.rssi_avg)));
            break;
        }
        case BC_ALT: {
            bc.L.add("~BEACON ID"); bc.L.hex(p + 2, 20);
            bc.L.kv("REF RSSI", fmt("%d dBm", (int8_t)p[22]));
            bc.L.kv("DIST", fmt("~%.1f M", bc_dist((int8_t)p[22], v.rssi_avg)));
            uint16_t c; dev_manuf(v, &c, &l);
            bc.L.kv("MAKER", fmt("%04X", c));
            break;
        }
        case BC_EDDY_UID:
            bc.L.add("~NAMESPACE"); bc.L.hex(p + 2, 10);
            bc.L.add("~INSTANCE"); bc.L.hex(p + 12, 6);
            bc.L.kv("TX @0M", fmt("%d dBm", (int8_t)p[1]));
            bc.L.kv("DIST", fmt("~%.1f M", bc_dist((int8_t)p[1] - 41, v.rssi_avg)));
            break;
        case BC_EDDY_URL: eddy_url(p, l, b, sizeof b); bc.L.add("~URL"); bc.L.wrap(b); bc.L.kv("TX @0M", fmt("%d dBm", (int8_t)p[1])); break;
        case BC_EDDY_TLM: {
            uint16_t mv = (p[2] << 8) | p[3]; int16_t tq = (int16_t)((p[4] << 8) | p[5]);
            uint32_t cnt = ((uint32_t)p[6] << 24) | (p[7] << 16) | (p[8] << 8) | p[9];
            uint32_t sec = (((uint32_t)p[10] << 24) | (p[11] << 16) | (p[12] << 8) | p[13]) / 10;
            bc.L.kv("BATTERY", mv ? fmt("%.2f V", mv / 1000.0f) : "--");
            bc.L.kv("TEMP", tq == (int16_t)0x8000 ? "--" : fmt("%.1f C", tq / 256.0f));
            bc.L.kv("ADV COUNT", fmt("%u", (unsigned)cnt));
            bc.L.kv("UPTIME", fmt("%uD %02uH", (unsigned)(sec / 86400), (unsigned)(sec / 3600 % 24)));
            break;
        }
        case BC_EDDY_EID: bc.L.add("~EPHEMERAL ID"); bc.L.hex(p + 2, 8); bc.L.kv("TX @0M", fmt("%d dBm", (int8_t)p[1])); break;
    }
    bc.L.kv("RSSI", fmt("%d dBm", v.rssi_avg));
    bc.L.add("~ADDRESS"); bc.L.add(blec_addr_str(v.addr));
}
static void bc_render(bool force = true) {
    if (!bc.ok) { if (force) { lv_obj_clean(bc.body); bl_empty(bc.body, 30, "BLE FAIL", nullptr); } return; }
    if (bc.detail) {
        BleDev v;
        if (!blec_dev_get(&bc.sel_addr, &v)) { bc.detail = false; bc_render(true); ui_keys("INFO", false, "NEXT", false); return; }
        BlSig g; g.i(1); g.addr(v.addr); g.rssi(v.rssi_avg); g.i(bc.L.off);
        g.i(v.adv_len); g.add(v.adv, v.adv_len); g.i(v.rsp_len); g.add(v.rsp, v.rsp_len);
        if (!force && g.h == bc.sig) return;
        bc.sig = g.h;
        lv_obj_clean(bc.body);
        const uint8_t* p; int l; int t = bc_classify(v, &p, &l);
        ui_stamp(bc.body, 4, 6, bc_name(t), P.ink);
        int off = bc.L.off; bc_detail_lines(v); bc.L.off = off < bc.L.n ? off : 0;
        bl_lines_render(bc.body, 24, 12, bc.L);
        return;
    }
    BleDev* s = bl_snapbuf();
    int n = blec_snapshot(s, BLEC_MAX_DEVS);
    bc.n = 0;
    for (int i = 0; i < n; i++) { const uint8_t* p; int l; if (bc_classify(s[i], &p, &l)) bc.idx[bc.n++] = i; }
    int vis = 7;
    int ty[7]; char bot[7][40];
    BlSig g; g.i(0); g.i(bc.n);
    if (bc.n) {
        for (int i = 0; i < bc.n; i++) if (!memcmp(s[bc.idx[i]].addr.val, bc.sel_addr.val, 6)) { bc.sel = i; break; }
        if (bc.sel >= bc.n) bc.sel = bc.n - 1;
        bl_scroll(bc.sel, bc.n, vis, &bc.top);
        bc.sel_addr = s[bc.idx[bc.sel]].addr;
        g.i(bc.sel); g.i(bc.top);
        for (int i = 0; i < vis && bc.top + i < bc.n; i++) {
            BleDev& v = s[bc.idx[bc.top + i]];
            const uint8_t* p; int l; int t = bc_classify(v, &p, &l);
            char* b = bot[i];
            switch (t) {
                case BC_IBEACON: snprintf(b, 40, "%u/%u ~%.0fM", (p[18] << 8) | p[19], (p[20] << 8) | p[21], bc_dist((int8_t)p[22], v.rssi_avg)); break;
                case BC_ALT: snprintf(b, 40, "%02X%02X%02X.. ~%.0fM", p[2], p[3], p[4], bc_dist((int8_t)p[22], v.rssi_avg)); break;
                case BC_EDDY_UID: snprintf(b, 40, "%02X%02X..%02X%02X%02X", p[2], p[3], p[15], p[16], p[17]); break;
                case BC_EDDY_URL: { char u[64]; eddy_url(p, l, u, sizeof u); const char* q = strstr(u, "://"); snprintf(b, 40, "%.39s", q ? q + 3 : u); break; }
                case BC_EDDY_TLM: snprintf(b, 40, "%.2fV %.0fC", ((p[2] << 8) | p[3]) / 1000.0f, (int16_t)((p[4] << 8) | p[5]) / 256.0f); break;
                default: snprintf(b, 40, "%s", blec_addr_short(v.addr)); break;
            }
            ty[i] = t;
            g.i(t); g.rssi(v.rssi_avg); g.s(b);
        }
    }
    if (!force && g.h == bc.sig) return;
    bc.sig = g.h;
    lv_obj_clean(bc.body);
    ui_title_sub(fmt("%d", bc.n));
    if (!bc.n) { bl_empty(bc.body, 30, "NONE", "IBEACON, EDDYSTONE\nUID/URL/TLM AND\nALTBEACON"); return; }
    for (int i = 0; i < vis && bc.top + i < bc.n; i++) {
        BleDev& v = s[bc.idx[bc.top + i]];
        bl_row(bc.body, i * 24, bc.sel == bc.top + i, bc_name(ty[i]), fmt("%d", v.rssi_avg), bl_clip(bot[i], 18), nullptr);
    }
}
static void bc_enter(lv_obj_t* root) {
    ui_title(root, 4, "BEACONS", "");
    bc.body = ui_body(root);
    bc.detail = false; bc.sel = 0; bc.top = 0; memset(&bc.sel_addr, 0, sizeof bc.sel_addr); bc.scr.reset();
    // passive: iBeacon / Eddystone / AltBeacon carry everything in the advert (non-connectable, no scan response)
    bc.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(false, BLEC_DUTY_LIST);
    bc_render(); ui_keys("INFO", false, "NEXT", false);
}
static void bc_leave() { blec_release(BLEC_SCAN); }
static bool bc_key(Key k) {
    if (bc.detail) {
        if (k == K_B_HOLD) { bc.detail = false; bc_render(); ui_keys("INFO", false, "NEXT", false); return true; }
        if (k == K_B_TAP) { bl_lines_page(bc.L, 12); bc_render(); return true; }
        if (k == K_A_TAP) {
            BleDev v; const uint8_t* p; int l;
            if (blec_dev_get(&bc.sel_addr, &v)) ble_find_open(v.addr, bc_name(bc_classify(v, &p, &l)));
            return true;
        }
        return false;
    }
    if ((k == K_B_TAP) && bc.n) { bc.sel = (bc.sel + 1) % bc.n; bc_render(); return true; }
    if (k == K_A_TAP && bc.n) { bc.detail = true; bc.L.off = 0; bc_render(); ui_keys("FIND", false, "MORE", false); return true; }
    return false;
}
static void bc_tick(uint32_t) {
    if (!bc.ok) return;
    int e = bc.scr.poll();
    if (e > 0) { blec_scan_stop(); return; }
    if (bc.scr.off) return;
    if (e < 0) { blec_scan_start(false, BLEC_DUTY_LIST); bc_render(true); return; }
    bc_render(false);
}
static const App APP_BEACONS = {"ble.beacons", "BEACONS", 4, bc_enter, bc_leave, bc_key, bc_tick, false, 1000};

// =====================================================================
// PAIR: numeric-comparison confirm screen (modal: both answers are holds, like the call screen)
// =====================================================================
static struct { lv_obj_t* body; lv_obj_t* l_left; bool answered; int conn; uint32_t key; } pr;
static void pr_enter(lv_obj_t* root) {
    ui_title(root, 4, "PAIR", "", true);
    pr.body = ui_body(root); pr.answered = false;
    uint32_t key = 0, since = 0; int conn = -1;
    blec_numcmp_pending(&conn, &key, &since);
    pr.conn = conn; pr.key = key;   // what the user is shown is what gets confirmed
    ui_stamp(pr.body, 4, 8, "CONFIRM CODE", P.ink);
    ui_text(pr.body, 4, 28, fmt("%03u %03u", (unsigned)(key / 1000), (unsigned)(key % 1000)), S22, P.ink);
    ui_text(pr.body, 4, 58, "SAME NUMBER ON\nTHE OTHER DEVICE?", S11, P.soft);
    pr.l_left = ui_text(pr.body, 4, 90, "", S11, P.soft);
    ui_dash(pr.body, 4, 110, SCR_W - 8);
    ui_text(pr.body, 4, 118, "HOLD A:", S11, P.soft); ui_text(pr.body, 4 + 8 * 7, 118, "CONFIRM", S11, P.ink);
    ui_text(pr.body, 4, 131, "HOLD B:", S11, P.soft); ui_text(pr.body, 4 + 8 * 7, 131, "REJECT", S11, P.ink);
    ui_keys("CONFIRM", true, "REJECT", true);
}
static void pr_leave() { if (!pr.answered) blec_numcmp_reply(pr.conn, pr.key, false); }
static bool pr_key(Key k) {
    if (k == K_A_HOLD) { pr.answered = true; blec_numcmp_reply(pr.conn, pr.key, true); nav_back(); return true; }
    if (k == K_B_HOLD) { pr.answered = true; blec_numcmp_reply(pr.conn, pr.key, false); nav_back(); return true; }
    return true;   // taps do nothing here
}
static void pr_tick(uint32_t now) {
    uint32_t since, key; int conn;
    if (!blec_numcmp_pending(&conn, &key, &since) || conn != pr.conn || key != pr.key) { pr.answered = true; nav_back(); return; }   // link dropped / replaced
    int left = 30 - (int)((now - since) / 1000);
    if (left <= 0) { pr.answered = true; blec_numcmp_reply(pr.conn, pr.key, false); nav_back(); return; }
    ui_set_textf(pr.l_left, "REJECTS IN %dS", left);
}
static const App APP_PAIR = {"ble.pair", "PAIR", 4, pr_enter, pr_leave, pr_key, pr_tick, true, 250};
static void pr_show(void*) {
    power_activity();
    if (nav_current() != &APP_PAIR) nav_push(&APP_PAIR);
}
static void pr_numcmp_cb(uint32_t) { ui_post(pr_show, nullptr); }   // NimBLE task -> UI thread

// =====================================================================
// Module info + CLI
// =====================================================================
static const char* ble_info() {
    if (g_radio != R_BLE) return "--";
    static char b[12];
    int n = blec_dev_count();
    if (!(blec_owners() & BLEC_SCAN)) return "ON";
    snprintf(b, sizeof b, "%d", n > 999 ? 999 : n);
    return b;
}

static void c_dump(int argc, char** argv) {
    BleDev* s = bl_snapbuf();
    int n = blec_snapshot(s, BLEC_MAX_DEVS);
    printf("pair_window=%ds\n", blec_pair_left_s());
    printf("ble radio=%s owners=%02X scanning=%d mode=%s devs=%d links=%d enc=%d hid=%d adv=%d bonds=%d clock=%u\n",
           g_radio == R_BLE ? "on" : "off", blec_owners(), blec_scanning(), blec_scan_active_mode() ? "active" : "passive", n,
           blec_periph_links(), blec_periph_encrypted(), blec_hid_ready(), blec_periph_advertising(), blec_bond_count(),
           (unsigned)blec_clock_s());
    int lim = argc > 1 ? atoi(argv[1]) : 40;
    for (int i = 0; i < n && i < lim; i++) {
        BleDev& v = s[i];
        printf("%s %s rssi=%d avg=%d pkts=%u age=%us %s label=\"%s\" adv=", blec_addr_str(v.addr), blec_addr_type(v.addr), v.rssi,
               v.rssi_avg, (unsigned)v.pkts, (unsigned)((now_ms() - v.last_ms) / 1000), v.connectable ? "conn" : "nconn", bl_dev_label(v));
        for (int j = 0; j < v.adv_len; j++) printf("%02X", v.adv[j]);
        if (v.rsp_len) { printf(" rsp="); for (int j = 0; j < v.rsp_len; j++) printf("%02X", v.rsp[j]); }
        printf("\n");
    }
}
// ble.inject <AA:BB:CC:DD:EE:FF[/p]> <rssi> <hexadv> [rsp|nconn]
static void c_inject(int argc, char** argv) {
    if (argc < 4) { printf("usage: ble.inject <addr[/p]> <rssi> <hex adv data> [rsp|nconn]\n"); return; }
    ble_addr_t a; if (!blec_parse_addr(argv[1], &a)) { printf("ERR addr\n"); return; }
    uint8_t d[31]; int n = blec_hex(argv[3], d, 31);
    uint8_t ev = BLE_HCI_ADV_RPT_EVTYPE_ADV_IND;
    if (argc > 4 && !strcmp(argv[4], "rsp")) ev = BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP;
    if (argc > 4 && !strcmp(argv[4], "nconn")) ev = BLE_HCI_ADV_RPT_EVTYPE_NONCONN_IND;
    blec_inject(&a, (int8_t)atoi(argv[2]), ev, d, (uint8_t)n);
    printf("injected %d bytes from %s\n", n, blec_addr_str(a));
}
// ble.skew <minutes>: advance the BLE test clock (tracker buckets / follow timing)
static void c_skew(int argc, char** argv) {
    if (argc > 1) blec_clock_skew(atoi(argv[1]) * 60);
    printf("clock=%u (%s)\n", (unsigned)blec_clock_s(), blec_clock_hhmm(blec_clock_s()));
}
static void c_forget(int, char**) {
    if (!blec_ready()) { printf("ERR ble off (open notify/media or ble.scan first)\n"); return; }
    blec_unpair_all(); printf("bonds cleared, bonds=%d\n", blec_bond_count());
}
static void c_ble(int argc, char** argv) {
    if (argc < 2) { printf("usage: ble scan active|passive | ble clear | ble pair [s] | ble press play|next|prev|up|down|mute\n"); return; }
    if (!strcmp(argv[1], "scan") && argc > 2) { bool act = strcmp(argv[2], "passive") != 0; cfg_set_int("ble_passive", act ? 0 : 1); if (blec_scanning()) blec_scan_start(act, blec_scan_duty()); printf("mode=%s\n", act ? "active" : "passive"); }
    else if (!strcmp(argv[1], "clear")) { blec_devs_clear(); printf("cleared\n"); }
    else if (!strcmp(argv[1], "pair")) { blec_pair_open(argc > 2 ? atoi(argv[2]) : 60); printf("pairing window %ds (ready=%d)\n", blec_pair_left_s(), blec_ready()); }
    else if (!strcmp(argv[1], "press") && argc > 2) {
        const char* n[] = {"play", "next", "prev", "up", "down", "mute"};
        for (int i = 0; i < 6; i++) if (!strcmp(argv[2], n[i])) { printf("sent=%d\n", blec_hid_press(1 << i)); return; }
        printf("ERR key\n");
    } else printf("ERR\n");
}

void ble_apps_register() {
    modules_add_child(4, &APP_SCAN);
    ble_trackers_register();
    modules_add_child(4, &APP_FIND);
    ble_gatt_register();
    modules_add_child(4, &APP_BEACONS);
    ble_detect_register();   // SPAM WATCH, FLIPPER, SKIMMER
    ble_media_register();
    ble_rid_register();
    apps_register(&APP_PAIR);   // pushed by the stack, not listed in the module
    g_blec_numcmp_ui = pr_numcmp_cb;
    modules_set_info(4, ble_info);
    cli_register("ble.dump", c_dump, "ble.dump [n]: BLE state + device table");
    cli_register("ble.inject", c_inject, "ble.inject <addr[/p]> <rssi> <hexadv> [rsp|nconn]");
    cli_register("ble.skew", c_skew, "ble.skew <min>: advance BLE test clock");
    cli_register("ble", c_ble, "ble scan active|passive|clear|pair [s]|press <key>");
    cli_register("ble.forget", c_forget, "ble.forget: delete all BLE bonds");
}
