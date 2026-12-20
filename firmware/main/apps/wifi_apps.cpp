// Module 03 WIFI: registration + SCAN, AP INFO, HUNTER, CHANNELS, EVIL TWIN.
// 2.4 GHz only; everything here is passive or a normal STA scan. No transmit attacks.
#include "wifi_core.h"
#include <M5Unified.h>
#include "cli.h"
#include <string.h>
#include <stdio.h>

// =====================================================================
// SCAN
// =====================================================================
static lv_obj_t *sc_body, *sc_list;
static int sc_sel = 0, sc_top = 0;
static uint8_t sc_sel_bssid[6];
static uint32_t sc_seen_seq = 0, sc_last_scan = 0;
static WfAp sc_info_ap;
static int sc_info_idx = 0;
#define SC_ROWS 6

static void sc_draw_row(lv_obj_t* p, int y, const WfAp& a, bool sel) {
    lv_obj_t* r = ui_rect(p, 0, y, SCR_W, 24, sel ? P.orange : P.paper);
    if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
    lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
    ui_text(r, 4, 2, wf_clip(a.ssid, a.twin ? 12 : 18), S11, ink);
    if (a.twin) ui_stamp(r, SCR_W - 4, 2, "TWIN", sel ? P.onOrange : P.redtext, true);
    ui_text(r, 4, 13, fmt("CH%02d", a.ch), S11, soft);
    wf_bars(r, 38, 15, wf_level(a.rssi), soft);
    if (a.auth == WIFI_AUTH_OPEN) ui_text(r, 55, 13, "OPEN", S11, soft);
    else ui_icon(r, 55, 15, IC_LOCK, soft);
}
static void sc_render() {
    if (!sc_body) return;
    lv_obj_clean(sc_body);
    int hist[13] = {0};
    wf_lock();
    int n = g_naps;
    for (int i = 0; i < n; i++) if (g_aps[i].ch >= 1 && g_aps[i].ch <= 13) hist[g_aps[i].ch - 1]++;
    // keep the selection on the same BSSID across rescans
    int found = -1;
    for (int i = 0; i < n; i++) if (!memcmp(g_aps[i].bssid, sc_sel_bssid, 6)) { found = i; break; }
    if (found >= 0) sc_sel = found;
    if (sc_sel >= n) sc_sel = n ? n - 1 : 0;
    if (n) memcpy(sc_sel_bssid, g_aps[sc_sel].bssid, 6);
    if (sc_sel < sc_top) sc_top = sc_sel;
    if (sc_sel >= sc_top + SC_ROWS) sc_top = sc_sel - SC_ROWS + 1;
    int live = n ? g_aps[sc_sel].ch : 0;
    wf_hist(sc_body, 0, hist, live, 3);
    sc_list = ui_rect(sc_body, 0, 27, SCR_W, SC_ROWS * 24, P.paper);
    for (int i = 0; i < SC_ROWS && sc_top + i < n; i++) sc_draw_row(sc_list, i * 24, g_aps[sc_top + i], sc_top + i == sc_sel);
    if (n > SC_ROWS) {
        int h = SC_ROWS * 24, th = h * SC_ROWS / n; if (th < 6) th = 6;
        ui_rect(sc_list, SCR_W - 2, (h - th) * sc_top / (n - SC_ROWS), 2, th, P.ink);
    }
    wf_unlock();
    if (!n) ui_text(sc_body, 4, 34, g_scan_seq ? "NO NETWORKS" : "SCANNING...", S11, P.soft);
    ui_title_sub(fmt("%d AP", n));
}
static void sc_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "WIFI", fmt("%d AP", g_naps));
    sc_body = ui_body(root);
    ui_keys("INFO", false, "NEXT", false);
    if (!wf_up()) { ui_text(sc_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    sc_seen_seq = g_scan_seq;
    sc_render();
    wf_scan_async();
    sc_last_scan = now_ms();
}
static void sc_leave() { wf_leave(); sc_body = sc_list = nullptr; }
static void sc_tick(uint32_t now) {
    if (g_scan_seq != sc_seen_seq) { sc_seen_seq = g_scan_seq; sc_render(); sc_last_scan = now; }
    if (wf_rescan_due(now, sc_last_scan, 5000)) { wf_scan_async(); sc_last_scan = now; }
}
static void sc_move(int d) {
    if (!g_naps) return;
    sc_sel = (sc_sel + d + g_naps) % g_naps;
    memcpy(sc_sel_bssid, g_aps[sc_sel].bssid, 6);
    sc_render();
}
extern const App WF_SCAN_INFO;
static bool sc_key(Key k) {
    if (k == K_B_TAP) { sc_move(1); return true; }
    if (k == K_A_TAP && g_naps) {
        sc_info_idx = sc_sel; sc_info_ap = g_aps[sc_sel];
        wf_push(&WF_SCAN_INFO);
        return true;
    }
    return false;
}
static const App WF_SCAN = {"wifi.scan", "WIFI SCAN", WF_MOD, sc_enter, sc_leave, sc_key, sc_tick, false, 250};

// ---------- AP INFO (pushed from SCAN; hold B returns) ----------
static void si_render(lv_obj_t* root) {
    const WfAp& a = sc_info_ap;
    ui_title(root, WF_MOD, "AP INFO", fmt("%d/%d", sc_info_idx + 1, g_naps));
    lv_obj_t* b = ui_body(root);
    int y = 5;
    const char* s = wf_clip(a.ssid, 32);
    ui_text(b, 4, y, wf_clip(s, 18), S11, P.ink);
    if (strlen(s) > 18) { y += 13; ui_text(b, 4, y, s + 18, S11, P.ink); }
    y += 18;
    ui_text(b, 4, y, "BSSID", S11, P.soft); y += 13;
    ui_text(b, 4, y, wf_mac(a.bssid), S11, P.ink); y += 17;
    const char* v = wf_vendor(a.bssid);
    char phy[16] = "";
    if (a.phy & 1) strcat(phy, "B");
    if (a.phy & 2) strcat(phy, phy[0] ? "/G" : "G");
    if (a.phy & 4) strcat(phy, phy[0] ? "/N" : "N");
    if (a.phy & 8) strcat(phy, phy[0] ? "/AX" : "AX");
    const char* rows[][2] = {
        {"VENDOR", v ? v : "UNKNOWN"}, {"AUTH", wf_auth(a.auth)}, {"RSSI", fmt("%d dBm", a.rssi)},
        {"CHANNEL", fmt("%d", a.ch)}, {"WPS", a.wps ? "YES" : "NO"}, {"PHY", phy[0] ? phy : "-"},
    };
    for (auto& r : rows) {
        ui_text(b, 4, y, r[0], S11, P.soft);
        ui_text_r(b, SCR_W - 4, y, r[1], S11, P.ink);
        y += 15;
    }
    ui_dash(b, 4, y + 1, SCR_W - 8);
    y += 7;
    if (a.twin) {
        ui_stamp(b, 4, y, "TWIN", P.redtext);
        ui_text(b, 42, y, "SSID CLASH", S11, P.redtext);
    } else {
        ui_text(b, 4, y, a.ssid[0] ? "NO TWIN SEEN" : "HIDDEN SSID", S11, P.soft);
    }
}
static void si_enter(lv_obj_t* root) { si_render(root); ui_keys("HUNT", false, "NEXT", false); }
static bool si_key(Key k) {
    if (k == K_B_TAP && g_naps) {
        int d = 1;
        sc_info_idx = (sc_info_idx + d + g_naps) % g_naps;
        sc_info_ap = g_aps[sc_info_idx];
        sc_sel = sc_info_idx; memcpy(sc_sel_bssid, sc_info_ap.bssid, 6);
        ui_clear_app();
        si_enter(ui_app_root());
        return true;
    }
    if (k == K_A_TAP) {
        memcpy(g_hunt_bssid, sc_info_ap.bssid, 6);
        g_hunt_preset = true;
        wf_push(&WF_HUNT);
        return true;
    }
    return false;
}
// Sub-screen: the radio belongs to the parent, so leave() does not touch it.
const App WF_SCAN_INFO = {"wifi.scan.info", "AP INFO", WF_MOD, si_enter, nullptr, si_key, nullptr, false, 0};

// =====================================================================
// HUNTER
// =====================================================================
uint8_t g_hunt_bssid[6];
bool g_hunt_preset = false;
static bool hu_locked = false, hu_mute = false;
static WfAp hu_ap;
static volatile int hu_rssi = 0, hu_ch = 0;
static volatile uint32_t hu_samples = 0;
static uint32_t hu_seen_samples = 0, hu_last_beep = 0, hu_last_seen = 0, hu_seen_seq = 0;
static int8_t hu_hist[42];
static bool hu_was_live = true;
static int hu_hn = 0, hu_peak = -127;
static lv_obj_t *hu_body, *hu_num, *hu_peak_l, *hu_hist_c, *hu_state;
static lv_obj_t* hu_bar[42];   // created once per lock screen, moved/resized/recoloured in place
static Menu hu_menu;
static char hu_lbl[48][20], hu_val[48][6];
static uint8_t hu_pick_bssid[48][6];

static void hu_job(uint32_t gen, void*) {
    uint8_t bssid[6]; memcpy(bssid, hu_ap.bssid, 6);
    int ch = hu_ap.ch, miss = 0;
    while (wf_alive(gen)) {
        uint8_t got = ch;
        int r = wf_scan_bssid(bssid, miss >= 3 ? 0 : ch, &got);
        if (!wf_alive(gen)) break;
        if (r) { miss = 0; ch = got; } else miss++;
        hu_rssi = r; hu_ch = ch; hu_samples = hu_samples + 1;
        if (!wf_sleep(gen, 200)) break;   // ~4 directed scans/s instead of ~15 at full TX power
    }
}
static void hu_draw_hist() {
    if (!hu_hist_c) return;
    // slot s sits at a fixed x; the newest sample is always the rightmost slot
    for (int s = 0; s < 42; s++) {
        lv_obj_t* b = hu_bar[s];
        if (!b) continue;
        int i = s - (42 - hu_hn);
        if (i < 0) { lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN); continue; }
        int r = hu_hist[i];
        int y, h; lv_color_t c;
        if (!r) { y = 45; h = 1; c = P.soft; }
        else { h = (r + 95) * 46 / 65; if (h < 2) h = 2; if (h > 46) h = 46; y = 46 - h; c = i == hu_hn - 1 ? P.orange : P.ink; }
        lv_obj_set_y(b, y);
        lv_obj_set_height(b, h);
        lv_obj_set_style_bg_color(b, c, 0);
        lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
    }
}
static void hu_render_lock() {
    lv_obj_clean(hu_body);
    ui_text(hu_body, 4, 5, wf_clip(hu_ap.ssid, 18), S11, P.ink);
    ui_text(hu_body, 4, 18, fmt("CH%02d  %s", hu_ch ? hu_ch : hu_ap.ch, wf_mac_tail(hu_ap.bssid)), S11, P.soft);
    hu_num = ui_text(hu_body, 4, 36, "--", S44, P.ink);
    ui_text(hu_body, 96, 64, "dBm", S11, P.soft);
    ui_text(hu_body, 4, 88, "PEAK", S11, P.soft);
    hu_peak_l = ui_text_r(hu_body, SCR_W - 4, 88, "--", S11, P.ink);
    hu_hist_c = ui_rect(hu_body, 4, 106, 127, 47, P.paper);
    for (int s = 0; s < 42; s++) {
        hu_bar[s] = ui_rect(hu_hist_c, 126 - (41 - s) * 3 - 2, 45, 2, 1, P.soft);
        lv_obj_add_flag(hu_bar[s], LV_OBJ_FLAG_HIDDEN);
    }
    ui_hline(hu_body, 4, 153, 127, P.ink);
    hu_state = ui_stamp(hu_body, 4, 162, "LIVE", P.ink);
    hu_was_live = true;
    ui_text_r(hu_body, SCR_W - 4, 162, hu_mute ? "MUTED" : "SOUND", S11, P.soft);
    hu_draw_hist();
    ui_keys("PICK", false, hu_mute ? "SOUND" : "MUTE", false);
}
static void hu_lock(const uint8_t* bssid) {
    memset(&hu_ap, 0, sizeof hu_ap);
    memcpy(hu_ap.bssid, bssid, 6);
    wf_lock();
    for (int i = 0; i < g_naps; i++) if (!memcmp(g_aps[i].bssid, bssid, 6)) { hu_ap = g_aps[i]; break; }
    wf_unlock();
    wf_stop_activity();
    hu_locked = true; hu_hn = 0; hu_peak = -127; hu_rssi = 0; hu_ch = hu_ap.ch;
    hu_seen_samples = hu_samples; hu_last_seen = 0;
    if (!hu_mute) { M5.Speaker.begin(); M5.Speaker.setVolume(cfg_get_int("hunt_vol", 96)); }
    hu_render_lock();
    wf_run(hu_job, nullptr, "wf_hunt", 4096);
    printf("#EVT wifi.hunt lock %s ch=%d\n", wf_mac(hu_ap.bssid), hu_ap.ch);
}
static void hu_render_pick() {
    lv_obj_clean(hu_body);
    hu_num = hu_peak_l = hu_hist_c = hu_state = nullptr;
    memset(hu_bar, 0, sizeof hu_bar);
    int keep = hu_menu.sel;
    hu_menu = Menu();
    menu_build(hu_menu, hu_body, 0, 190, 19);
    wf_lock();
    int n = g_naps > 48 ? 48 : g_naps;
    for (int i = 0; i < n; i++) {
        snprintf(hu_lbl[i], sizeof hu_lbl[i], "%s", wf_clip(g_aps[i].ssid, 13));
        snprintf(hu_val[i], sizeof hu_val[i], "%d", g_aps[i].rssi);
        memcpy(hu_pick_bssid[i], g_aps[i].bssid, 6);
        menu_set(hu_menu, i, hu_lbl[i], hu_val[i]);
    }
    wf_unlock();
    hu_menu.sel = keep < n ? keep : 0;
    if (n) menu_render(hu_menu);
    else ui_text(hu_body, 4, 8, "SCANNING...", S11, P.soft);
    ui_title_sub(fmt("%d AP", n));
    ui_keys("LOCK", false, "NEXT", false);
}
static void hu_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "HUNTER", "");
    hu_body = ui_body(root);
    if (!wf_up()) { ui_text(hu_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    if (g_hunt_preset) { g_hunt_preset = false; hu_lock(g_hunt_bssid); return; }
    hu_locked = false;
    hu_seen_seq = g_scan_seq;
    hu_render_pick();
    wf_scan_async();
}
static void hu_leave() {
    M5.Speaker.end();
    hu_locked = false;
    wf_leave();
    hu_body = hu_num = hu_peak_l = hu_hist_c = hu_state = nullptr;
    memset(hu_bar, 0, sizeof hu_bar);
}
static void hu_tick(uint32_t now) {
    if (!hu_body) return;
    if (!hu_locked) {
        if (g_scan_seq != hu_seen_seq) { hu_seen_seq = g_scan_seq; hu_render_pick(); }
        static uint32_t last = 0;
        if (wf_rescan_due(now, last, 6000)) { last = now; wf_scan_async(); }
        return;
    }
    if (hu_samples != hu_seen_samples) {
        hu_seen_samples = hu_samples;
        int r = hu_rssi;
        if (hu_hn == 42) { memmove(hu_hist, hu_hist + 1, 41); hu_hn = 41; }
        hu_hist[hu_hn++] = (int8_t)r;
        if (r) { hu_last_seen = now; if (r > hu_peak) hu_peak = r; }
        ui_set_text(hu_num, r ? fmt("%d", r) : "--");
        if (hu_peak > -127) ui_set_textf(hu_peak_l, "%d dBm", hu_peak);
        ui_title_sub(fmt("CH%02d", hu_ch));
        hu_draw_hist();
        bool live = hu_last_seen && now - hu_last_seen < 3000;
        if (live != hu_was_live) {
            hu_was_live = live;
            lv_obj_t* p = lv_obj_get_parent(hu_state);
            lv_obj_delete(hu_state);
            hu_state = ui_stamp(p, 4, 162, live ? "LIVE" : "LOST", P.ink);
        }
    }
    int r = hu_rssi;
    if (!hu_mute && r && now - hu_last_seen < 2000) {
        int t = 1200 - (r + 90) * 1130 / 55; if (t < 70) t = 70; if (t > 1200) t = 1200;
        if (now - hu_last_beep >= (uint32_t)t) {
            hu_last_beep = now;
            int f = 1500 + (r + 90) * 30; if (f < 1200) f = 1200; if (f > 3600) f = 3600;
            M5.Speaker.tone(f, 12);
        }
    }
}
static bool hu_key(Key k) {
    if (!hu_body) return false;
    if (!hu_locked) {
        if (k == K_B_TAP) { menu_next(hu_menu); return true; }
        if (k == K_A_TAP && hu_menu.count) { hu_lock(hu_pick_bssid[hu_menu.sel]); return true; }
        return false;
    }
    if (k == K_A_TAP) {
        wf_stop_activity();
        M5.Speaker.end();
        hu_locked = false; hu_seen_seq = g_scan_seq;
        hu_render_pick();
        wf_scan_async();
        return true;
    }
    if (k == K_B_TAP) {
        hu_mute = !hu_mute;
        if (hu_mute) M5.Speaker.end();
        else { M5.Speaker.begin(); M5.Speaker.setVolume(cfg_get_int("hunt_vol", 96)); }
        hu_render_lock();
        return true;
    }
    return false;
}
const App WF_HUNT = {"wifi.hunt", "HUNTER", WF_MOD, hu_enter, hu_leave, hu_key, hu_tick, false, 20};

// =====================================================================
// CHANNELS
// =====================================================================
static lv_obj_t* ch_body;
static uint32_t ch_seen = 0, ch_last = 0;
static int ch_cnt[13], ch_max[13], ch_score[3], ch_best = 0;
static const int CH_NONOV[3] = {1, 6, 11};

static void ch_compute() {
    for (int i = 0; i < 13; i++) { ch_cnt[i] = 0; ch_max[i] = -127; }
    for (int k = 0; k < 3; k++) ch_score[k] = 0;
    wf_lock();
    for (int i = 0; i < g_naps; i++) {
        const WfAp& a = g_aps[i];
        if (a.ch < 1 || a.ch > 13) continue;
        ch_cnt[a.ch - 1]++;
        if (a.rssi > ch_max[a.ch - 1]) ch_max[a.ch - 1] = a.rssi;
        int w = a.rssi + 100; if (w < 1) w = 1;
        for (int k = 0; k < 3; k++) {
            int d = a.ch > CH_NONOV[k] ? a.ch - CH_NONOV[k] : CH_NONOV[k] - a.ch;
            if (d < 5) ch_score[k] += w * (5 - d) / 5;   // 20 MHz channels overlap within 4 channels
        }
    }
    wf_unlock();
    int b = 0;
    for (int k = 1; k < 3; k++) if (ch_score[k] < ch_score[b]) b = k;
    ch_best = CH_NONOV[b];
}
static void ch_render() {
    if (!ch_body) return;
    ch_compute();
    lv_obj_clean(ch_body);
    wf_hist(ch_body, 0, ch_cnt, g_scan_seq ? ch_best : 0, 3);
    ui_text(ch_body, 4, 31, "BEST OF 1/6/11", S11, P.soft);
    ui_text(ch_body, 4, 45, g_scan_seq ? fmt("CH %02d", ch_best) : "CH --", S22, P.ink);
    ui_text(ch_body, 4, 71, wf_clip(fmt("LOAD %d/%d/%d", ch_score[0] / 10, ch_score[1] / 10, ch_score[2] / 10), 18), S11, P.soft);
    ui_dash(ch_body, 4, 87, SCR_W - 8);
    ui_text(ch_body, 4, 92, "CH  N MAX", S11, P.soft);
    ui_text(ch_body, 71, 92, "CH  N MAX", S11, P.soft);
    for (int i = 0; i < 13; i++) {
        int col = i < 7 ? 0 : 1, row = i < 7 ? i : i - 7;
        const char* t = ch_cnt[i] ? fmt("%02d%3d%4d", i + 1, ch_cnt[i], ch_max[i]) : fmt("%02d  0   -", i + 1);
        ui_text(ch_body, 4 + col * 67, 106 + row * 12, t, S11, ch_cnt[i] ? P.ink : P.soft);
    }
    ui_title_sub(fmt("%d AP", g_naps));
}
static void ch_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "CHANNELS", fmt("%d AP", g_naps));
    ch_body = ui_body(root);
    ui_keys("RESCAN", false, "", false);
    if (!wf_up()) { ui_text(ch_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    ch_seen = g_scan_seq;
    ch_render();
    wf_scan_async(); ch_last = now_ms();
}
static void ch_leave() { wf_leave(); ch_body = nullptr; }
static void ch_tick(uint32_t now) {
    if (g_scan_seq != ch_seen) { ch_seen = g_scan_seq; ch_render(); ch_last = now; }
    if (wf_rescan_due(now, ch_last, 6000)) { wf_scan_async(); ch_last = now; }
}
static bool ch_key(Key k) {
    if (k == K_A_TAP) { wf_scan_async(); ui_title_sub("SCAN"); return true; }
    return false;
}
static const App WF_CHAN = {"wifi.chan", "CHANNELS", WF_MOD, ch_enter, ch_leave, ch_key, ch_tick, false, 250};

// =====================================================================
// EVIL TWIN
// =====================================================================
struct TwGroup { char ssid[33]; int n; bool twin, auth_diff, oui_diff; int idx[8]; };
static TwGroup tw_g[16];
static int tw_n = 0, tw_sel = 0, tw_top = 0;
static lv_obj_t* tw_body;
static uint32_t tw_seen = 0, tw_last = 0;

static void tw_compute() {
    tw_n = 0;
    wf_lock();
    for (int i = 0; i < g_naps && tw_n < 16; i++) {
        if (!g_aps[i].ssid[0]) continue;
        bool seen = false;
        for (int g = 0; g < tw_n; g++) if (!strcmp(tw_g[g].ssid, g_aps[i].ssid)) { seen = true; break; }
        if (seen) continue;
        TwGroup t = {};
        strcpy(t.ssid, g_aps[i].ssid);
        for (int j = i; j < g_naps; j++) {
            if (strcmp(g_aps[j].ssid, t.ssid)) continue;
            if (t.n < 8) t.idx[t.n] = j;
            t.n++;
            if (g_aps[j].twin) t.twin = true;
            if (g_aps[j].auth != g_aps[i].auth) t.auth_diff = true;
            const char* a = wf_vendor(g_aps[i].bssid); const char* b = wf_vendor(g_aps[j].bssid);
            if ((a && b && strcmp(a, b)) || (!a) != (!b)) t.oui_diff = true;
        }
        if (t.n >= 2) tw_g[tw_n++] = t;
    }
    wf_unlock();
    // flagged groups first
    for (int i = 1; i < tw_n; i++) { TwGroup k = tw_g[i]; int j = i - 1; while (j >= 0 && !tw_g[j].twin && k.twin) { tw_g[j + 1] = tw_g[j]; j--; } tw_g[j + 1] = k; }
    if (tw_sel >= tw_n) tw_sel = tw_n ? tw_n - 1 : 0;
}
static void tw_render() {
    if (!tw_body) return;
    tw_compute();
    lv_obj_clean(tw_body);
    int flagged = 0;
    for (int i = 0; i < tw_n; i++) flagged += tw_g[i].twin;
    ui_title_sub(fmt("%d/%d", flagged, tw_n));
    if (!tw_n) {
        ui_text(tw_body, 4, 8, g_scan_seq ? "NO SHARED SSIDS" : "SCANNING...", S11, P.soft);
        ui_text(tw_body, 4, 24, "SSIDS SEEN ON 2+", S11, P.soft);
        ui_text(tw_body, 4, 37, "BSSIDS LIST HERE", S11, P.soft);
        return;
    }
    if (tw_sel < tw_top) tw_top = tw_sel;
    if (tw_sel >= tw_top + 7) tw_top = tw_sel - 6;
    for (int i = 0; i < 7 && tw_top + i < tw_n; i++) {
        const TwGroup& t = tw_g[tw_top + i];
        bool sel = tw_top + i == tw_sel;
        lv_obj_t* r = ui_rect(tw_body, 0, i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        ui_text(r, 4, 2, wf_clip(t.ssid, t.twin ? 12 : 18), S11, ink);
        if (t.twin) ui_stamp(r, SCR_W - 4, 2, "TWIN", sel ? P.onOrange : P.redtext, true);
        char d[24];
        snprintf(d, sizeof d, "%d BSSID%s%s", t.n, t.auth_diff ? " AUTH" : "", t.oui_diff ? " OUI" : "");
        ui_text(r, 4, 13, d, S11, soft);
    }
}
static void tw_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "EVIL TWIN", "");
    tw_body = ui_body(root);
    ui_keys("INFO", false, "NEXT", false);
    if (!wf_up()) { ui_text(tw_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    tw_seen = g_scan_seq;
    tw_render();
    wf_scan_async(); tw_last = now_ms();
}
static void tw_leave() { wf_leave(); tw_body = nullptr; }
static void tw_tick(uint32_t now) {
    if (g_scan_seq != tw_seen) { tw_seen = g_scan_seq; tw_render(); tw_last = now; }
    if (wf_rescan_due(now, tw_last, 5000)) { wf_scan_async(); tw_last = now; }
}
// detail: one group, every BSSID with its differences
static TwGroup tw_detail;
static WfAp tw_detail_ap[8];
static void td_enter(lv_obj_t* root) {
    const TwGroup& t = tw_detail;
    ui_title(root, WF_MOD, "TWIN INFO", fmt("%d AP", t.n));
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 4, wf_clip(t.ssid, 18), S11, P.ink);
    int y = 20;
    int n = t.n > 8 ? 8 : t.n;
    for (int i = 0; i < n && y < 170; i++) {
        const WfAp& a = tw_detail_ap[i];
        ui_hline(b, 4, y, SCR_W - 8, P.rule);
        ui_text(b, 4, y + 3, wf_mac_tail(a.bssid), S11, a.twin ? P.redtext : P.ink);
        ui_text_r(b, SCR_W - 4, y + 3, fmt("%d", a.rssi), S11, P.ink);
        const char* v = wf_vendor(a.bssid);
        ui_text(b, 4, y + 16, wf_clip(fmt("%s CH%02d %s", wf_auth(a.auth), a.ch, v ? v : "?"), 18), S11, P.soft);
        y += 30;
    }
    if (t.n > 8) ui_text(b, 4, y + 2, fmt("+%d MORE", t.n - 8), S11, P.soft);
    ui_keys("", false, "BACK", true);
}
static const App WF_TWIN_INFO = {"wifi.twin.info", "TWIN INFO", WF_MOD, td_enter, nullptr, nullptr, nullptr, false, 0};
static bool tw_key(Key k) {
    if ((k == K_B_TAP) && tw_n) { tw_sel = (tw_sel + 1) % tw_n; tw_render(); return true; }
    if (k == K_A_TAP && tw_n) {
        tw_detail = tw_g[tw_sel];
        wf_lock();
        for (int i = 0; i < tw_detail.n && i < 8; i++) tw_detail_ap[i] = g_aps[tw_detail.idx[i]];
        wf_unlock();
        wf_push(&WF_TWIN_INFO);
        return true;
    }
    return false;
}
static const App WF_TWIN = {"wifi.twin", "EVIL TWIN", WF_MOD, tw_enter, tw_leave, tw_key, tw_tick, false, 250};

// =====================================================================
// CLI: wifi.dump prints the scan cache plus the open wifi app's state as #EVT lines
// =====================================================================
void (*g_wf_dump)() = nullptr;
void wifi_sniff_cli_register();
static void c_wifi_dump(int argc, char** argv) {
    const App* cur = nav_current();
    printf("#EVT wifi.state radio=%s connected=%d app=%s scans=%lu last_scan_ms=%d\n", g_radio == R_WIFI ? "on" : "off", wifi_connected(),
           cur ? cur->id : "-", (unsigned long)g_scan_seq, g_scan_ms);
    wf_lock();
    for (int i = 0; i < g_naps; i++) {
        const WfAp& a = g_aps[i];
        const char* v = wf_vendor(a.bssid);
        printf("#EVT wifi.ap %s ch=%d rssi=%d auth=%s wps=%d twin=%d vendor=%s ssid=%s\n", wf_mac(a.bssid), a.ch, a.rssi, wf_auth(a.auth), a.wps,
               a.twin, v ? v : "-", wf_clip(a.ssid, 32));
    }
    wf_unlock();
    if (g_wf_dump && cur && cur->module == WF_MOD) g_wf_dump();
}
void wifi_cli_register() {
    cli_register("wifi.dump", c_wifi_dump, "wifi module state as #EVT lines");
    wifi_sniff_cli_register();
}

// =====================================================================
// registration
// =====================================================================
void wifi_apps_register() {
    wf_lock(); wf_unlock();   // create the mutexes on the UI thread at boot
    modules_add_child(WF_MOD, &WF_SCAN);
    modules_add_child(WF_MOD, &WF_HUNT);
    modules_add_child(WF_MOD, &WF_CHAN);
    modules_add_child(WF_MOD, &WF_CHECK);
    modules_add_child(WF_MOD, &WF_TWIN);
    modules_add_child(WF_MOD, &WF_DEAUTH);
    modules_add_child(WF_MOD, &WF_LAN);
    modules_add_child(WF_MOD, &WF_TOOLS);
    modules_add_child(WF_MOD, &WF_PCAP);
    modules_add_child(WF_MOD, &WF_CROWD);
    modules_add_child(WF_MOD, &WF_QR);
    modules_add_child(WF_MOD, &WF_FLOCK);
    modules_add_child(WF_MOD, &WF_RID);
    wifi_cli_register();
    modules_set_info(WF_MOD, wf_info);
}
