// Module 03 WIFI > WIFI QR: show a join QR (WIFI:T:WPA;S:..;P:..;;) for a saved network.
// No radio. Passwords are read straight from NVS namespace "wifi" (keys n0..n7, "ssid\npass").
#include "wifi_core.h"
#include <string.h>
#include <stdio.h>
#include "nvs.h"

static char qr_ssid[8][33];
static int qr_n = 0;
static Menu qr_menu;
static int qr_pick = 0;

static bool qr_pass_for(const char* ssid, char* pass, size_t len) {
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = false;
    char key[4], val[100];
    for (int i = 0; i < 8 && !ok; i++) {
        snprintf(key, sizeof key, "n%d", i);
        size_t l = sizeof val;
        if (nvs_get_str(h, key, val, &l) != ESP_OK) continue;
        char* nl = strchr(val, '\n');
        if (!nl) continue;
        *nl = 0;
        if (!strcmp(val, ssid)) { snprintf(pass, len, "%s", nl + 1); ok = true; }
    }
    nvs_close(h);
    return ok;
}
static void qr_escape(char* out, size_t len, const char* in) {   // escape \ ; , : " per the WIFI: URI format
    size_t o = 0;
    for (; *in && o + 2 < len; in++) {
        if (strchr("\\;,:\"", *in)) out[o++] = '\\';
        out[o++] = *in;
    }
    out[o] = 0;
}

// ---------- QR sub-screen ----------
static void qs_enter(lv_obj_t* root) {
    const char* ssid = qr_ssid[qr_pick];
    char pass[70] = "";
    bool have = qr_pass_for(ssid, pass, sizeof pass);
    ui_title(root, WF_MOD, "JOIN QR", pass[0] ? "WPA" : "OPEN");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 3, wf_clip(ssid, 18), S11, P.ink);
    if (!have) { ui_text(b, 4, 20, "NOT FOUND", S11, P.redtext); ui_keys("", false, "BACK", true); return; }
    static char uri[260];
    char es[70], ep[140];
    qr_escape(es, sizeof es, ssid);
    qr_escape(ep, sizeof ep, pass);
    if (pass[0]) snprintf(uri, sizeof uri, "WIFI:T:WPA;S:%s;P:%s;;", es, ep);
    else snprintf(uri, sizeof uri, "WIFI:T:nopass;S:%s;;", es);
    // quiet zone + fixed dark-on-light in day and night so phone cameras read it
    ui_rect(b, 4, 18, 127, 127, hex(0xFBFAF6));
    lv_obj_t* q = lv_qrcode_create(b);
    lv_qrcode_set_size(q, 115);
    lv_qrcode_set_dark_color(q, hex(0x1B1B1B));
    lv_qrcode_set_light_color(q, hex(0xFBFAF6));
    lv_qrcode_update(q, uri, strlen(uri));
    lv_obj_set_pos(q, 10, 24);
    ui_text(b, 4, 151, "SCAN WITH CAMERA", S11, P.soft);
    ui_text(b, 4, 165, pass[0] ? fmt("%d CHAR PASSWORD", (int)strlen(pass)) : "NO PASSWORD", S11, P.soft);
    ui_keys("", false, "BACK", true);
    printf("#EVT wifi.qr show %s len=%d\n", wf_clip(ssid, 32), (int)strlen(uri));
}
static const App WF_QR_SHOW = {"wifi.qr.show", "JOIN QR", WF_MOD, qs_enter, nullptr, nullptr, nullptr, false, 0};

static void qr_enter(lv_obj_t* root) {
    qr_n = wifi_saved(qr_ssid, 8);
    ui_title(root, WF_MOD, "WIFI QR", fmt("%d", qr_n));
    lv_obj_t* b = ui_body(root);
    if (!qr_n) {
        ui_text(b, 4, 8, "NO SAVED NETWORK", S11, P.ink);
        ui_text(b, 4, 24, "SERIAL:", S11, P.soft);
        ui_text(b, 4, 37, "wifi add SSID PASS", S11, P.soft);
        ui_keys("", false, "", false);
        return;
    }
    qr_menu = Menu();
    menu_build(qr_menu, b, 0, 190, 19);
    static char lbl[8][19];   // Menu keeps pointers: labels need stable storage
    for (int i = 0; i < qr_n; i++) { snprintf(lbl[i], sizeof lbl[i], "%s", wf_clip(qr_ssid[i], 17)); menu_set(qr_menu, i, lbl[i], nullptr); }
    qr_menu.sel = qr_pick < qr_n ? qr_pick : 0;
    menu_render(qr_menu);
    ui_keys("SHOW", false, "NEXT", false);
}
static bool qr_key(Key k) {
    if (!qr_n) return false;
    if (k == K_B_TAP) { menu_next(qr_menu); qr_pick = qr_menu.sel; return true; }
    if (k == K_A_TAP) { qr_pick = qr_menu.sel; nav_push(&WF_QR_SHOW); return true; }
    return false;
}
const App WF_QR = {"wifi.qr", "WIFI QR", WF_MOD, qr_enter, nullptr, qr_key, nullptr, false, 0};
