// Module 07 UTILS: registration, shared helpers, background checks, CLI hooks.
#include "utils_common.h"
#include "cli.h"
#include <M5Unified.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------- module clock ----------------
static int32_t s_skew = 0;   // seconds, from `utils.ff`
uint32_t u_ms() { return now_ms() + (uint32_t)s_skew * 1000u; }
time_t u_epoch() { return time(nullptr) + s_skew; }
void u_ff(int32_t sec) { s_skew += sec; }
static int s_tz;
static uint32_t s_tz_at;
int u_tz() {
    uint32_t now = now_ms();
    if (!s_tz_at || now - s_tz_at > 5000) { s_tz = tz_offset_min(); s_tz_at = now ? now : 1; }
    return s_tz;
}
void u_tz_reload() { s_tz_at = 0; }
bool u_local(struct tm* out, int extra, bool home) {
    time_t t = u_epoch() + (time_t)((home ? u_tz() : 0) + extra) * 60;
    gmtime_r(&t, out);
    return time_valid();
}

// ---------------- IMU ----------------
static bool s_fake = false;
static float s_fx, s_fy, s_fz;
bool u_accel(float* x, float* y, float* z) {
    if (s_fake) { *x = s_fx; *y = s_fy; *z = s_fz; return true; }
    return M5.Imu.getAccel(x, y, z);
}
void u_fake_accel(bool on, float x, float y, float z) { s_fake = on; s_fx = x; s_fy = y; s_fz = z; }

// ---------------- sound ----------------
static bool s_spk = false;
void u_snd_begin() {
    if (s_spk && M5.Speaker.isRunning()) return;
    if (M5.Mic.isRunning()) M5.Mic.end();
    M5.Speaker.begin();
    // Moderate: well under 75% on battery, a little louder on USB.
    M5.Speaker.setVolume(power_info().usb ? 160 : 128);
    s_spk = true;
}
void u_beep(float hz, uint32_t ms, int ch) {
    u_snd_begin();
    M5.Speaker.tone(hz, ms, ch, true);
}
void u_snd_end() {
    if (!s_spk) return;
    M5.Speaker.stop();
    M5.Speaker.end();
    s_spk = false;
}
bool u_snd_on() { return s_spk; }

// ---------------- drawing helpers ----------------
int u_chars(const char* s) {
    int n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}
lv_obj_t* u_stamp(lv_obj_t* parent, int x, int y, const char* txt, lv_color_t c, bool right) {
    int w = u_chars(txt) * 7 + 5;
    if (right) x -= w;
    lv_obj_t* b = ui_box(parent, x, y, w, 11, c, 2);
    ui_text(b, 2, 0, txt, S11, c);   // same placement as core ui_stamp
    return b;
}

void u_cells_build(Cells& g, lv_obj_t* parent, int x, int y, int w, int cell_h, int gap) {
    g.cont = ui_rect(parent, x, y, w, cell_h * 5 + gap * 4, P.paper);
    lv_obj_set_style_bg_opa(g.cont, LV_OPA_TRANSP, 0);
    int cw = (w - gap * 4) / 5;
    int extra = w - (cw * 5 + gap * 4);
    for (int i = 0; i < 25; i++) {
        int col = i % 5, row = i / 5;
        int cx = col * (cw + gap) + (col == 4 ? extra : 0);
        g.c[i] = ui_box(g.cont, cx, row * (cell_h + gap), cw, cell_h, P.ink, 0);
    }
    g.shown = -1; g.cur = -2;
}
void u_cells_set(Cells& g, int filled, bool live) {
    if (!g.cont) return;
    if (filled < 0) filled = 0;
    if (filled > 25) filled = 25;
    int cur = (live && filled < 25) ? filled : -1;
    if (filled == g.shown && cur == g.cur) return;
    g.shown = filled; g.cur = cur;
    for (int i = 0; i < 25; i++) {
        lv_obj_t* o = g.c[i];
        if (i < filled) {
            lv_obj_set_style_bg_color(o, P.ink, 0); lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(o, 0, 0);
        } else if (i == cur) {
            lv_obj_set_style_bg_color(o, P.orange, 0); lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(o, 0, 0);
        } else {
            lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(o, 1, 0);
        }
    }
}

void u_bigpair_build(BigPair& b, lv_obj_t* parent, int x, int y) {
    b.x = x; b.y = y;
    b.big = ui_text(parent, x, y, "", S44, P.ink);
    b.small = ui_text(parent, x, y + 19, "", S22, P.ink);
    b.sb[0] = 0; b.ss[0] = 0;
}
void u_bigpair_set(BigPair& b, const char* big, const char* small) {
    if (!b.big) return;
    bool nb = strcmp(big, b.sb) != 0, ns = strcmp(small, b.ss) != 0;
    if (!nb && !ns) return;
    if (ns) { ui_set_text(b.small, small); strlcpy(b.ss, small, sizeof b.ss); }
    if (nb) { ui_set_text(b.big, big); strlcpy(b.sb, big, sizeof b.sb); }
    int sx = b.x + u_chars(big) * 28 + 2;
    if (lv_obj_get_style_x(b.small, LV_PART_MAIN) != sx) lv_obj_set_pos(b.small, sx, b.y + 19);
}
const char* u_off_str(int m) {
    char sgn = m < 0 ? '-' : '+';
    int a = abs(m);
    if (a % 60) return fmt("%c%d:%02d", sgn, a / 60, a % 60);
    return fmt("%c%d", sgn, a / 60);
}

// ---------------- background ----------------
// The launcher is flagged modal (it swallows hold B) but must not block a ring; real modals (a call) do.
static bool blocks(const App* cur) { return cur && cur->modal && strcmp(cur->id, "home") != 0; }
static void push_cb(void* arg) {
    const App* a = (const App*)arg;
    const App* cur = nav_current();
    if (cur == a || blocks(cur)) return;
    nav_push(a);
}
void utils_alarm_poll() {
    const App* which = nullptr;
    if (!utils_time_bg_due(&which) || !which) return;
    power_activity();   // wake the screen
    const App* cur = nav_current();
    if (cur == which || blocks(cur)) return;   // open already, or a call: retry next second
    ui_post(push_cb, (void*)which);
}
static void bg_1s(lv_timer_t*) { utils_alarm_poll(); }
static lv_timer_t* s_steps_tmr;
static void bg_steps(lv_timer_t*) { utils_steps_sample(); }
void utils_imu_low(bool on) {
    utils_steps_fifo(on);
    if (s_steps_tmr) { lv_timer_set_period(s_steps_tmr, on ? 1000 : 40); lv_timer_reset(s_steps_tmr); }
}

// ---------------- CLI ----------------
struct StateFn { const App* app; void (*fn)(); };
static const StateFn s_state[] = {
    {&UAPP_CLOCK, st_clock}, {&UAPP_STOPWATCH, st_stopwatch}, {&UAPP_TIMER, st_timer}, {&UAPP_POMO, st_pomo},
    {&UAPP_ALARM, st_alarm}, {&UAPP_METRO, st_metro}, {&UAPP_LEVEL, st_level}, {&UAPP_INCLINE, st_incline},
    {&UAPP_STEPS, st_steps}, {&UAPP_DB, st_db}, {&UAPP_TUNER, st_tuner}, {&UAPP_TONE, st_tone},
    {&UAPP_VIBE, st_vibe}, {&UAPP_TORCH, st_torch}, {&UAPP_TALLY, st_tally}, {&UAPP_MORSE, st_morse},
    {&UAPP_SCREEN, st_screen}, {&UAPP_COIN, st_coin}, {&UAPP_DICE, st_dice}, {&UAPP_RANDOM, st_random},
};
static void c_state(int argc, char** argv) {
    const App* cur = nav_current();
    const App* want = cur;
    if (argc > 1) want = apps_find(argv[1]);   // `utils.state utils.timer` prints that app's state from statics
    for (auto& s : s_state) if (s.app == want) { s.fn(); return; }
    printf("#EVT utils.state app=%s none\n", cur ? cur->id : "-");
}
static void c_imu(int argc, char** argv) {
    if (argc >= 4) { u_fake_accel(true, atof(argv[1]), atof(argv[2]), atof(argv[3])); printf("#EVT utils.imu fake %.3f %.3f %.3f\n", atof(argv[1]), atof(argv[2]), atof(argv[3])); return; }
    if (argc >= 2 && !strcmp(argv[1], "off")) { u_fake_accel(false); printf("#EVT utils.imu real\n"); return; }
    float x, y, z; u_accel(&x, &y, &z);
    printf("#EVT utils.imu ax=%.3f ay=%.3f az=%.3f fake=%d\n", x, y, z, s_fake);
}
static void c_ff(int argc, char** argv) {
    if (argc >= 2 && !strcmp(argv[1], "reset")) s_skew = 0;
    else if (argc >= 2) u_ff(atoi(argv[1]));
    printf("#EVT utils.ff skew=%ld\n", (long)s_skew);
}

static const char* info() { return fmt("%d", module_app(U_MOD) ? modules_get(U_MOD - 1)->nchildren : 0); }

void utils_apps_register() {
    const App* list[] = {&UAPP_CLOCK, &UAPP_STOPWATCH, &UAPP_TIMER, &UAPP_POMO, &UAPP_ALARM, &UAPP_METRO,
                         &UAPP_LEVEL, &UAPP_INCLINE, &UAPP_STEPS, &UAPP_DB, &UAPP_TUNER, &UAPP_TONE,
                         &UAPP_VIBE, &UAPP_TORCH, &UAPP_TALLY, &UAPP_MORSE, &UAPP_SCREEN, &UAPP_COIN,
                         &UAPP_DICE, &UAPP_RANDOM};
    for (const App* a : list) modules_add_child(U_MOD, a);
    modules_set_info(U_MOD, info);
    cli_register("utils.state", c_state, "print current utils app state as #EVT [app id]");
    cli_register("utils.imu", c_imu, "utils.imu x y z (fake accel g) | off | (read)");
    cli_register("utils.ff", c_ff, "utils.ff <sec> skew utils clock | reset");
    lv_timer_create(bg_1s, 1000, nullptr);
    s_steps_tmr = lv_timer_create(bg_steps, 40, nullptr);
}
