// 07 UTILS: CLOCK, STOPWATCH, TIMER, POMODORO, ALARM.
// Stopwatch / timer / pomodoro / alarm keep their state in statics as timestamps, so they keep
// running after you leave; utils_time_bg_due() (polled at 1 Hz from a global lv_timer) reopens
// the app when a timer, pomodoro phase or alarm fires.
#include "utils_common.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>

static const char* DOW[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char* MON[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

// ---------------- ring (beep + screen flash) ----------------
struct Flash { lv_obj_t* o = nullptr; lv_obj_t* word = nullptr; lv_obj_t* line = nullptr; int last_beep = -1; };
static void flash_build(Flash& f, lv_obj_t* body, const char* word) {
    f.o = ui_rect(body, 0, 0, SCR_W, 191, P.ink);
    f.word = ui_text(f.o, 4, 62, word, S22, P.paper);
    f.line = ui_text(f.o, 4, 90, "", S11, P.paper);
    lv_obj_add_flag(f.o, LV_OBJ_FLAG_HIDDEN);
    f.last_beep = -1;
}
// Three short beeps per ~1 s, flash at 4 Hz. `since` = ms since the ring started.
static void flash_step(Flash& f, uint32_t since, float hz = 2400) {
    int idx = (int)(since / 150);
    if (idx != f.last_beep) { f.last_beep = idx; if (idx % 7 < 3) u_beep(hz, 90); }
    if (f.o) {
        bool on = ((since / 250) & 1) == 0;
        if (on) lv_obj_clear_flag(f.o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(f.o, LV_OBJ_FLAG_HIDDEN);
    }
}
static void flash_off(Flash& f) { if (f.o) lv_obj_add_flag(f.o, LV_OBJ_FLAG_HIDDEN); }

static const char* hhmm_in(uint32_t ms_from_now) {
    struct tm tm;
    if (!u_local(&tm, 0)) return "--:--";
    time_t t = u_epoch() + u_tz() * 60 + (ms_from_now + 500) / 1000;
    gmtime_r(&t, &tm);
    return fmt("%02d:%02d", tm.tm_hour, tm.tm_min);
}
static void mmss(uint32_t ms, char* big, char* small) {
    uint32_t s = (ms + 999) / 1000;   // count down shows ceiling
    uint32_t m = s / 60;
    if (m > 99) m = 99;
    sprintf(big, "%02u", (unsigned)m);
    sprintf(small, ":%02u", (unsigned)(s % 60));
}

// =====================================================================
// CLOCK
// =====================================================================
static struct {
    BigPair bp; lv_obj_t *lab, *ampm, *sec, *date, *zn[4], *zo[4], *zt[4], *mark;
    int last_sec = -1;
} ck;
static int ck_zone = 0;   // which zone is shown big: 0 home, 1 tz2, 2 tz3

struct Zone { int off; char name[8]; };
// tz2/tz3/clk12 are read from NVS on enter only (ck_load); home tz comes from the u_tz() cache.
static Zone s_zc[3];
static int s_clk12 = -1;
static void ck_load() {
    s_zc[1].off = cfg_get_int("tz2", 180); if (!cfg_get("tz2n", s_zc[1].name, sizeof s_zc[1].name)) strcpy(s_zc[1].name, "IST");
    s_zc[2].off = cfg_get_int("tz3", -300); if (!cfg_get("tz3n", s_zc[2].name, sizeof s_zc[2].name)) strcpy(s_zc[2].name, "NYC");
    for (int i = 1; i < 3; i++) s_zc[i].name[5] = 0;   // keep the column tidy
    s_clk12 = cfg_get_int("clk12", 0);
}
static void zones(Zone z[4]) {
    if (s_clk12 < 0) ck_load();
    z[0].off = u_tz(); strcpy(z[0].name, "HOME");
    z[1] = s_zc[1]; z[2] = s_zc[2];
    z[3].off = 0; strcpy(z[3].name, "UTC");
}
static void ck_render(bool force) {
    struct tm tm;
    bool ok = u_local(&tm, 0);
    if (!force && tm.tm_sec == ck.last_sec) return;
    ck.last_sec = tm.tm_sec;
    Zone z[4]; zones(z);
    bool h12 = s_clk12 > 0;
    struct tm bt;
    u_local(&bt, z[ck_zone].off, false);
    ui_set_textf(ck.lab, "%s UTC%s", z[ck_zone].name, z[ck_zone].off ? u_off_str(z[ck_zone].off) : "");
    if (!ok) {
        u_bigpair_set(ck.bp, "--", ":--");
        ui_set_text(ck.sec, ""); ui_set_text(ck.ampm, "");
        ui_set_text(ck.date, "TIME NOT SET");
    } else {
        int h = bt.tm_hour;
        if (h12) { h = h % 12; if (!h) h = 12; }
        u_bigpair_set(ck.bp, fmt("%02d", h), fmt(":%02d", bt.tm_min));
        ui_set_textf(ck.sec, ":%02d", bt.tm_sec);
        ui_set_text(ck.ampm, h12 ? (bt.tm_hour < 12 ? "AM" : "PM") : "");
        ui_set_textf(ck.date, "%s %02d %s %d", DOW[bt.tm_wday], bt.tm_mday, MON[bt.tm_mon], bt.tm_year + 1900);
    }
    for (int i = 0; i < 4; i++) {
        struct tm zt; u_local(&zt, z[i].off, false);
        ui_set_text(ck.zn[i], z[i].name);
        ui_set_text(ck.zo[i], i == 0 ? u_off_str(z[0].off) : u_off_str(z[i].off - z[0].off));
        if (!ok) ui_set_text(ck.zt[i], "--:--");
        else {
            int h = zt.tm_hour;
            if (h12) { h = h % 12; if (!h) h = 12; }
            ui_set_textf(ck.zt[i], "%02d:%02d", h, zt.tm_min);
        }
    }
    lv_obj_set_pos(ck.mark, 0, 99 + ck_zone * 16);
}
static void ck_keys() { ui_keys(s_clk12 > 0 ? "24H" : "12H", false, "ZONE", false); }
static void ck_enter(lv_obj_t* root) {
    u_tz_reload(); ck_load();
    ui_title(root, U_MOD, "CLOCK", "ZONES 3");
    lv_obj_t* b = ui_body(root);
    ck.lab = ui_text(b, 4, 7, "", S11, P.soft);
    ck.ampm = ui_text_r(b, U_R, 7, "", S11, P.soft);
    u_bigpair_build(ck.bp, b, 4, 22);
    ck.sec = ui_text(b, 4 + 56 + 2 + 42 + 2, 22 + 30, "", S11, P.soft);
    ck.date = ui_text(b, 4, 73, "", S11, P.ink);
    ui_dash(b, 4, 91, SCR_W - 8);
    ck.mark = ui_rect(b, 0, 99, 2, 11, P.orange);
    ui_text(b, 4, 168, "OFFSETS VS HOME", S11, P.soft);
    for (int i = 0; i < 4; i++) {
        int y = 99 + i * 16;
        ck.zn[i] = ui_text(b, 4, y, "", S11, P.ink);
        ck.zo[i] = ui_text(b, 46, y, "", S11, P.soft);
        ck.zt[i] = ui_text_r(b, U_R, y, "", S11, P.ink);
    }
    ck.last_sec = -1;
    ck_render(true);
    ck_keys();
}
static bool ck_key(Key k) {
    if (k == K_A_TAP) { s_clk12 = s_clk12 > 0 ? 0 : 1; cfg_set_int("clk12", s_clk12); ck_keys(); ck_render(true); return true; }
    if (k == K_B_TAP) { ck_zone = (ck_zone + 1) % 3; ck_render(true); return true; }
    return false;
}
static void ck_tick(uint32_t) { ck_render(false); }
void st_clock() {
    struct tm tm; bool ok = u_local(&tm, 0);
    printf("#EVT utils.clock valid=%d local=%02d:%02d:%02d zone=%d h12=%d tz=%d tz2=%d tz3=%d\n", ok, tm.tm_hour, tm.tm_min,
           tm.tm_sec, ck_zone, cfg_get_int("clk12", 0), tz_offset_min(), cfg_get_int("tz2", 180), cfg_get_int("tz3", -300));
}
const App UAPP_CLOCK = {"utils.clock", "CLOCK", U_MOD, ck_enter, nullptr, ck_key, ck_tick, false, 200};

// =====================================================================
// STOPWATCH
// =====================================================================
#define SW_LAPS 30
static struct { bool run = false; uint32_t t0 = 0, acc = 0; uint32_t lap[SW_LAPS], split[SW_LAPS]; int nlaps = 0; } sw;
static struct { BigPair bp; lv_obj_t *cs, *lab, *right, *list; int off = 0; } swu;
static uint32_t sw_elapsed() { return sw.run ? u_ms() - sw.t0 : sw.acc; }
static const char* sw_fmt(uint32_t ms) {
    uint32_t cs = ms / 10, s = cs / 100, m = s / 60;
    if (m > 99) return fmt("%uh%02u", (unsigned)(m / 60), (unsigned)(m % 60));
    return fmt("%02u:%02u.%02u", (unsigned)m, (unsigned)(s % 60), (unsigned)(cs % 100));
}
static uint32_t sw_lap_total(int i) { return sw.lap[i % SW_LAPS]; }   // lap i (0-based, absolute)
static void sw_render_laps() {
    lv_obj_clean(swu.list);
    int first = sw.nlaps > SW_LAPS ? sw.nlaps - SW_LAPS : 0;
    if (!sw.nlaps) { ui_text(swu.list, 4, 0, sw.run ? "B: LAP" : "NO LAPS", S11, P.soft); return; }
    // newest first, 6 rows a page
    int top = sw.nlaps - 1 - swu.off;
    for (int r = 0; r < 6; r++) {
        int i = top - r;
        if (i < first) break;
        uint32_t tot = sw_lap_total(i);
        int y = r * 16;
        ui_text(swu.list, 4, y, fmt("L%d", i + 1), S11, P.soft);
        ui_text(swu.list, 32, y, sw_fmt(sw.split[i % SW_LAPS]), S11, P.ink);
        uint32_t s = tot / 1000;
        ui_text_r(swu.list, U_R, y, s >= 6000 ? fmt("%uh%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60)) : fmt("%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)), S11, P.soft);
    }
}
static void sw_keys() {
    if (sw.run) ui_keys("STOP", false, "LAP", false);
    else if (sw_elapsed() > 0) ui_keys("RESET", true, sw.nlaps > 6 ? "LAPS" : "", false);
    else ui_keys("START", false, "", false);
}
static void sw_render() {
    uint32_t e = sw_elapsed(), cs = e / 10, s = cs / 100, m = s / 60;
    if (m >= 100) {
        u_bigpair_set(swu.bp, fmt("%u", (unsigned)(m / 60)), fmt(":%02u:%02u", (unsigned)(m % 60), (unsigned)(s % 60)));
        ui_set_text(swu.cs, "");
    } else {
        u_bigpair_set(swu.bp, fmt("%02u", (unsigned)m), fmt(":%02u", (unsigned)(s % 60)));
        ui_set_textf(swu.cs, ".%02u", (unsigned)(cs % 100));
    }
    ui_set_text(swu.lab, sw.run ? "RUNNING" : e ? "STOPPED" : "READY");
    ui_set_text(swu.right, sw.nlaps ? fmt("LAPS %d", sw.nlaps) : "");
}
static void sw_enter(lv_obj_t* root) {
    ui_title(root, U_MOD, "STOPWATCH", "");
    lv_obj_t* b = ui_body(root);
    swu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    swu.right = ui_text_r(b, U_R, 7, "", S11, P.soft);
    u_bigpair_build(swu.bp, b, 4, 22);
    swu.cs = ui_text(b, 4 + 56 + 2 + 42 + 2, 22 + 30, "", S11, P.ink);
    ui_dash(b, 4, 77, SCR_W - 8);
    swu.list = ui_rect(b, 0, 85, SCR_W, 100, P.paper);
    swu.off = 0;
    sw_render(); sw_render_laps(); sw_keys();
}
static bool sw_key(Key k) {
    if (k == K_A_TAP) {
        if (sw.run) { sw.acc = u_ms() - sw.t0; sw.run = false; }
        else { sw.t0 = u_ms() - sw.acc; sw.run = true; }
        swu.off = 0;
        sw_render(); sw_render_laps(); sw_keys(); return true;
    }
    if (k == K_A_HOLD) { sw.run = false; sw.acc = 0; sw.nlaps = 0; swu.off = 0; sw_render(); sw_render_laps(); sw_keys(); return true; }
    if (k == K_B_TAP) {
        if (sw.run) {
            uint32_t e = sw_elapsed(), prev = sw.nlaps ? sw_lap_total(sw.nlaps - 1) : 0;
            sw.lap[sw.nlaps % SW_LAPS] = e; sw.split[sw.nlaps % SW_LAPS] = e - prev; sw.nlaps++; swu.off = 0;
        } else {
            int avail = sw.nlaps < SW_LAPS ? sw.nlaps : SW_LAPS;
            if (avail <= 6) return k == K_B_TAP;
            swu.off += 6; if (swu.off >= avail) swu.off = 0;
        }
        sw_render(); sw_render_laps(); sw_keys(); return true;
    }
    return false;
}
static void sw_tick(uint32_t) { if (sw.run) sw_render(); }
void st_stopwatch() {
    printf("#EVT utils.stopwatch run=%d ms=%lu laps=%d last=%lu\n", sw.run, (unsigned long)sw_elapsed(), sw.nlaps,
           (unsigned long)(sw.nlaps ? sw_lap_total(sw.nlaps - 1) : 0));
}
const App UAPP_STOPWATCH = {"utils.stopwatch", "STOPWATCH", U_MOD, sw_enter, nullptr, sw_key, sw_tick, false, 47};

// =====================================================================
// TIMER (25 cells, B steps through presets before start, A hold reset)
// =====================================================================
enum TS : uint8_t { T_IDLE, T_RUN, T_PAUSE, T_RING };
static struct { TS st = T_IDLE; int min = -1; uint32_t end = 0, left = 0, total = 0, ring0 = 0; bool pending = false; } tm_;
// last-drawn values: timer_render returns early when none changed (reset in timer_enter)
static struct { BigPair bp; lv_obj_t *lab, *ends, *then; Cells cells; Flash fl; int st, secs, filled, total_min, minute; } tu;
static const int T_PRESETS[] = {1, 2, 3, 5, 10, 15, 20, 25, 30, 45, 60, 90};

static int timer_min() {
    if (tm_.min < 0) { tm_.min = cfg_get_int("timer_min", 5); if (tm_.min < 1 || tm_.min > 99) tm_.min = 5; }
    return tm_.min;
}
static uint32_t timer_left() {
    if (tm_.st == T_RUN) { int32_t d = (int32_t)(tm_.end - u_ms()); return d > 0 ? d : 0; }
    if (tm_.st == T_PAUSE) return tm_.left;
    if (tm_.st == T_RING) return 0;
    return timer_min() * 60000u;
}
static void timer_update() {   // state transitions, safe from bg and tick
    if (tm_.st == T_RUN && (int32_t)(u_ms() - tm_.end) >= 0) { tm_.st = T_RING; tm_.ring0 = u_ms(); tm_.pending = true; printf("#EVT utils.timer done\n"); }
    if (tm_.st == T_RING && u_ms() - tm_.ring0 > 60000) { tm_.st = T_IDLE; tm_.pending = false; }
}
static void timer_keys() {
    switch (tm_.st) {
        case T_IDLE: ui_keys("START", false, "PRESET", false); break;
        case T_RUN: ui_keys("RESET", true, "PAUSE", false); break;
        case T_PAUSE: ui_keys("RESET", true, "RESUME", false); break;
        case T_RING: ui_keys("STOP", false, "AGAIN", false); break;
    }
}
static void timer_render() {
    uint32_t left = timer_left();
    uint32_t total = tm_.st == T_IDLE ? timer_min() * 60000u : tm_.total;
    int filled = total ? (int)((uint64_t)(total - left) * 25 / total) : 0;
    int secs = (int)((left + 999) / 1000), tmin = (int)(total / 60000);
    int minute = (int)(u_epoch() / 60);   // ENDS drifts with the wall clock while idle or paused
    if (tu.st == tm_.st && tu.secs == secs && tu.filled == filled && tu.total_min == tmin && tu.minute == minute) return;
    bool st_changed = tu.st != tm_.st, tot_changed = tu.total_min != tmin;
    tu.st = tm_.st; tu.secs = secs; tu.filled = filled; tu.total_min = tmin; tu.minute = minute;
    char big[8], small[8];
    mmss(left, big, small);
    u_bigpair_set(tu.bp, big, small);
    static const char* L[] = {"SET  B", "LEFT", "PAUSED", "TIME UP"};
    if (st_changed) ui_set_text(tu.lab, L[tm_.st]);
    u_cells_set(tu.cells, tm_.st == T_RING ? 25 : filled, tm_.st == T_RUN || tm_.st == T_PAUSE);
    ui_set_text(tu.ends, tm_.st == T_RING ? "NOW" : hhmm_in(left));
    if (tot_changed) {
        ui_set_textf(tu.then, "%d MIN", tmin);
        ui_title_sub(fmt("%d MIN", tmin));
    }
}
static void timer_enter(lv_obj_t* root) {
    timer_update();
    tm_.pending = false;
    ui_title(root, U_MOD, "TIMER", "");
    lv_obj_t* b = ui_body(root);
    tu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    u_bigpair_build(tu.bp, b, 4, 24);
    u_cells_build(tu.cells, b, 4, 79, SCR_W - 8);
    ui_text(b, 4, 152, "ENDS", S11, P.soft);
    tu.ends = ui_text_r(b, U_R, 152, "", S11, P.ink);
    ui_text(b, 4, 168, "SET", S11, P.soft);
    tu.then = ui_text_r(b, U_R, 168, "", S11, P.ink);
    flash_build(tu.fl, b, "TIME UP");
    tu.st = -1; tu.secs = tu.filled = tu.total_min = tu.minute = -1;
    u_tz_reload();
    timer_render(); timer_keys();
}
// leave(): no LVGL calls (ui_rebuild deletes the screen before calling leave); null pointers, stop sound.
// The preset is written to NVS once the user stops changing it (1.5 s) or leaves, not per press.
static bool s_tmin_dirty;
static uint32_t s_tmin_at;
static void timer_save() { if (s_tmin_dirty) { s_tmin_dirty = false; cfg_set_int("timer_min", tm_.min); } }
static void timer_leave() {
    if (tm_.st == T_RING) { tm_.st = T_IDLE; tm_.pending = false; }   // hold B dismisses the ring
    u_snd_end(); tu.fl = Flash();
    timer_save();
}
static void timer_set_min(int m) { if (m < 1) m = 99; if (m > 99) m = 1; tm_.min = m; s_tmin_dirty = true; s_tmin_at = now_ms(); }
static void timer_start(uint32_t ms) { tm_.total = ms; tm_.end = u_ms() + ms; tm_.st = T_RUN; }
static bool timer_key(Key k) {
    timer_update();
    switch (k) {
        case K_A_TAP:
            if (tm_.st == T_IDLE) timer_start(timer_min() * 60000u);
            else if (tm_.st == T_RUN) { tm_.left = timer_left(); tm_.st = T_PAUSE; }
            else if (tm_.st == T_PAUSE) { tm_.end = u_ms() + tm_.left; tm_.st = T_RUN; }
            else { tm_.st = T_IDLE; flash_off(tu.fl); u_snd_end(); }
            break;
        case K_A_HOLD: tm_.st = T_IDLE; flash_off(tu.fl); u_snd_end(); break;
        case K_B_TAP:
            if (tm_.st == T_IDLE) {
                int m = timer_min(), n = T_PRESETS[0];
                for (int p : T_PRESETS) if (p > m) { n = p; break; }
                timer_set_min(n);
            } else if (tm_.st == T_RUN) { tm_.left = timer_left(); tm_.st = T_PAUSE; }
            else if (tm_.st == T_PAUSE) { tm_.end = u_ms() + tm_.left; tm_.st = T_RUN; }
            else { flash_off(tu.fl); u_snd_end(); timer_start(timer_min() * 60000u); }
            break;
        default: return false;
    }
    timer_render(); timer_keys();
    return true;
}
static void timer_tick(uint32_t) {
    TS before = tm_.st;
    timer_update();
    tm_.pending = false;
    if (tm_.st == T_RING) { power_activity(); flash_step(tu.fl, u_ms() - tm_.ring0); }
    else if (before == T_RING) { flash_off(tu.fl); u_snd_end(); }
    if (before != tm_.st) timer_keys();
    timer_render();
    if (s_tmin_dirty && now_ms() - s_tmin_at > 1500) timer_save();
}
void st_timer() {
    static const char* N[] = {"idle", "run", "pause", "ring"};
    printf("#EVT utils.timer state=%s min=%d left_ms=%lu total_ms=%lu\n", N[tm_.st], timer_min(), (unsigned long)timer_left(), (unsigned long)tm_.total);
}
const App UAPP_TIMER = {"utils.timer", "TIMER", U_MOD, timer_enter, timer_leave, timer_key, timer_tick, false, 50};

// =====================================================================
// POMODORO (25/5 x4, long break 15)
// =====================================================================
// phases: 0 F1, 1 B1, 2 F2, 3 B2, 4 F3, 5 B3, 6 F4, 7 LONG
static struct { TS st = T_IDLE; int ph = 0; uint32_t end = 0, left = 0, ring0 = 0; bool ringing = false, pending = false, done = false; } po;
static struct { BigPair bp; lv_obj_t *lab, *ends, *then; Cells cells; Flash fl; int st, ph, secs, filled, minute; bool done; } pu;
// focus / short / long minutes: NVS read on enter, and at most every 5 s from the background poll
static int s_po_m[3];
static uint32_t s_po_at;
static void po_load() { s_po_m[0] = cfg_get_int("pomo_f", 25); s_po_m[1] = cfg_get_int("pomo_s", 5); s_po_m[2] = cfg_get_int("pomo_l", 15); s_po_at = now_ms() | 1; }
static uint32_t po_dur(int ph) {
    if (!s_po_at || now_ms() - s_po_at > 5000) po_load();
    int m = (ph % 2 == 0) ? s_po_m[0] : ph == 7 ? s_po_m[2] : s_po_m[1];
    if (m < 1) m = 1;
    if (m > 99) m = 99;
    return (uint32_t)m * 60000u;
}
static const char* po_name(int ph) { return ph % 2 == 0 ? "FOCUS" : ph == 7 ? "LONG BREAK" : "BREAK"; }
static uint32_t po_left() {
    if (po.st == T_RUN) { int32_t d = (int32_t)(po.end - u_ms()); return d > 0 ? d : 0; }
    if (po.st == T_PAUSE) return po.left;
    return po_dur(po.ph);
}
static void po_update() {
    if (po.st == T_RUN && (int32_t)(u_ms() - po.end) >= 0) {
        po.ringing = true; po.ring0 = u_ms(); po.pending = true;
        if (po.ph >= 7) { po.ph = 0; po.st = T_IDLE; po.done = true; printf("#EVT utils.pomo done\n"); }
        else { po.ph++; po.end += po_dur(po.ph); printf("#EVT utils.pomo phase=%d %s\n", po.ph, po_name(po.ph)); }
    }
    if (po.ringing && u_ms() - po.ring0 > 4000) { po.ringing = false; po.pending = false; }
}
static void po_keys() {
    if (po.st == T_IDLE) ui_keys("START", false, "", false);
    else ui_keys("RESET", true, po.st == T_RUN ? "PAUSE" : "RESUME", false);
}
static void po_render() {
    char big[8], small[8];
    uint32_t left = po_left(), total = po_dur(po.ph);
    int filled = (int)((uint64_t)(total - left) * 25 / total);
    int secs = (int)((left + 999) / 1000), minute = (int)(u_epoch() / 60);
    if (pu.st == po.st && pu.ph == po.ph && pu.secs == secs && pu.filled == filled && pu.minute == minute && pu.done == po.done) return;
    pu.st = po.st; pu.ph = po.ph; pu.secs = secs; pu.filled = filled; pu.minute = minute; pu.done = po.done;
    mmss(left, big, small);
    u_bigpair_set(pu.bp, big, small);
    ui_set_text(pu.lab, po.st == T_PAUSE ? fmt("%s  PAUSED", po.ph % 2 ? "BREAK" : "FOCUS") : (po.done && po.st == T_IDLE) ? "DONE  4/4" : po_name(po.ph));
    u_cells_set(pu.cells, filled, po.st != T_IDLE);
    ui_set_text(pu.ends, hhmm_in(left));
    int n = po.ph + 1;
    if (n > 7) ui_set_text(pu.then, "DONE");
    else ui_set_textf(pu.then, "%s %02d", n % 2 == 0 ? "FOCUS" : n == 7 ? "LONG" : "BREAK", (int)(po_dur(n) / 60000));
    ui_title_sub(fmt("POMO %d/4", po.ph / 2 + 1));
}
static void po_enter(lv_obj_t* root) {
    po_update();
    po.pending = false;
    ui_title(root, U_MOD, "TIMER", "POMO 1/4");
    lv_obj_t* b = ui_body(root);
    pu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    u_bigpair_build(pu.bp, b, 4, 24);
    u_cells_build(pu.cells, b, 4, 79, SCR_W - 8);
    ui_text(b, 4, 152, "ENDS", S11, P.soft);
    pu.ends = ui_text_r(b, U_R, 152, "", S11, P.ink);
    ui_text(b, 4, 168, "THEN", S11, P.soft);
    pu.then = ui_text_r(b, U_R, 168, "", S11, P.ink);
    flash_build(pu.fl, b, "BREAK");
    pu.st = pu.ph = pu.secs = pu.filled = pu.minute = -1;
    po_load(); u_tz_reload();
    po_render(); po_keys();
}
static void po_leave() { po.ringing = false; po.pending = false; u_snd_end(); pu.fl = Flash(); }
static bool po_key(Key k) {
    po_update();
    if (k == K_A_TAP || k == K_B_TAP) {
        if (po.st == T_IDLE) {
            if (k == K_B_TAP) return true;
            po.done = false; po.end = u_ms() + po_dur(po.ph); po.st = T_RUN;
        } else if (po.st == T_RUN) { po.left = po_left(); po.st = T_PAUSE; }
        else { po.end = u_ms() + po.left; po.st = T_RUN; }
    } else if (k == K_A_HOLD) { po.st = T_IDLE; po.ph = 0; po.ringing = false; po.done = false; flash_off(pu.fl); u_snd_end(); }
    else return false;
    po_render(); po_keys();
    return true;
}
static void po_tick(uint32_t) {
    TS before = po.st; int ph = po.ph;
    bool was = po.ringing;
    po_update();
    po.pending = false;
    if (po.ringing) {
        power_activity();
        if (pu.fl.word) ui_set_text(pu.fl.word, po.done && po.st == T_IDLE ? "DONE" : po_name(po.ph));
        flash_step(pu.fl, u_ms() - po.ring0, 1800);
    } else if (was) { flash_off(pu.fl); u_snd_end(); }
    if (before != po.st || ph != po.ph) po_keys();
    po_render();
}
void st_pomo() {
    static const char* N[] = {"idle", "run", "pause", "ring"};
    printf("#EVT utils.pomo state=%s phase=%d name=%s round=%d left_ms=%lu\n", N[po.st], po.ph, po_name(po.ph), po.ph / 2 + 1, (unsigned long)po_left());
}
const App UAPP_POMO = {"utils.pomo", "POMODORO", U_MOD, po_enter, po_leave, po_key, po_tick, false, 50};

// =====================================================================
// ALARM
// =====================================================================
static struct { int h = -1, m = 0; bool on = false; bool ringing = false, pending = false; uint32_t ring0 = 0; int last_key = -1; time_t snooze = 0; } al;
static struct { BigPair bp; lv_obj_t *stamp_box, *lab, *until, *now, *rings, *bar, *b; Flash fl; int edit = 0; int eh, em; } au;   // edit: 0 view, 1 hours, 2 minutes
static void al_load() {
    if (al.h >= 0) return;
    al.h = cfg_get_int("al_h", 7); al.m = cfg_get_int("al_m", 0); al.on = cfg_get_int("al_on", 0);
    if (al.h < 0 || al.h > 23) al.h = 7;
    if (al.m < 0 || al.m > 59) al.m = 0;
}
static void al_fire(const char* why) { al.ringing = true; al.pending = true; al.ring0 = u_ms(); printf("#EVT utils.alarm ring %s\n", why); }
static void al_update() {
    al_load();
    if (al.ringing && u_ms() - al.ring0 > 60000) { al.ringing = false; al.pending = false; }   // auto stop after 60 s
    if (!time_valid()) return;
    struct tm tm; u_local(&tm, 0);
    int key = tm.tm_yday * 1440 + tm.tm_hour * 60 + tm.tm_min;
    if (al.on && !al.ringing && tm.tm_hour == al.h && tm.tm_min == al.m && key != al.last_key) { al.last_key = key; al.snooze = 0; al_fire("time"); }
    if (al.snooze && u_epoch() >= al.snooze && !al.ringing) { al.snooze = 0; al_fire("snooze"); }
}
static int al_minutes_until() {
    struct tm tm; u_local(&tm, 0);
    int now = tm.tm_hour * 60 + tm.tm_min, t = al.h * 60 + al.m;
    int d = t - now; if (d <= 0) d += 1440;
    return d;
}
static void al_keys() {
    if (al.ringing) ui_keys("STOP", false, "SNOOZE", false);
    else if (au.edit) ui_keys(au.edit == 1 ? "NEXT" : "SAVE", false, "+1", false);
    else ui_keys("EDIT", false, al.on ? "OFF" : "ON", false);
}
static void al_render() {
    int h = au.edit ? au.eh : al.h, m = au.edit ? au.em : al.m;
    u_bigpair_set(au.bp, fmt("%02d", h), fmt(":%02d", m));
    lv_obj_clean(au.stamp_box);
    if (au.edit) u_stamp(au.stamp_box, 40, 0, "SET", P.ink, true);
    else u_stamp(au.stamp_box, 40, 0, al.on ? "ON" : "OFF", al.on ? P.ink : P.soft, true);
    if (au.edit == 1) { lv_obj_clear_flag(au.bar, LV_OBJ_FLAG_HIDDEN); lv_obj_set_pos(au.bar, 4, 69); lv_obj_set_width(au.bar, 56); }
    else if (au.edit == 2) { lv_obj_clear_flag(au.bar, LV_OBJ_FLAG_HIDDEN); lv_obj_set_pos(au.bar, 4 + 56 + 2 + 14, 69); lv_obj_set_width(au.bar, 28); }
    else lv_obj_add_flag(au.bar, LV_OBJ_FLAG_HIDDEN);
    ui_set_text(au.lab, au.edit == 1 ? "SET HOURS" : au.edit == 2 ? "SET MINUTES" : "WAKE AT");
    struct tm tm; bool ok = u_local(&tm, 0);
    ui_set_text(au.now, ok ? fmt("%02d:%02d", tm.tm_hour, tm.tm_min) : "--:--");
    if (!ok) { ui_set_text(au.until, "TIME NOT SET"); ui_set_text(au.rings, "--"); }
    else if (!al.on && !au.edit) { ui_set_text(au.until, "ALARM OFF"); ui_set_text(au.rings, "--"); }
    else {
        int d = al_minutes_until();
        ui_set_textf(au.until, "IN %dH %02dM", d / 60, d % 60);
        int now = tm.tm_hour * 60 + tm.tm_min;
        ui_set_text(au.rings, al.h * 60 + al.m > now ? "TODAY" : "TOMORROW");
    }
    if (al.snooze && !au.edit) ui_set_text(au.until, fmt("SNOOZE %ldM", (long)((al.snooze - u_epoch() + 59) / 60)));
    if (au.fl.line) ui_set_textf(au.fl.line, "%02d:%02d  A STOP", al.h, al.m);
}
static void al_enter(lv_obj_t* root) {
    u_tz_reload();
    al_update();
    al.pending = false;
    au.edit = 0;
    ui_title(root, U_MOD, "ALARM", "");
    lv_obj_t* b = ui_body(root);
    au.b = b;
    au.lab = ui_text(b, 4, 7, "", S11, P.soft);
    au.stamp_box = ui_rect(b, U_R - 40, 7, 40, 11, P.paper);
    lv_obj_set_style_bg_opa(au.stamp_box, LV_OPA_TRANSP, 0);
    u_bigpair_build(au.bp, b, 4, 22);
    au.bar = ui_rect(b, 4, 69, 56, 2, P.orange);
    au.until = ui_text(b, 4, 77, "", S11, P.ink);
    ui_dash(b, 4, 95, SCR_W - 8);
    ui_text(b, 4, 103, "NOW", S11, P.soft);   au.now = ui_text_r(b, U_R, 103, "", S11, P.ink);
    ui_text(b, 4, 119, "RINGS", S11, P.soft); au.rings = ui_text_r(b, U_R, 119, "", S11, P.ink);
    ui_text(b, 4, 135, "SNOOZE", S11, P.soft); ui_text_r(b, U_R, 135, "5 MIN", S11, P.ink);
    ui_text(b, 4, 151, "AUTO STOP", S11, P.soft); ui_text_r(b, U_R, 151, "60 S", S11, P.ink);
    flash_build(au.fl, b, "ALARM");
    al_render(); al_keys();
}
static void al_leave() {
    if (al.ringing) { al.ringing = false; al.pending = false; }   // hold B dismisses
    u_snd_end(); au.fl = Flash();
}
static void al_save() {
    al.h = au.eh; al.m = au.em; al.on = true; al.last_key = -1;
    cfg_set_int("al_h", al.h); cfg_set_int("al_m", al.m); cfg_set_int("al_on", 1);
    printf("#EVT utils.alarm set %02d:%02d on\n", al.h, al.m);
}
static bool al_key(Key k) {
    al_update();
    if (al.ringing) {
        if (k == K_A_TAP) { al.ringing = false; al.snooze = 0; }
        else if (k == K_B_TAP) { al.ringing = false; al.snooze = u_epoch() + 5 * 60; }
        else return false;
        flash_off(au.fl); u_snd_end(); al_render(); al_keys(); return true;
    }
    if (!au.edit) {
        if (k == K_A_TAP) { au.edit = 1; au.eh = al.h; au.em = al.m; }
        else if (k == K_B_TAP) { al.on = !al.on; al.snooze = 0; cfg_set_int("al_on", al.on); }
        else return false;
    } else {
        int d = 0;
        if (k == K_A_TAP) { if (au.edit == 1) au.edit = 2; else { al_save(); au.edit = 0; } }
        else if (k == K_B_TAP) d = 1;
        else return false;
        if (d && au.edit == 1) au.eh = (au.eh + d + 24) % 24;
        if (d && au.edit == 2) au.em = (au.em + d + 60) % 60;
    }
    al_render(); al_keys();
    return true;
}
static void al_tick(uint32_t) {
    bool was = al.ringing;
    al_update();
    al.pending = false;
    if (al.ringing) { power_activity(); flash_step(au.fl, u_ms() - al.ring0, 2000); }
    else if (was) { flash_off(au.fl); u_snd_end(); }
    if (was != al.ringing) al_keys();
    static uint32_t last; if (u_ms() - last > 1000 || al.ringing != was) { last = u_ms(); al_render(); }
}
void st_alarm() {
    al_load();
    printf("#EVT utils.alarm h=%d m=%d on=%d ringing=%d edit=%d snooze_s=%ld\n", al.h, al.m, al.on, al.ringing, au.edit,
           al.snooze ? (long)(al.snooze - u_epoch()) : 0L);
}
const App UAPP_ALARM = {"utils.alarm", "ALARM", U_MOD, al_enter, al_leave, al_key, al_tick, false, 50};

// =====================================================================
// background
// =====================================================================
bool utils_time_bg_due(const App** which) {
    al_update();
    timer_update();
    po_update();
    if (al.ringing && al.pending) { *which = &UAPP_ALARM; return true; }
    if (tm_.st == T_RING && tm_.pending) { *which = &UAPP_TIMER; return true; }
    if (po.ringing && po.pending) { *which = &UAPP_POMO; return true; }
    return false;
}
