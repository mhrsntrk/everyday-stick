// 04 BLE > MEDIA REMOTE: BLE HID consumer-control peripheral (HID-over-GATT table lives in ble_core.cpp).
// A tap play/pause, B tap next track; hold A swaps to volume keys (A down, B up). Pairing only inside a 60 s window (A tap PAIR),
// confirmed with the 6-digit code on both screens. Hold A forgets every bond.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "ble_core.h"
#include "ble_ui.h"
#include <string.h>
#include <stdio.h>

static struct { lv_obj_t* body; bool ok; const char* last; uint32_t last_t; int state; uint32_t forgot_t; uint32_t sig; } md;

static int state() {
    if (!md.ok) return 0;
    if (blec_hid_ready()) return 3;          // host subscribed: keys work
    if (blec_pair_open_now()) return 2;
    if (blec_periph_links()) return 1;       // linked, waiting for the host to subscribe
    return 0;
}
static bool s_vol = false;   // connected: hold A switches between track keys and volume keys
static void keys() {
    if (state() == 3) { if (s_vol) ui_keys("VOL-", false, "VOL+", false); else ui_keys("PLAY", false, "NEXT", false); }
    else if (state() == 2) ui_keys("", false, "", false);
    else ui_keys("PAIR", false, "", false);
}
static void render(bool force = true) {
    if (!md.ok) { if (force) { lv_obj_clean(md.body); bl_empty(md.body, 30, "BLE FAIL", nullptr); } return; }
    int st = state();
    md.state = st;
    int bonds = blec_bond_count();
    bool recent = md.last && now_ms() - md.last_t < 1500;
    bool forgot = md.forgot_t && now_ms() - md.forgot_t < 2000;
    BlSig g; g.i(st); g.i(bonds); g.i(blec_hid_ready()); g.i(st == 2 ? blec_pair_left_s() : 0);
    g.i(recent); g.s(recent ? md.last : nullptr); g.i(forgot);
    if (!force && g.h == md.sig) return;
    md.sig = g.h;
    lv_obj_clean(md.body);
    if (st == 2) ui_title_sub(fmt("PAIR %dS", blec_pair_left_s()));
    else ui_title_sub(blec_hid_ready() > 1 ? fmt("%d HOSTS", blec_hid_ready()) : "");
    static const char* stamps[] = {"NOT LINKED", "LINKED", "PAIRING", "READY"};
    ui_stamp(md.body, 4, 6, stamps[st], P.ink);
    if (bonds > 0) ui_text_r(md.body, SCR_W - 4, 6, fmt("%d BOND%s", bonds, bonds == 1 ? "" : "S"), S11, P.soft);
    ui_text(md.body, 4, 24, recent ? md.last : (st == 3 ? "READY" : "--"), S22, recent ? P.ink : P.soft);
    ui_text(md.body, 4, 52, "AS everyday-stick", S11, P.soft);
    ui_dash(md.body, 4, 70, SCR_W - 8);
    if (st == 3) {
        ui_text(md.body, 4, 78, s_vol ? "TAP A: VOLUME DOWN\nTAP B: VOLUME UP\nHOLD A: TRACK KEYS"
                                      : "TAP A: PLAY/PAUSE\nTAP B: NEXT TRACK\nHOLD A: VOLUME KEYS", S11, P.ink);
        ui_text(md.body, 4, 124, "FORGET: UNLINK FIRST", S11, P.soft);
    } else if (st == 2) {
        ui_text(md.body, 4, 78, "ON PHONE OR MAC:\nBLUETOOTH, PICK\neveryday-stick,\nTHEN HOLD A HERE\nIF CODES MATCH.", S11, P.ink);
    } else {
        ui_text(md.body, 4, 78, bonds > 0 ? "WAITING FOR A\nPAIRED HOST.\nTAP A: PAIR NEW" : "NOT PAIRED YET.\nTAP A: OPEN A 60S\nPAIRING WINDOW.", S11, P.ink);
        if (bonds > 0) ui_text(md.body, 4, 124, "HOLD A: FORGET ALL", S11, P.soft);
    }
    if (forgot) ui_text(md.body, 4, 160, "BONDS FORGOTTEN", S11, P.redtext);
}
static void send(uint8_t bit, const char* label) {
    md.last = label; md.last_t = now_ms();
    bool ok = blec_hid_press(bit);
    printf("#EVT ble.media %s sent=%d\n", label, ok);
    render();
}
static void enter(lv_obj_t* root) {
    ui_title(root, 4, "MEDIA", "");
    md.body = ui_body(root); md.last = nullptr; md.forgot_t = 0; s_vol = false;
    blec_set_battery(power_info().pct);
    md.ok = blec_acquire(BLEC_MEDIA);
    if (md.ok) blec_periph_want(BLEC_MEDIA, true);
    render(); keys();
}
static void leave() {
    // The PAIR confirm screen is pushed on top of us: keep the link and the host while the code is shown.
    if (blec_numcmp_pending(nullptr, nullptr, nullptr)) return;
    // Keep the link if NOTIFY holds the peripheral (same iPhone); otherwise blec_release drops it.
    blec_release(BLEC_MEDIA);
}
static bool key(Key k) {
    int st = state();
    if (st == 3) {
        if (k == K_A_HOLD) { s_vol = !s_vol; render(); keys(); return true; }
        if (k == K_A_TAP) { if (s_vol) send(HID_VOLDN, "VOL-"); else send(HID_PLAY, "PLAY"); return true; }
        if (k == K_B_TAP) { if (s_vol) send(HID_VOLUP, "VOL+"); else send(HID_NEXT, "NEXT"); return true; }
        return false;
    }
    if (k == K_A_HOLD) { if (md.ok) { blec_unpair_all(); md.forgot_t = now_ms(); render(); keys(); } return true; }
    if (k == K_A_TAP && st != 2 && md.ok) { blec_pair_open(60); render(); keys(); return true; }
    return false;
}
static void tick(uint32_t) {
    int was = md.state;
    render(false);
    if (was != md.state) keys();
}
static const App APP = {"ble.media", "MEDIA REMOTE", 4, enter, leave, key, tick, false, 500};

void ble_media_register() { modules_add_child(4, &APP); }
