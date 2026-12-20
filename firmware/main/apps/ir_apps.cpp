// Module 05 IR: TV, AC, PROJECTOR, SLEEP TIMER, ROOMS screens, shared title helpers and the `ir` CLI.
// LEARN, DECODER, TIMING and MACROS live in ir_learn.cpp.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "ir_core.h"
#include "ir_ui.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

// ======================= shared title helpers =======================
static lv_obj_t *s_txmark, *s_tname;
static char s_sub[24];
static uint32_t s_flash_until, s_note_until;

void irui_title(lv_obj_t* root, const char* name, const char* sub) {
    lv_obj_t* t = ui_title(root, 5, name, sub);
    strlcpy(s_sub, sub ? sub : "", sizeof s_sub);
    // the name label (back icon, badge, name, sub): hidden while a note needs the full row
    s_tname = lv_obj_get_child(t, 2);
    if (s_tname && !lv_obj_check_type(s_tname, &lv_label_class)) s_tname = nullptr;
    s_flash_until = s_note_until = 0;
    // TX marker: pixel IR icon + "TX" in ink, right-aligned where the sub text sits
    s_txmark = lv_obj_create(t);
    lv_obj_remove_style_all(s_txmark);
    lv_obj_clear_flag(s_txmark, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_pos(s_txmark, SCR_W - 4 - 24, 0);
    lv_obj_set_size(s_txmark, 24, TT_H - 1);
    ui_icon(s_txmark, 0, 5, IC_IR, P.ink);
    ui_text(s_txmark, 10, 3, "TX", S11, P.ink);
    lv_obj_add_flag(s_txmark, LV_OBJ_FLAG_HIDDEN);
}
void irui_sub(const char* sub) {
    strlcpy(s_sub, sub, sizeof s_sub);
    if (!s_flash_until && !s_note_until) ui_title_sub(s_sub);
}
void irui_tx_flash() {
    if (!s_txmark) return;
    s_note_until = 0;
    ui_title_sub("");
    lv_obj_clear_flag(s_txmark, LV_OBJ_FLAG_HIDDEN);
    s_flash_until = now_ms() + 120;
    if (!s_flash_until) s_flash_until = 1;
}
void irui_note(const char* txt, uint32_t ms) {
    if (s_txmark) lv_obj_add_flag(s_txmark, LV_OBJ_FLAG_HIDDEN);
    if (s_tname) lv_obj_add_flag(s_tname, LV_OBJ_FLAG_HIDDEN);
    s_flash_until = 0;
    ui_title_sub(txt);
    s_note_until = now_ms() + ms;
    if (!s_note_until) s_note_until = 1;
}
void irui_tick(uint32_t now) {
    if (s_flash_until && (int32_t)(now - s_flash_until) >= 0) {
        s_flash_until = 0;
        if (s_txmark) lv_obj_add_flag(s_txmark, LV_OBJ_FLAG_HIDDEN);
        if (!s_note_until) ui_title_sub(s_sub);
    }
    if (s_note_until && (int32_t)(now - s_note_until) >= 0) {
        s_note_until = 0;
        if (s_tname) lv_obj_clear_flag(s_tname, LV_OBJ_FLAG_HIDDEN);
        ui_title_sub(s_sub);
    }
}
const char* irui_trunc(const char* s, int maxch) {
    static char b[4][24];
    static int k = 0;
    char* o = b[k++ & 3];
    if (maxch > 23) maxch = 23;
    strlcpy(o, s, maxch + 1);
    return o;
}
void irui_room_line(lv_obj_t* body, int y) {
    ui_text(body, 4, y, fmt("ROOM: %s", irui_trunc(ir_room_name(), 12)), S11, P.soft);
}

static bool send_code(const IrCode& c) {
    if (!ir_send_code(c)) { irui_note("TX ERR"); return false; }
    irui_tx_flash();
    return true;
}

// ======================= remote grid (TV + PROJECTOR) =======================
struct Cell { int8_t row, col, span, key; };
static const Cell TV_CELLS[] = {{0, 0, 2, TK_POWER}, {0, 2, 1, TK_MUTE},  {1, 0, 1, TK_VOLUP},
                                {1, 1, 1, TK_CHUP},  {1, 2, 1, TK_INPUT}, {2, 0, 1, TK_VOLDN},
                                {2, 1, 1, TK_CHDN},  {2, 2, 1, TK_MENU},  {3, 0, 3, TK_OK}};
static const Cell PJ_CELLS[] = {{0, 0, 2, PK_POWER}, {0, 2, 1, PK_OFF}, {1, 0, 2, PK_INPUT}, {1, 2, 1, PK_BLANK}, {2, 0, 3, PK_FREEZE}};
static const int COLX[3] = {4, 48, 91}, COLW[3] = {40, 39, 40};
#define GRID_Y 26
#define ROW_P 30

struct Remote {
    bool pj = false;
    const Cell* cells = nullptr;
    int ncells = 0, nrows = 0;
    int sel = 0;        // -1 = brand row
    int col = 0;        // remembered column
    lv_obj_t* body = nullptr;
    uint32_t pending_at = 0;   // projector OFF confirmation press
};
static Remote R;

static int rm_brand() { return ir_room_cfg(R.pj ? "pj" : "tv", 0); }
static int rm_nbrands() { return R.pj ? ir_pj_count() : ir_tv_count(); }
static const Brand& rm_b() { return R.pj ? ir_pj(rm_brand()) : ir_tv(rm_brand()); }
static const char* rm_key_name(int key) { return R.pj ? PJ_KEY_NAMES[key] : TV_KEY_NAMES[key]; }

static void rm_keys() {
    if (R.sel < 0) { ui_keys("BRAND", false, "MOVE", false); return; }
    IrCode c;
    bool has = ir_key_code(rm_b().keys[R.cells[R.sel].key], c);
    ui_keys(has ? "SEND" : "", false, "MOVE", false);
}
static void rm_render() {
    lv_obj_clean(R.body);
    bool bsel = R.sel < 0;
    if (bsel) ui_rect(R.body, 0, 3, SCR_W, 17, P.orange);
    ui_text(R.body, 4, 6, irui_trunc(rm_b().name, 13), S11, bsel ? P.onOrange : P.ink);
    ui_text_r(R.body, SCR_W - 4, 6, bsel ? "NEXT >" : "", S11, bsel ? P.onOrange : P.soft);
    for (int i = 0; i < R.ncells; i++) {
        const Cell& c = R.cells[i];
        int x = COLX[c.col], w = COLX[c.col + c.span - 1] + COLW[c.col + c.span - 1] - x, y = GRID_Y + c.row * ROW_P;
        bool sel = i == R.sel;
        IrCode code;
        bool has = ir_key_code(rm_b().keys[c.key], code);
        lv_obj_t* k = ui_box(R.body, x, y, w, 26, sel ? hex(0x1B1B1B) : P.ink, 2);
        lv_obj_set_style_bg_color(k, sel ? P.orange : P.key, 0);
        lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
        const char* L = rm_key_name(c.key);
        int tw = (int)strlen(L) * 7;
        ui_text(k, (w - 2 - tw) / 2, 6, L, S11, sel ? P.onOrange : has ? P.ink : P.soft);
    }
    int y = GRID_Y + R.nrows * ROW_P + 5;
    if (R.pj) { ui_text(R.body, 4, y, "OFF SENDS TWICE", S11, P.soft); y += 15; }
    irui_room_line(R.body, y);
    rm_keys();
}
static void rm_sub() {
    // "CODE n/N" where it fits next to the app name (14 columns), else "n/N"
    const char* full = fmt("CODE %d/%d", rm_brand() + 1, rm_nbrands());
    irui_sub(strlen(full) + (R.pj ? 9 : 2) + 1 <= 14 ? full : fmt("%d/%d", rm_brand() + 1, rm_nbrands()));
}

static void rm_enter(lv_obj_t* root, bool pj) {
    R = Remote();
    R.pj = pj;
    R.cells = pj ? PJ_CELLS : TV_CELLS;
    R.ncells = pj ? 5 : 9;
    R.nrows = pj ? 3 : 4;
    irui_title(root, pj ? "PROJECTOR" : "TV", "");
    rm_sub();
    R.body = ui_body(root);
    ir_tx_hold(true);
    rm_render();
}
static void rm_leave() { R.pending_at = 0; ir_tx_hold(false); }

static void rm_move_row(int dir) {
    int row = R.sel < 0 ? -1 : R.cells[R.sel].row;
    int nr = row + dir;
    if (nr < -1 || nr >= R.nrows) return;
    if (nr == -1) { R.sel = -1; return; }
    for (int i = 0; i < R.ncells; i++) {
        const Cell& c = R.cells[i];
        if (c.row == nr && R.col >= c.col && R.col < c.col + c.span) { R.sel = i; return; }
    }
}
static void rm_send(int key) {
    IrCode c;
    if (!ir_key_code(rm_b().keys[key], c)) { irui_note("NO CODE"); return; }
    if (send_code(c) && R.pj && key == PK_OFF) R.pending_at = now_ms() + 1200;
}
static bool rm_key(Key k) {
    switch (k) {
        case K_B_TAP:
            R.sel = R.sel + 1 >= R.ncells ? -1 : R.sel + 1;
            if (R.sel >= 0) R.col = R.cells[R.sel].col;
            rm_render();
            return true;
        case K_A_TAP:
            if (R.sel < 0) {
                ir_room_cfg_set(R.pj ? "pj" : "tv", (rm_brand() + 1) % rm_nbrands());
                rm_sub();
                rm_render();
                g_dirty_status = true;
            } else {
                rm_send(R.cells[R.sel].key);
            }
            return true;
        default:
            return false;
    }
}
static void rm_tick(uint32_t now) {
    irui_tick(now);
    if (R.pending_at && (int32_t)(now - R.pending_at) >= 0) {
        R.pending_at = 0;
        IrCode c;
        if (ir_key_code(rm_b().keys[PK_OFF], c)) send_code(c);
    }
}

static void tv_enter(lv_obj_t* root) { rm_enter(root, false); }
static void pj_enter(lv_obj_t* root) { rm_enter(root, true); }
static const App APP_TV = {"ir.tv", "TV", 5, tv_enter, rm_leave, rm_key, rm_tick, false, 50};
static const App APP_PJ = {"ir.proj", "PROJECTOR", 5, pj_enter, rm_leave, rm_key, rm_tick, false, 50};

// ======================= AC =======================
enum { AR_POWER, AR_MODE, AR_TUP, AR_TDN, AR_FAN, AR_BRAND, AR_COUNT };
static AcState s_ac;
static Menu s_acm;
static lv_obj_t *s_ac_hero, *s_ac_body;

static void ac_load() {
    int v = ir_room_cfg("ac", -1);
    if (v < 0) { s_ac = {AC_COOLIX, 0, ACM_COOL, 24, ACF_AUTO}; return; }
    s_ac.proto = (v & 0xF) % AC_COUNT; s_ac.power = (v >> 4) & 1; s_ac.mode = ((v >> 8) & 0xF) % ACM_COUNT;
    s_ac.temp = (v >> 12) & 0xFF; s_ac.fan = ((v >> 20) & 0xF) % ACF_COUNT;
    int lo, hi; ac_temp_range(s_ac.proto, &lo, &hi);
    if (s_ac.temp < lo || s_ac.temp > hi) s_ac.temp = 24;
}
// AC state goes to NVS 1.5 s after the last key, or on leave(), not on every press.
static bool s_ac_dirty;
static uint32_t s_ac_at;
static void ac_save() {
    if (!s_ac_dirty) return;
    s_ac_dirty = false;
    ir_room_cfg_set("ac", s_ac.proto | (s_ac.power << 4) | (s_ac.mode << 8) | (s_ac.temp << 12) | (s_ac.fan << 20));
}
static void ac_hero() {
    lv_obj_clean(s_ac_hero);
    lv_color_t c = s_ac.power ? P.ink : P.soft;
    bool fixed = s_ac.mode == ACM_FAN || (s_ac.proto == AC_GREE && s_ac.mode == ACM_AUTO);
    ui_text(s_ac_hero, 4, 2, fixed ? "--" : fmt("%d", s_ac.temp), S44, c);
    ui_text(s_ac_hero, 61, 8, "\xC2\xB0" "C", S11, c);
    if (s_ac.power) ui_stamp(s_ac_hero, SCR_W - 4, 6, "ON", P.ink, true);
    else ui_stamp(s_ac_hero, SCR_W - 4, 6, "OFF", P.redtext, true);
    ui_text_r(s_ac_hero, SCR_W - 4, 22, ac_mode_name(s_ac.mode), S11, c);
    ui_text_r(s_ac_hero, SCR_W - 4, 36, fmt("FAN %s", ac_fan_name(s_ac.fan)), S11, c);
}
static void ac_keys() {
    const char* a = "";
    switch (s_acm.sel) {
        case AR_POWER: a = s_ac.power ? "OFF" : "ON"; break;
        case AR_MODE: a = "MODE"; break;
        case AR_TUP: a = "TEMP+"; break;
        case AR_TDN: a = "TEMP-"; break;
        case AR_FAN: a = "FAN"; break;
        case AR_BRAND: a = "BRAND"; break;
    }
    ui_keys(a, false, "NEXT", false);
}
static void ac_menu() {
    static char tv[8];
    snprintf(tv, sizeof tv, "%d\xC2\xB0", s_ac.temp);
    menu_set(s_acm, AR_POWER, "POWER", s_ac.power ? "ON" : "OFF");
    menu_set(s_acm, AR_MODE, "MODE", ac_mode_name(s_ac.mode));
    menu_set(s_acm, AR_TUP, "TEMP UP", tv);
    menu_set(s_acm, AR_TDN, "TEMP DOWN", "");
    menu_set(s_acm, AR_FAN, "FAN", ac_fan_name(s_ac.fan));
    menu_set(s_acm, AR_BRAND, "BRAND", ac_proto_name(s_ac.proto));
    menu_render(s_acm);
    ac_hero();
    ac_keys();
}
static void ac_send() {
    static IrFrame f;
    if (!ac_encode(s_ac, f) || !ir_send_frame(f)) { irui_note("TX ERR"); return; }
    irui_tx_flash();
}
static void ac_enter(lv_obj_t* root) {
    s_ac_dirty = false;
    ac_load();
    irui_title(root, "AC", ac_proto_short(s_ac.proto));
    s_ac_body = ui_body(root);
    s_ac_hero = lv_obj_create(s_ac_body);
    lv_obj_remove_style_all(s_ac_hero);
    lv_obj_clear_flag(s_ac_hero, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_size(s_ac_hero, SCR_W, 50);
    ui_dash(s_ac_body, 4, 52, SCR_W - 8);
    s_acm = Menu();
    menu_build(s_acm, s_ac_body, 56, AR_COUNT * 19, 19);
    irui_room_line(s_ac_body, 177);
    ir_tx_hold(true);
    ac_menu();
}
static void ac_leave() { ir_tx_hold(false); ac_save(); }
static bool ac_key(Key k) {
    if (k == K_B_TAP) { menu_next(s_acm); ac_keys(); return true; }
    if (k != K_A_TAP) return false;
    int lo, hi; ac_temp_range(s_ac.proto, &lo, &hi);
    bool send = true;
    switch (s_acm.sel) {
        case AR_POWER: s_ac.power ^= 1; break;
        case AR_MODE: s_ac.mode = (s_ac.mode + 1) % ACM_COUNT; break;
        case AR_TUP: if (s_ac.temp < hi) s_ac.temp++; else { irui_note("MAX"); send = false; } break;
        case AR_TDN: if (s_ac.temp > lo) s_ac.temp--; else { irui_note("MIN"); send = false; } break;
        case AR_FAN: s_ac.fan = (s_ac.fan + 1) % ACF_COUNT; break;
        case AR_BRAND:
            s_ac.proto = (s_ac.proto + 1) % AC_COUNT;
            ac_temp_range(s_ac.proto, &lo, &hi);
            if (s_ac.temp < lo) s_ac.temp = lo;
            if (s_ac.temp > hi) s_ac.temp = hi;
            irui_sub(ac_proto_short(s_ac.proto));
            send = false;
            break;
    }
    s_ac_dirty = true; s_ac_at = now_ms();
    ac_menu();
    if (send) ac_send();
    return true;
}
static void ac_tick(uint32_t now) {
    irui_tick(now);
    if (s_ac_dirty && now - s_ac_at > 1500) ac_save();
}
static const App APP_AC = {"ir.ac", "AC", 5, ac_enter, ac_leave, ac_key, ac_tick, false, 50};

// ======================= SLEEP TIMER =======================
enum { SL_SET, SL_RUN, SL_DONE };
static int s_sl_state, s_sl_min = 30;
static uint32_t s_sl_start, s_sl_end, s_sl_last_draw;
static lv_obj_t* s_sl_body;

static void sl_grid(int y, int elapsed_cells, bool running) {
    int x0 = (SCR_W - (5 * 11 + 4 * 3)) / 2;
    for (int i = 0; i < 25; i++) {
        int x = x0 + (i % 5) * 14, yy = y + (i / 5) * 14;
        if (running && i < elapsed_cells) ui_rect(s_sl_body, x, yy, 11, 11, P.ink);
        else if (running && i == elapsed_cells) ui_rect(s_sl_body, x, yy, 11, 11, P.orange);
        else ui_box(s_sl_body, x, yy, 11, 11, P.ink);
    }
}
static void sl_draw() {
    lv_obj_clean(s_sl_body);
    const Brand& b = ir_tv(ir_room_cfg("tv", 0));
    IrCode c;
    bool has = ir_key_code(b.keys[TK_POWER], c);
    ui_text(s_sl_body, 4, 6, "TV", S11, P.soft);
    ui_text_r(s_sl_body, SCR_W - 4, 6, irui_trunc(b.name, 13), S11, P.ink);
    if (s_sl_state == SL_SET) {
        int w = s_sl_min >= 100 ? 84 : s_sl_min >= 10 ? 56 : 28;
        ui_text(s_sl_body, 4, 22, fmt("%d", s_sl_min), S44, P.ink);
        ui_text(s_sl_body, 4 + w + 3, 44, "MIN", S22, P.ink);
        ui_dash(s_sl_body, 4, 72, SCR_W - 8);
        sl_grid(80, 0, false);
        ui_text(s_sl_body, 4, 154, has ? "THEN POWER, ONCE" : "BRAND HAS NO POWER", S11, P.soft);
        irui_room_line(s_sl_body, 170);
        ui_keys("START", false, "+5", false);
    } else if (s_sl_state == SL_RUN) {
        uint32_t now = now_ms();
        int32_t left = (int32_t)(s_sl_end - now); if (left < 0) left = 0;
        int ls = (left + 999) / 1000, m = ls / 60, sec = ls % 60;
        int w = m >= 100 ? 84 : m >= 10 ? 56 : 28;
        ui_text(s_sl_body, 4, 22, fmt("%d", m), S44, P.ink);
        ui_text(s_sl_body, 4 + w + 3, 44, fmt(":%02d", sec), S22, P.ink);
        ui_dash(s_sl_body, 4, 72, SCR_W - 8);
        uint32_t total = s_sl_end - s_sl_start;
        int cells = total ? (int)((uint64_t)(now - s_sl_start) * 25 / total) : 0;
        if (cells > 24) cells = 24;
        sl_grid(80, cells, true);
        ui_text(s_sl_body, 4, 154, "THEN POWER, ONCE", S11, P.soft);
        irui_room_line(s_sl_body, 170);
        ui_keys("CANCEL", true, "+5", false);
    } else {
        ui_text(s_sl_body, 4, 26, "SENT", S22, P.ink);
        ui_text(s_sl_body, 4, 52, "POWER", S22, P.ink);
        ui_text(s_sl_body, 4, 84, has ? "GOOD NIGHT" : "NO POWER CODE", S11, P.soft);
        irui_room_line(s_sl_body, 170);
        ui_keys("AGAIN", false, "", false);
    }
}
static void sl_enter(lv_obj_t* root) {
    s_sl_state = SL_SET;
    s_sl_min = cfg_get_int("ir_sleep", 30);
    if (s_sl_min < 5 || s_sl_min > 120) s_sl_min = 30;
    irui_title(root, "SLEEP TIMER", "");
    s_sl_body = ui_body(root);
    ir_tx_hold(true);
    sl_draw();
}
static void sl_leave() { s_sl_state = SL_SET; ir_tx_hold(false); }
static bool sl_key(Key k) {
    if (s_sl_state == SL_SET) {
        if (k == K_B_TAP) { s_sl_min = s_sl_min >= 120 ? 5 : s_sl_min + 5; sl_draw(); return true; }
        if (k == K_A_TAP) {
            cfg_set_int("ir_sleep", s_sl_min);
            s_sl_start = now_ms();
            s_sl_end = s_sl_start + (uint32_t)s_sl_min * 60000u;
            s_sl_state = SL_RUN;
            sl_draw();
            return true;
        }
        return false;
    }
    if (s_sl_state == SL_RUN) {
        if (k == K_A_HOLD) { s_sl_state = SL_SET; irui_note("CANCELLED"); sl_draw(); return true; }
        if (k == K_B_TAP) {
            if (s_sl_end - now_ms() < 115u * 60000u) s_sl_end += 5 * 60000u;
            sl_draw();
            return true;
        }
        return false;
    }
    if (k == K_A_TAP) { s_sl_state = SL_SET; sl_draw(); return true; }
    return false;
}
static void sl_tick(uint32_t now) {
    irui_tick(now);
    if (s_sl_state != SL_RUN) return;
    if ((int32_t)(now - s_sl_end) >= 0) {
        IrCode c;
        if (ir_key_code(ir_tv(ir_room_cfg("tv", 0)).keys[TK_POWER], c)) send_code(c);
        printf("#EVT IR SLEEP_FIRED\n");
        s_sl_state = SL_DONE;
        sl_draw();
        return;
    }
    if (now - s_sl_last_draw >= 1000) { s_sl_last_draw = now; sl_draw(); }
}
static const App APP_SLEEP = {"ir.sleep", "SLEEP TIMER", 5, sl_enter, sl_leave, sl_key, sl_tick, false, 50};

// ======================= ROOMS =======================
static const char* const ROOM_PRESETS[] = {"LIVING", "BEDROOM", "KITCHEN", "OFFICE", "HOTEL", "GUEST", "KIDS",
                                           "STUDIO", "PARENTS", "CABIN", "GARAGE", "MEETING"};
static Menu s_rm;
static char s_rnames[IR_MAX_ROOMS][IR_ROOM_LEN];
static int s_rn, s_pick = -1;
static lv_obj_t* s_rbody;

static void rooms_keys() {
    if (s_pick >= 0) { ui_keys("SAVE", false, "NAME", false); return; }
    ui_keys(s_rm.sel < s_rn ? "USE" : (s_rn < IR_MAX_ROOMS ? "ADD" : ""), false, "NEXT", false);
}
static void rooms_draw() {
    lv_obj_clean(s_rbody);
    if (s_pick >= 0) {
        ui_text(s_rbody, 4, 8, "NEW ROOM NAME", S11, P.soft);
        lv_obj_t* b = ui_box(s_rbody, 4, 26, SCR_W - 8, 32, P.ink, 0);
        char nm[IR_ROOM_LEN];
        // add a number if the preset already exists
        strlcpy(nm, ROOM_PRESETS[s_pick], sizeof nm);
        for (int k = 2; k < 10; k++) {
            bool dup = false;
            for (int i = 0; i < s_rn; i++) if (!strcmp(s_rnames[i], nm)) dup = true;
            if (!dup) break;
            snprintf(nm, sizeof nm, "%s %d", ROOM_PRESETS[s_pick], k);
        }
        ui_text(b, 4, 4, irui_trunc(nm, 8), S22, P.ink);
        ui_text(s_rbody, 4, 66, fmt("%d/%d", s_pick + 1, (int)(sizeof ROOM_PRESETS / sizeof ROOM_PRESETS[0])), S11, P.soft);
        ui_text(s_rbody, 4, 90, "B: NEXT NAME", S11, P.soft);
        ui_text(s_rbody, 4, 104, "SERIAL IR ROOM ADD", S11, P.soft);
        ui_text(s_rbody, 4, 118, "FOR ANY NAME", S11, P.soft);
        rooms_keys();
        return;
    }
    s_rn = ir_rooms(s_rnames);
    int act = ir_room_active();
    int sel = s_rm.sel;
    s_rm = Menu();
    menu_build(s_rm, s_rbody, 0, 9 * 19, 19);
    for (int i = 0; i < s_rn; i++) menu_set(s_rm, i, s_rnames[i], i == act ? "ACTIVE" : "");
    if (s_rn < IR_MAX_ROOMS) menu_set(s_rm, s_rn, "+ ADD ROOM", "");
    s_rm.sel = sel < s_rm.count ? sel : 0;
    menu_render(s_rm);
    irui_sub(fmt("%d", s_rn));
    rooms_keys();
}
static void rooms_enter(lv_obj_t* root) {
    s_pick = -1;
    s_rm = Menu();
    irui_title(root, "ROOMS", "");
    s_rbody = ui_body(root);
    s_rm.sel = ir_room_active();
    rooms_draw();
}
static bool rooms_key(Key k) {
    int np = sizeof ROOM_PRESETS / sizeof ROOM_PRESETS[0];
    if (s_pick >= 0) {
        if (k == K_B_TAP) { s_pick = (s_pick + 1) % np; rooms_draw(); return true; }
        if (k == K_A_TAP) {
            char nm[IR_ROOM_LEN];
            strlcpy(nm, ROOM_PRESETS[s_pick], sizeof nm);
            for (int n = 2; n < 10 && !ir_room_add(nm); n++) snprintf(nm, sizeof nm, "%s %d", ROOM_PRESETS[s_pick], n);
            s_pick = -1;
            rooms_draw();
            irui_note("ADDED");
            return true;
        }
        return false;
    }
    if (k == K_B_TAP) { menu_next(s_rm); rooms_keys(); return true; }
    if (k == K_A_TAP) {
        if (s_rm.sel < s_rn) {
            ir_room_set_active(s_rm.sel);
            g_dirty_status = true;
            rooms_draw();
            irui_note("ACTIVE");
        } else if (s_rn < IR_MAX_ROOMS) {
            s_pick = 0;
            rooms_draw();
        }
        return true;
    }
    return false;
}
static void rooms_tick(uint32_t now) { irui_tick(now); }
static const App APP_ROOMS = {"ir.rooms", "ROOMS", 5, rooms_enter, nullptr, rooms_key, rooms_tick, false, 50};

// ======================= CLI =======================
static bool parse_u(const char* s, uint32_t* v) {
    char* e; unsigned long x = strtoul(s, &e, 0);
    if (e == s || *e) return false;
    *v = (uint32_t)x;
    return true;
}
static void cli_send_code(const IrCode& c) {
    if (ir_send_code(c)) printf("sent %s addr=0x%lX cmd=0x%lX\n", ir_proto_name(c.proto), (unsigned long)c.addr, (unsigned long)c.cmd);
    else printf("ERR send failed\n");
}
static void c_ls() {
    char rooms[IR_MAX_ROOMS][IR_ROOM_LEN];
    int n = ir_rooms(rooms), a = ir_room_active();
    printf("rooms:");
    for (int i = 0; i < n; i++) printf(" %d:%s%s", i, rooms[i], i == a ? "*" : "");
    printf("\n");
    int acv = ir_room_cfg("ac", -1);
    printf("tv=%s (%d/%d) pj=%s ac=", ir_tv(ir_room_cfg("tv", 0)).name, ir_room_cfg("tv", 0) + 1, ir_tv_count(),
           ir_pj(ir_room_cfg("pj", 0)).name);
    if (acv < 0) printf("default\n");
    else printf("%s %s %s %d %s\n", ac_proto_name((acv & 0xF) % AC_COUNT), (acv >> 4) & 1 ? "on" : "off",
                ac_mode_name(((acv >> 8) & 0xF) % ACM_COUNT), (acv >> 12) & 0xFF, ac_fan_name(((acv >> 20) & 0xF) % ACF_COUNT));
    static char names[48][IR_NAME_LEN];
    int nc = ir_code_list(names, 48);
    printf("codes in %s: %d\n", ir_room_name(), nc);
    static IrFrame f;
    for (int i = 0; i < nc; i++) {
        IrCode c;
        if (ir_code_load(names[i], f, &c)) {
            if (c.proto == IRP_RAW) printf("  %-8s RAW n=%d khz=%d\n", names[i], f.n, f.khz);
            else printf("  %-8s %s addr=0x%lX cmd=0x%lX\n", names[i], ir_proto_name(c.proto), (unsigned long)c.addr, (unsigned long)c.cmd);
        } else printf("  %-8s (unreadable)\n", names[i]);
    }
    static char mn[IR_MAX_MACROS][IR_NAME_LEN], mb[IR_MAX_MACROS][IR_MACRO_LEN];
    int nm = ir_macro_list(mn, mb, IR_MAX_MACROS);
    printf("macros: %d\n", nm);
    for (int i = 0; i < nm; i++) printf("  %s: %s\n", mn[i], mb[i]);
}
static void join(char* out, size_t len, int argc, char** argv, int from, bool underscores) {
    out[0] = 0;
    for (int i = from; i < argc; i++) { if (i > from) strlcat(out, " ", len); strlcat(out, argv[i], len); }
    if (underscores) for (char* p = out; *p; p++) if (*p == '_') *p = ' ';
}
static void c_ir(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "send")) {
        if (argc == 3 || (argc == 4 && ir_proto_parse(argv[2]) == IRP_NEC)) {
            uint32_t v;
            if (parse_u(argv[argc - 1], &v) && v > 0xFFFF) { cli_send_code(ir_nec32(v)); return; }
        }
        if (argc < 5) { printf("usage: ir send <proto> <addr> <cmd>  |  ir send nec <32-bit msb-first>\n"); return; }
        int p = ir_proto_parse(argv[2]);
        uint32_t a, c;
        if (p <= 0 || p >= IRP_PDIST || !parse_u(argv[3], &a) || !parse_u(argv[4], &c)) {
            printf("ERR protos: nec necext nec48 samsung sony12 sony15 sony20 rc5 rc6 panasonic coolix\n");
            return;
        }
        cli_send_code(IrCode{(uint8_t)p, a, c});
        return;
    }
    if (!strcmp(sub, "raw")) {
        if (argc < 3) { printf("usage: ir raw <us,us,...> [khz]   (mark first; signs optional)\n"); return; }
        static IrFrame f;
        f.n = 0; f.khz = 38;
        int last = argc - 1;
        uint32_t khz;
        if (argc > 3 && !strchr(argv[last], ',') && parse_u(argv[last], &khz) && khz >= 20 && khz <= 60) { f.khz = (uint16_t)khz; last--; }
        for (int i = 2; i <= last; i++) {
            for (char* p = argv[i]; *p && f.n < IR_MAX_DUR;) {
                char* e; long v = strtol(p, &e, 10);
                if (e == p) { p++; continue; }
                if (v) {
                    long a = labs(v);
                    f.d[f.n] = (f.n % 2) ? -a : a;
                    f.n++;
                }
                p = e;
            }
        }
        if (!f.n) { printf("ERR no timings\n"); return; }
        printf(ir_send_frame(f) ? "sent RAW n=%d khz=%d\n" : "ERR send failed n=%d khz=%d\n", f.n, f.khz);
        return;
    }
    if (!strcmp(sub, "rx")) {
        int s = argc > 2 ? atoi(argv[2]) : 10;
        if (s < 1) s = 1;
        if (s > 600) s = 600;
        bool raw = argc > 3 && !strcmp(argv[3], "raw");
        ir_rx_cli_for((uint32_t)s * 1000, raw);
        printf("rx %ds%s: frames print as #EVT IR ..., then #EVT IR RX_DONE\n", s, raw ? " +raw" : "");
        return;
    }
    if (!strcmp(sub, "ls")) { c_ls(); return; }
    if (!strcmp(sub, "tv") || !strcmp(sub, "pj")) {
        bool pj = sub[0] == 'p';
        if (argc < 3) { printf("usage: ir %s <KEY>\n", sub); return; }
        char k[16]; strlcpy(k, argv[2], sizeof k);
        for (char* p = k; *p; p++) *p = (char)toupper((unsigned char)*p);
        int key = pj ? ir_pj_key(k) : ir_tv_key(k);
        if (key < 0) { printf("ERR keys: %s\n", pj ? "POWER OFF INPUT BLANK FREEZE" : "POWER MUTE VOL+ CH+ INPUT VOL- CH- MENU OK"); return; }
        const Brand& b = pj ? ir_pj(ir_room_cfg("pj", 0)) : ir_tv(ir_room_cfg("tv", 0));
        IrCode c;
        if (!ir_key_code(b.keys[key], c)) { printf("ERR %s has no %s code\n", b.name, k); return; }
        cli_send_code(c);
        return;
    }
    if (!strcmp(sub, "brand")) {
        if (argc < 3) { printf("usage: ir brand tv|pj [n]\n"); return; }
        bool pj = !strcmp(argv[2], "pj");
        int cnt = pj ? ir_pj_count() : ir_tv_count();
        if (argc > 3) {
            int n = atoi(argv[3]) - 1;
            if (n < 0 || n >= cnt) { printf("ERR 1..%d\n", cnt); return; }
            ir_room_cfg_set(pj ? "pj" : "tv", n);
            g_dirty_status = true;
        }
        int cur = ir_room_cfg(pj ? "pj" : "tv", 0);
        for (int i = 0; i < cnt; i++) printf("%s%2d %s\n", i == cur ? "*" : " ", i + 1, pj ? ir_pj(i).name : ir_tv(i).name);
        return;
    }
    if (!strcmp(sub, "ac")) {
        if (argc < 7) { printf("usage: ir ac <coolix|daikin|mitsubishi|gree> <on|off> <cool|heat|dry|fan|auto> <temp> <auto|low|med|high>\n"); return; }
        AcState s{};
        int i;
        for (i = 0; i < AC_COUNT; i++) if (!strncasecmp(argv[2], ac_proto_name(i), 3)) break;
        if (i == AC_COUNT) { printf("ERR proto\n"); return; }
        s.proto = (uint8_t)i;
        s.power = !strcasecmp(argv[3], "on");
        for (i = 0; i < ACM_COUNT; i++) if (!strcasecmp(argv[4], ac_mode_name(i))) break;
        if (i == ACM_COUNT) { printf("ERR mode\n"); return; }
        s.mode = (uint8_t)i;
        s.temp = (uint8_t)atoi(argv[5]);
        for (i = 0; i < ACF_COUNT; i++) if (!strcasecmp(argv[6], ac_fan_name(i))) break;
        if (i == ACF_COUNT) { printf("ERR fan\n"); return; }
        s.fan = (uint8_t)i;
        uint8_t b[36]; int n = ac_state_bytes(s, b);
        printf("state ");
        for (int k = 0; k < n; k++) printf("%02X", b[k]);
        printf("\n");
        static IrFrame f;
        printf(ac_encode(s, f) && ir_send_frame(f) ? "sent %s n=%d\n" : "ERR send %s n=%d\n", ac_proto_name(s.proto), f.n);
        return;
    }
    if (!strcmp(sub, "room")) {
        if (argc >= 4 && !strcmp(argv[2], "use")) {
            int n = atoi(argv[3]); char r[IR_MAX_ROOMS][IR_ROOM_LEN];
            if (n < 0 || n >= ir_rooms(r)) { printf("ERR index\n"); return; }
            ir_room_set_active(n); g_dirty_status = true;
        } else if (argc >= 4 && !strcmp(argv[2], "add")) {
            char nm[48]; join(nm, sizeof nm, argc, argv, 3, true);
            if (!ir_room_add(nm)) { printf("ERR add (full, empty or duplicate)\n"); return; }
        } else if (argc >= 4 && !strcmp(argv[2], "rm")) {
            if (!ir_room_remove(atoi(argv[3]))) { printf("ERR rm (index, or last room)\n"); return; }
            g_dirty_status = true;
        } else if (argc > 2) { printf("usage: ir room [use N | add NAME | rm N]\n"); return; }
        char r[IR_MAX_ROOMS][IR_ROOM_LEN];
        int n = ir_rooms(r), a = ir_room_active();
        for (int i = 0; i < n; i++) printf("%s%d %s\n", i == a ? "*" : " ", i, r[i]);
        return;
    }
    if (!strcmp(sub, "save")) {
        if (argc < 6) { printf("usage: ir save <NAME> <proto> <addr> <cmd>\n"); return; }
        int p = ir_proto_parse(argv[3]); uint32_t a, c;
        if (p <= 0 || p >= IRP_PDIST || !parse_u(argv[4], &a) || !parse_u(argv[5], &c)) { printf("ERR args\n"); return; }
        char nm[IR_NAME_LEN]; strlcpy(nm, argv[2], sizeof nm);
        for (char* q = nm; *q; q++) *q = (char)toupper((unsigned char)*q);
        printf(ir_code_save(nm, IrCode{(uint8_t)p, a, c}, nullptr, 0, 0) ? "saved %s in %s\n" : "ERR save %s %s\n", nm, ir_room_name());
        return;
    }
    if (!strcmp(sub, "play")) {
        if (argc < 3) { printf("usage: ir play <NAME>\n"); return; }
        static IrFrame f; IrCode c;
        char nm[IR_NAME_LEN]; strlcpy(nm, argv[2], sizeof nm);
        for (char* q = nm; *q; q++) *q = (char)toupper((unsigned char)*q);
        if (!ir_code_load(nm, f, &c)) { printf("ERR no code %s in %s\n", nm, ir_room_name()); return; }
        printf(ir_send_frame(f) ? "sent %s n=%d\n" : "ERR send %s n=%d\n", nm, f.n);
        return;
    }
    if (!strcmp(sub, "rm")) {
        if (argc < 3) { printf("usage: ir rm <NAME>\n"); return; }
        char nm[IR_NAME_LEN]; strlcpy(nm, argv[2], sizeof nm);
        for (char* q = nm; *q; q++) *q = (char)toupper((unsigned char)*q);
        printf(ir_code_remove(nm) ? "removed %s\n" : "ERR no code %s\n", nm);
        return;
    }
    if (!strcmp(sub, "macro")) {
        if (argc >= 3 && !strcmp(argv[2], "ls")) { c_ls(); return; }
        if (argc >= 4 && !strcmp(argv[2], "rm")) { char nm[48]; join(nm, sizeof nm, argc, argv, 3, true); printf(ir_macro_remove(nm) ? "ok\n" : "ERR no macro\n"); return; }
        if (argc >= 5 && !strcmp(argv[2], "add")) {
            char all[IR_MACRO_LEN + 32]; join(all, sizeof all, argc, argv, 3, false);
            char* colon = strchr(all, ':');
            if (!colon) { printf("ERR use: ir macro add NAME: step; step   (_ = space)\n"); return; }
            *colon = 0;
            char* body = colon + 1;
            for (char* p = body; *p; p++) if (*p == '_') *p = ' ';
            for (char* p = all; *p; p++) if (*p == '_') *p = ' ';
            printf(ir_macro_add(all, body) ? "ok\n" : "ERR bad macro (steps: tv KEY [xN]; pj KEY; code NAME; wait MS)\n");
            return;
        }
        printf("usage: ir macro ls | add NAME: steps | rm NAME\n");
        return;
    }
    printf("usage: ir send <proto> <addr> <cmd> | raw <us,..> [khz] | rx <s> [raw] | ls | tv <KEY> | pj <KEY>\n"
           "       brand tv|pj [n] | ac <proto> <on|off> <mode> <temp> <fan> | room [use|add|rm]\n"
           "       save <NAME> <proto> <addr> <cmd> | play <NAME> | rm <NAME> | macro ls|add|rm\n");
}

// ======================= registration =======================
static const char* ir_info() { return ir_tv(ir_room_cfg("tv", 0)).sh; }

void ir_apps_register() {
    modules_add_child(5, &APP_TV);
    modules_add_child(5, &APP_AC);
    modules_add_child(5, &APP_PJ);
    ir_learn_register();   // LEARN, DECODER, TIMING, MACROS
    modules_add_child(5, &APP_SLEEP);
    modules_add_child(5, &APP_ROOMS);
    modules_set_info(5, ir_info);
    cli_register("ir", c_ir, "ir send|raw|rx|ls|tv|pj|brand|ac|room|save|play|rm|macro");
}
