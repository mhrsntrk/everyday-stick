// 07 UTILS: TORCH, TALLY, SCREEN TEST, COIN, DICE, RANDOM.
#include "utils_common.h"
#include <M5Unified.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_random.h"

static uint32_t rnd(uint32_t n) {   // unbiased 0..n-1
    if (n <= 1) return 0;
    uint32_t lim = UINT32_MAX - UINT32_MAX % n, r;
    do { r = esp_random(); } while (r >= lim);
    return r % n;
}
static lv_obj_t* clear_rect(lv_obj_t* p, int x, int y, int w, int h) {
    lv_obj_t* o = ui_rect(p, x, y, w, h, P.paper);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return o;
}
// TORCH / SCREEN TEST keep the backlight up; leave them after cfg torch_min minutes (default 10,
// 0 = never) without an A/B press, back to the previous screen. Tilt does not count (a torch
// swinging in a bag must still time out).
static struct { uint32_t last = 0, limit = 0; } fsx;
static void fs_timeout_arm() {
    int m = cfg_get_int("torch_min", 10);
    if (m < 0) m = 10;
    if (m > 600) m = 600;
    fsx.limit = (uint32_t)m * 60000u;
    fsx.last = now_ms();
}
static void fs_back_cb(void* app) { if (nav_current() == (const App*)app) nav_back(); }
static void fs_timeout_check(const App* app, const char* name) {
    if (!fsx.limit || now_ms() - fsx.last < fsx.limit) return;
    fsx.last = now_ms();   // once; the post runs on the next loop
    printf("#EVT utils.%s timeout\n", name);
    ui_post(fs_back_cb, (void*)app);
}
static void restore_chrome() {
    ui_keys_hidden(false); ui_status_hidden(false);
    lv_obj_set_size(ui_app_root(), SCR_W, SCR_H - SB_H - KS_H);
    lv_obj_set_style_bg_color(lv_screen_active(), P.paper, 0);
}

// =====================================================================
// TORCH (full screen white / red at max brightness; key strip hidden)
// =====================================================================
static struct { int color = 0, level = 0; uint32_t hint_until = 0; lv_obj_t* hint = nullptr; } tc;
static const uint32_t TC_COL[2] = {0xFFFFFF, 0xFF0000};
static const int TC_LVL[3] = {255, 128, 48};
static void tc_apply() {
    lv_obj_set_style_bg_color(lv_screen_active(), hex(TC_COL[tc.color]), 0);
    M5.Display.setBrightness(TC_LVL[tc.level]);
    if (tc.hint) {
        lv_obj_set_style_text_color(tc.hint, hex(tc.color ? 0x7A0000 : 0xB0B0B0), 0);
        lv_obj_clear_flag(tc.hint, LV_OBJ_FLAG_HIDDEN);
    }
    tc.hint_until = now_ms() + 2500;
}
static void tc_enter(lv_obj_t* root) {
    ui_keys_hidden(true); ui_status_hidden(true);
    lv_obj_set_size(root, SCR_W, SCR_H - SB_H);
    tc.hint = ui_text(root, 4, SCR_H - SB_H - 15, "A COLOR  B DIM", S11, hex(0xB0B0B0));
    tc.level = 0;
    tc_apply();
    power_activity();
    fs_timeout_arm();
}
static void tc_leave() {
    tc.hint = nullptr;
    restore_chrome();
    M5.Display.setBrightness(cfg_get_int("bright", 110));
}
static bool tc_key(Key k) {
    if (k == K_A_TAP || k == K_B_TAP) fsx.last = now_ms();
    if (k == K_A_TAP) { tc.color ^= 1; tc_apply(); return true; }
    if (k == K_B_TAP) { tc.level = (tc.level + 1) % 3; tc_apply(); return true; }
    return false;
}
extern const App UAPP_TORCH;
static void tc_tick(uint32_t) {
    fs_timeout_check(&UAPP_TORCH, "torch");
    power_activity();   // keep the screen from dimming
    if (tc.hint && tc.hint_until && (int32_t)(now_ms() - tc.hint_until) > 0) { lv_obj_add_flag(tc.hint, LV_OBJ_FLAG_HIDDEN); tc.hint_until = 0; }
}
void st_torch() { printf("#EVT utils.torch color=%s bright=%d\n", tc.color ? "red" : "white", TC_LVL[tc.level]); }
const App UAPP_TORCH = {"utils.torch", "TORCH", U_MOD, tc_enter, tc_leave, tc_key, tc_tick, false, 500};

// =====================================================================
// TALLY
// =====================================================================
static struct { int n = -1; bool dirty = false; uint32_t changed = 0; } ty;
static struct { lv_obj_t *big, *big_s, *blocks; Cells cells; } tyu;
static void ty_save() { if (ty.dirty) { cfg_set_int("tally", ty.n); ty.dirty = false; } }
static void ty_render() {
    if (ty.n < 10000) { ui_set_textf(tyu.big, "%d", ty.n); ui_set_text(tyu.big_s, ""); }
    else { ui_set_text(tyu.big, ""); ui_set_textf(tyu.big_s, "%d", ty.n); }
    u_cells_set(tyu.cells, ty.n % 25, false);
    ui_set_textf(tyu.blocks, "%d", ty.n / 25);
}
static void ty_enter(lv_obj_t* root) {
    if (ty.n < 0) ty.n = cfg_get_int("tally", 0);
    ui_title(root, U_MOD, "TALLY", "");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "COUNT", S11, P.soft);
    tyu.big = ui_text(b, 4, 24, "", S44, P.ink);
    tyu.big_s = ui_text(b, 4, 38, "", S22, P.ink);
    u_cells_build(tyu.cells, b, 4, 79, SCR_W - 8);
    ui_text(b, 4, 152, "FULL 25s", S11, P.soft);
    tyu.blocks = ui_text_r(b, U_R, 152, "", S11, P.ink);
    ui_text(b, 4, 168, "HOLD A", S11, P.soft);
    ui_text_r(b, U_R, 168, "RESET", S11, P.ink);
    ty_render();
    ui_keys("+1", false, "-1", false);
}
static void ty_leave() { ty_save(); }
static bool ty_key(Key k) {
    if (k == K_A_TAP) { if (ty.n < 99999) ty.n++; }
    else if (k == K_B_TAP) { if (ty.n > 0) ty.n--; }
    else if (k == K_A_HOLD) ty.n = 0;
    else return false;
    ty.dirty = true; ty.changed = now_ms();
    if (k == K_A_HOLD) ty_save();
    ty_render();
    return true;
}
static void ty_tick(uint32_t) { if (ty.dirty && now_ms() - ty.changed > 1500) ty_save(); }
void st_tally() { if (ty.n < 0) ty.n = cfg_get_int("tally", 0); printf("#EVT utils.tally n=%d\n", ty.n); }
const App UAPP_TALLY = {"utils.tally", "TALLY", U_MOD, ty_enter, ty_leave, ty_key, ty_tick, false, 500};

// =====================================================================
// SCREEN TEST (full screen patterns; key strip hidden)
// =====================================================================
static const char* SC_NAME[7] = {"WHITE", "BLACK", "RED", "GREEN", "BLUE", "GRAY", "GRID"};
static struct { int p = 0; lv_obj_t *pat = nullptr, *hint = nullptr; uint32_t hint_until = 0; } sc;
static void sc_draw() {
    static const uint32_t solid[5] = {0xFFFFFF, 0x000000, 0xFF0000, 0x00FF00, 0x0000FF};
    lv_obj_clean(sc.pat);
    const int H = SCR_H - SB_H;
    if (sc.p < 5) lv_obj_set_style_bg_color(lv_screen_active(), hex(solid[sc.p]), 0);
    else if (sc.p == 5) {   // 8 gray steps
        lv_obj_set_style_bg_color(lv_screen_active(), hex(0x000000), 0);
        for (int i = 0; i < 8; i++) {
            int v = i * 255 / 7, y0 = i * H / 8, y1 = (i + 1) * H / 8;
            ui_rect(sc.pat, 0, y0, SCR_W, y1 - y0, lv_color_make(v, v, v));
        }
    } else {   // 1px grid every 10 px plus a border
        lv_obj_set_style_bg_color(lv_screen_active(), hex(0x000000), 0);
        for (int x = 0; x < SCR_W; x += 10) ui_rect(sc.pat, x, 0, 1, H, hex(0xFFFFFF));
        for (int y = 0; y < H; y += 10) ui_rect(sc.pat, 0, y, SCR_W, 1, hex(0xFFFFFF));
        ui_rect(sc.pat, SCR_W - 1, 0, 1, H, hex(0xFFFFFF));
        ui_rect(sc.pat, 0, H - 1, SCR_W, 1, hex(0xFFFFFF));
    }
    bool light = sc.p == 0 || sc.p == 3;
    ui_set_textf(sc.hint, "%d/7 %s  A/B", sc.p + 1, SC_NAME[sc.p]);
    lv_obj_set_style_text_color(sc.hint, hex(light ? 0x000000 : 0xFFFFFF), 0);
    lv_obj_set_style_bg_color(sc.hint, hex(light ? 0xFFFFFF : 0x000000), 0);
    lv_obj_set_style_bg_opa(sc.hint, LV_OPA_COVER, 0);
    lv_obj_clear_flag(sc.hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sc.hint);
    sc.hint_until = now_ms() + 1500;
}
static void sc_enter(lv_obj_t* root) {
    ui_keys_hidden(true); ui_status_hidden(true);
    lv_obj_set_size(root, SCR_W, SCR_H - SB_H);
    sc.pat = clear_rect(root, 0, 0, SCR_W, SCR_H - SB_H);
    sc.hint = ui_text(root, 4, SCR_H - SB_H - 15, "", S11, hex(0x000000));
    sc_draw();
    fs_timeout_arm();
}
static void sc_leave() { sc.pat = nullptr; sc.hint = nullptr; restore_chrome(); }
static bool sc_key(Key k) {
    if (k == K_A_TAP || k == K_B_TAP) fsx.last = now_ms();
    if (k == K_A_TAP) { sc.p = (sc.p + 1) % 7; sc_draw(); return true; }
    if (k == K_B_TAP) { sc.p = (sc.p + 6) % 7; sc_draw(); return true; }
    return false;
}
extern const App UAPP_SCREEN;
static void sc_tick(uint32_t) {
    fs_timeout_check(&UAPP_SCREEN, "screen");
    power_activity();
    if (sc.hint && sc.hint_until && (int32_t)(now_ms() - sc.hint_until) > 0) { lv_obj_add_flag(sc.hint, LV_OBJ_FLAG_HIDDEN); sc.hint_until = 0; }
}
void st_screen() { printf("#EVT utils.screen pattern=%d %s\n", sc.p, SC_NAME[sc.p]); }
const App UAPP_SCREEN = {"utils.screen", "SCREEN TEST", U_MOD, sc_enter, sc_leave, sc_key, sc_tick, false, 250};

// =====================================================================
// COIN
// =====================================================================
static struct { char hist[10]; int n = 0, heads = 0, tails = 0; int frame = -1; char result = 0; uint32_t next = 0; } cn;
static struct { lv_obj_t *coin, *letter, *word, *flips, *cells[10], *hc, *tcnt; } cnu;
static const int CN_W[] = {60, 44, 24, 4, 24, 44, 60, 44, 24, 4, 24, 44, 60};
#define CN_FRAMES 13
static void cn_coin(int w, char face) {
    lv_obj_set_width(cnu.coin, w);
    lv_obj_set_x(cnu.coin, (SCR_W - w) / 2);
    char s[2] = {face, 0};
    ui_set_text(cnu.letter, w >= 40 ? s : "");
    lv_obj_align(cnu.letter, LV_ALIGN_CENTER, 0, 0);
}
static void cn_render() {
    ui_set_text(cnu.word, cn.frame >= 0 ? "..." : cn.result == 'H' ? "HEADS" : cn.result == 'T' ? "TAILS" : "A: FLIP");
    ui_set_textf(cnu.flips, "FLIPS %d", cn.heads + cn.tails);
    for (int i = 0; i < 10; i++) {
        lv_obj_t* c = cnu.cells[i];
        if (i >= cn.n) { lv_obj_set_style_border_color(c, P.rule, 0); lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0); continue; }
        char v = cn.hist[i];
        bool newest = i == cn.n - 1;
        lv_obj_set_style_border_color(c, P.ink, 0);
        lv_obj_set_style_bg_color(c, newest ? P.orange : P.ink, 0);
        lv_obj_set_style_bg_opa(c, v == 'H' || newest ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(c, newest && v == 'H' ? 0 : 1, 0);
        if (newest && v == 'T') { lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(c, P.orange, 0); }
    }
    ui_set_textf(cnu.hc, "HEADS %d", cn.heads);
    ui_set_textf(cnu.tcnt, "TAILS %d", cn.tails);
}
static void cn_enter(lv_obj_t* root) {
    ui_title(root, U_MOD, "COIN", "");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "RESULT", S11, P.soft);
    cnu.flips = ui_text_r(b, U_R, 7, "", S11, P.soft);
    cnu.coin = ui_box(b, 37, 22, 60, 60, P.ink, 0);
    cnu.letter = ui_text(cnu.coin, 0, 0, "", S44, P.ink);
    cnu.word = ui_text(b, 4, 92, "", S22, P.ink);
    ui_dash(b, 4, 122, SCR_W - 8);
    ui_text(b, 4, 130, "LAST 10", S11, P.soft);
    ui_text_r(b, U_R, 130, "FILL = H", S11, P.soft);
    for (int i = 0; i < 10; i++) cnu.cells[i] = ui_box(b, 4 + i * 13 - (i == 9 ? 0 : 0), 146, 10, 10, P.rule);
    cnu.hc = ui_text(b, 4, 166, "", S11, P.ink);
    cnu.tcnt = ui_text_r(b, U_R, 166, "", S11, P.ink);
    cn.frame = -1;
    cn_coin(60, cn.result ? cn.result : 'H');
    cn_render();
    ui_keys("FLIP", false, "", false);
}
static bool cn_key(Key k) {
    if (k == K_A_TAP && cn.frame < 0) { cn.result = rnd(2) ? 'H' : 'T'; cn.frame = 0; cn.next = now_ms(); cn_render(); return true; }
    if (k == K_A_HOLD) { cn.n = 0; cn.heads = cn.tails = 0; cn.result = 0; cn_coin(60, 'H'); cn_render(); return true; }
    return k == K_A_TAP;
}
static void cn_tick(uint32_t) {
    if (cn.frame < 0 || (int32_t)(now_ms() - cn.next) < 0) return;
    cn.next = now_ms() + 55;
    int f = cn.frame++;
    if (f < CN_FRAMES) {
        char face = ((f / 3) & 1) ? 'T' : 'H';
        if (f == CN_FRAMES - 1) face = cn.result;
        cn_coin(CN_W[f], face);
        return;
    }
    cn.frame = -1;
    if (cn.n == 10) { memmove(cn.hist, cn.hist + 1, 9); cn.n = 9; }
    cn.hist[cn.n++] = cn.result;
    if (cn.result == 'H') cn.heads++; else cn.tails++;
    cn_coin(60, cn.result);
    cn_render();
    printf("#EVT utils.coin %c\n", cn.result);
}
void st_coin() {
    char h[11]; memcpy(h, cn.hist, cn.n); h[cn.n] = 0;
    printf("#EVT utils.coin result=%c heads=%d tails=%d hist=%s anim=%d\n", cn.result ? cn.result : '-', cn.heads, cn.tails, h, cn.frame >= 0);
}
const App UAPP_COIN = {"utils.coin", "COIN", U_MOD, cn_enter, nullptr, cn_key, cn_tick, false, 20};

// =====================================================================
// DICE (A or shake to roll; B cycles D6 / 2D6 / D20)
// =====================================================================
static const char* DI_NAME[3] = {"D6", "2D6", "D20"};
static struct { int mode = 0, v[2] = {0, 0}, frame = -1; uint32_t next = 0, last_roll = 0; int hist[6]; int nh = 0; float lp = 1; } di;
static struct { lv_obj_t *lab, *face[2], *num, *total, *hist; } diu;
static void di_face(lv_obj_t* box, int v) {
    lv_obj_clean(box);
    static const uint16_t PIPS[7] = {0, 0x010, 0x101, 0x111, 0x145, 0x155, 0x16D};   // 3x3 bit grid, bit 8 = TL
    if (v < 1 || v > 6) return;
    for (int i = 0; i < 9; i++) {
        if (!(PIPS[v] & (0x100 >> i))) continue;
        int cx = 12 + (i % 3) * 16, cy = 12 + (i / 3) * 16;
        ui_rect(box, cx - 5, cy - 5, 8, 8, P.ink);   // -1: children sit inside the border
    }
}
static void di_render() {
    ui_set_textf(diu.lab, "%s  SHAKE OR A", DI_NAME[di.mode]);
    if (di.mode == 2) {
        lv_obj_add_flag(diu.face[0], LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(diu.face[1], LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(diu.num, LV_OBJ_FLAG_HIDDEN);
        ui_set_text(diu.num, di.v[0] ? fmt("%d", di.v[0]) : "--");
    } else {
        lv_obj_add_flag(diu.num, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(diu.face[0], LV_OBJ_FLAG_HIDDEN);
        if (di.mode == 1) { lv_obj_clear_flag(diu.face[1], LV_OBJ_FLAG_HIDDEN); lv_obj_set_x(diu.face[0], 4); }
        else { lv_obj_add_flag(diu.face[1], LV_OBJ_FLAG_HIDDEN); lv_obj_set_x(diu.face[0], (SCR_W - 56) / 2); }
        di_face(diu.face[0], di.v[0]);
        if (di.mode == 1) di_face(diu.face[1], di.v[1]);
    }
    int tot = di.v[0] + (di.mode == 1 ? di.v[1] : 0);
    ui_set_text(diu.total, di.v[0] && di.frame < 0 ? fmt("%d", tot) : "--");
    char h[40] = "";
    for (int i = di.nh - 1; i >= 0; i--) {   // newest first, max 13 chars so it clears the LAST label
        char t[6]; snprintf(t, sizeof t, "%s%d", h[0] ? " " : "", di.hist[i]);
        if (strlen(h) + strlen(t) > 13) break;
        strlcat(h, t, sizeof h);
    }
    ui_set_text(diu.hist, h[0] ? h : "--");
}
static int di_sides() { return di.mode == 2 ? 20 : 6; }
static void di_roll() { if (di.frame < 0) { di.frame = 0; di.next = now_ms(); di.last_roll = now_ms(); } }
static void di_enter(lv_obj_t* root) {
    di.mode = (unsigned)cfg_get_int("dice_mode", 0) % 3;
    ui_title(root, U_MOD, "DICE", "");
    lv_obj_t* b = ui_body(root);
    diu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    diu.face[0] = ui_box(b, 4, 24, 56, 56, P.ink, 0);
    diu.face[1] = ui_box(b, SCR_W - 4 - 56, 24, 56, 56, P.ink, 0);
    diu.num = ui_text(b, 4, 28, "", S44, P.ink);
    ui_text(b, 4, 101, "TOTAL", S11, P.soft);
    diu.total = ui_text_r(b, U_R, 92, "", S22, P.ink);
    ui_dash(b, 4, 122, SCR_W - 8);
    ui_text(b, 4, 130, "LAST", S11, P.soft);
    diu.hist = ui_text_r(b, U_R, 130, "", S11, P.ink);
    di.frame = -1;
    di_render();
    ui_keys("ROLL", false, "DICE", false);
}
static bool di_key(Key k) {
    if (k == K_A_TAP) { di_roll(); return true; }
    if (k == K_B_TAP) { di.mode = (di.mode + 1) % 3; cfg_set_int("dice_mode", di.mode); di.v[0] = di.v[1] = 0; di.nh = 0; di_render(); return true; }
    return false;
}
static void di_tick(uint32_t) {
    float ax, ay, az;
    if (u_accel(&ax, &ay, &az)) {
        float m = sqrtf(ax * ax + ay * ay + az * az);
        if (fabsf(m - 1) > 0.9f && di.frame < 0 && now_ms() - di.last_roll > 1200) di_roll();
    }
    if (di.frame < 0 || (int32_t)(now_ms() - di.next) < 0) return;
    di.next = now_ms() + 60 + di.frame * 12;
    di.v[0] = 1 + rnd(di_sides()); di.v[1] = 1 + rnd(6);
    if (++di.frame >= 8) {
        di.frame = -1;
        int tot = di.v[0] + (di.mode == 1 ? di.v[1] : 0);
        if (di.nh == 6) { memmove(di.hist, di.hist + 1, 5 * sizeof(int)); di.nh = 5; }
        di.hist[di.nh++] = tot;
        printf("#EVT utils.dice %s %d\n", DI_NAME[di.mode], tot);
    }
    di_render();
}
void st_dice() { printf("#EVT utils.dice mode=%s v1=%d v2=%d total=%d rolling=%d\n", DI_NAME[di.mode], di.v[0], di.v[1], di.v[0] + (di.mode == 1 ? di.v[1] : 0), di.frame >= 0); }
const App UAPP_DICE = {"utils.dice", "DICE", U_MOD, di_enter, nullptr, di_key, di_tick, false, 40};

// =====================================================================
// RANDOM (esp_random, B cycles ranges)
// =====================================================================
static const char* RN_NAME[4] = {"1-10", "1-100", "1-1000", "0-1"};
static struct { int range = 0, frame = -1; int32_t v = -1; uint32_t next = 0; int32_t hist[5]; int nh = 0; int count = 0; } rn;
static struct { lv_obj_t *lab, *big, *rows[5], *rv[5]; } rnu;
static int32_t rn_draw() {
    switch (rn.range) {
        case 0: return 1 + rnd(10);
        case 1: return 1 + rnd(100);
        case 2: return 1 + rnd(1000);
        default: return rnd(100);   // 0.00 .. 0.99
    }
}
static const char* rn_fmt(int32_t v) { return rn.range == 3 ? fmt("0.%02d", (int)v) : fmt("%d", (int)v); }
static void rn_render() {
    ui_set_textf(rnu.lab, "RANGE %s", RN_NAME[rn.range]);
    ui_set_text(rnu.big, rn.v >= 0 ? rn_fmt(rn.v) : "--");
    for (int i = 0; i < 5; i++) {
        int j = rn.nh - 1 - i;
        if (j >= 0) { ui_set_textf(rnu.rows[i], "#%d", rn.count - i); ui_set_text(rnu.rv[i], rn_fmt(rn.hist[j])); }
        else { ui_set_text(rnu.rows[i], ""); ui_set_text(rnu.rv[i], ""); }
    }
}
static void rn_enter(lv_obj_t* root) {
    rn.range = (unsigned)cfg_get_int("rnd_range", 1) % 4;
    ui_title(root, U_MOD, "RANDOM", "");
    lv_obj_t* b = ui_body(root);
    rnu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    rnu.big = ui_text(b, 4, 22, "", S44, P.ink);
    ui_dash(b, 4, 76, SCR_W - 8);
    for (int i = 0; i < 5; i++) {
        rnu.rows[i] = ui_text(b, 4, 84 + i * 16, "", S11, P.soft);
        rnu.rv[i] = ui_text_r(b, U_R, 84 + i * 16, "", S11, i ? P.soft : P.ink);
    }
    rn.frame = -1;
    rn_render();
    ui_keys("ROLL", false, "RANGE", false);
}
static bool rn_key(Key k) {
    if (k == K_A_TAP) { if (rn.frame < 0) { rn.frame = 0; rn.next = now_ms(); } return true; }
    if (k == K_B_TAP) { rn.range = (rn.range + 1) % 4; cfg_set_int("rnd_range", rn.range); rn.v = -1; rn.nh = 0; rn.count = 0; rn_render(); return true; }
    return false;
}
static void rn_tick(uint32_t) {
    if (rn.frame < 0 || (int32_t)(now_ms() - rn.next) < 0) return;
    rn.next = now_ms() + 45;
    rn.v = rn_draw();
    if (++rn.frame >= 6) {
        rn.frame = -1;
        if (rn.nh == 5) { memmove(rn.hist, rn.hist + 1, 4 * sizeof(int32_t)); rn.nh = 4; }
        rn.hist[rn.nh++] = rn.v; rn.count++;
        printf("#EVT utils.random %s %s\n", RN_NAME[rn.range], rn_fmt(rn.v));
    }
    rn_render();
}
void st_random() { printf("#EVT utils.random range=%s value=%s rolling=%d count=%d\n", RN_NAME[rn.range], rn.v >= 0 ? rn_fmt(rn.v) : "-", rn.frame >= 0, rn.count); }
const App UAPP_RANDOM = {"utils.random", "RANDOM", U_MOD, rn_enter, nullptr, rn_key, rn_tick, false, 20};
