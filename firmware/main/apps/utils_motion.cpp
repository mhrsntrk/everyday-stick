#include "esp_attr.h"
// 07 UTILS: LEVEL, INCLINE, STEPS, VIBRATION (BMI270 accelerometer).
#include "utils_common.h"
#include "ir_core.h"
#include <M5Unified.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// Axis sign constants (portrait, screen up). Verify on the device; flip here if the bubble runs the wrong way.
#define LV_SX (+1.0f)
#define LV_SY (+1.0f)
static const float R2D = 57.2957795f;

static lv_obj_t* vline(lv_obj_t* p, int x, int y, int h, lv_color_t c) { return ui_rect(p, x, y, 1, h, c); }
static lv_obj_t* clear_box(lv_obj_t* p, int x, int y, int w, int h) {
    lv_obj_t* o = ui_rect(p, x, y, w, h, P.paper);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return o;
}

// =====================================================================
// LEVEL (mock: 111 px frame, 12 px/deg, +-0.5 deg target square)
// =====================================================================
static struct { float x = 0, y = 0; bool frozen = false; bool init = false; } lvs;
static struct { lv_obj_t *bubble, *vx, *vy, *stamp, *left; char last[16], sx[12], sy[12]; int bx, by; bool frozen; } lvu;
// zero offsets: NVS read on enter / after B, not per tick
static struct { bool loaded = false, on = false; float x = 0, y = 0; } lvz;
static void lv_zload() { lvz.on = cfg_get_int("lvl_z", 0); lvz.x = cfg_get_int("lvl_zx", 0) / 100.0f; lvz.y = cfg_get_int("lvl_zy", 0) / 100.0f; lvz.loaded = true; }
static float lv_zx() { if (!lvz.loaded) lv_zload(); return lvz.x; }
static float lv_zy() { if (!lvz.loaded) lv_zload(); return lvz.y; }
static bool lv_zeroed() { if (!lvz.loaded) lv_zload(); return lvz.on; }
static void lv_raw(float* x, float* y) {
    float ax, ay, az;
    u_accel(&ax, &ay, &az);
    // tilt of each axis out of the horizontal plane; independent of the sign of az
    *x = LV_SX * atan2f(ax, sqrtf(ay * ay + az * az)) * R2D;
    *y = LV_SY * atan2f(ay, sqrtf(ax * ax + az * az)) * R2D;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static void lv_render() {
    float x = lvs.x - (lv_zeroed() ? lv_zx() : 0), y = lvs.y - (lv_zeroed() ? lv_zy() : 0);
    x = clampf(x, -99.9f, 99.9f); y = clampf(y, -99.9f, 99.9f);
    int bx = (int)lroundf(clampf(x * 12, -48, 48)), by = (int)lroundf(clampf(y * 12, -48, 48));
    if (bx != lvu.bx || by != lvu.by) { lvu.bx = bx; lvu.by = by; lv_obj_set_pos(lvu.bubble, 48 + bx, 48 + by); }
    char t[12];
    snprintf(t, sizeof t, "%+.1f" U_DEG, x);
    if (strcmp(t, lvu.sx)) { strcpy(lvu.sx, t); ui_set_text(lvu.vx, t); }
    snprintf(t, sizeof t, "%+.1f" U_DEG, y);
    if (strcmp(t, lvu.sy)) { strcpy(lvu.sy, t); ui_set_text(lvu.vy, t); }
    float off = fmaxf(fabsf(x), fabsf(y));
    char s[16];
    if (off <= 0.5f) strcpy(s, "FLAT"); else snprintf(s, sizeof s, "OFF %.1f" U_DEG, off);
    if (strcmp(s, lvu.last)) {
        strcpy(lvu.last, s);
        lv_obj_clean(lvu.stamp);
        u_stamp(lvu.stamp, 70, 0, s, off <= 0.5f ? P.green : P.redtext, true);
    }
    if (lvu.frozen != lvs.frozen) { lvu.frozen = lvs.frozen; ui_set_text(lvu.left, lvs.frozen ? "HELD" : "FLAT"); }
}
static void lv_keys() { ui_keys(lvs.frozen ? "LIVE" : "FREEZE", false, lv_zeroed() ? "UNZERO" : "ZERO", false); }
static void lv_enter(lv_obj_t* root) {
    lv_zload();
    ui_title(root, U_MOD, "LEVEL", lv_zeroed() ? "ZEROED" : "");
    lv_obj_t* b = ui_body(root);
    lv_obj_t* f = clear_box(b, 12, 10, 111, 111);
    ui_hline(f, 0, 55, 111, P.rule);
    vline(f, 55, 0, 111, P.rule);
    ui_box(f, 49, 49, 13, 13, P.ink);
    for (int d = -48; d <= 48; d += 12) {
        if (!d) continue;
        int len = (d % 24) ? 3 : 6;
        vline(f, 55 + d, 104, len, P.ink);
        ui_hline(f, 104, 55 + d, len, P.ink);
    }
    ui_hline(f, 0, 0, 111, P.ink); ui_hline(f, 0, 110, 111, P.ink);
    vline(f, 0, 0, 111, P.ink); vline(f, 110, 0, 111, P.ink);
    lvu.bubble = ui_rect(f, 48, 48, 15, 15, P.orange);
    vline(lvu.bubble, 7, 0, 15, hex(0x1B1B1B));
    ui_hline(lvu.bubble, 0, 7, 15, hex(0x1B1B1B));
    ui_text(b, 4, 133, "X", S11, P.soft);
    lvu.vx = ui_text_r(b, U_R, 124, "", S22, P.ink);
    ui_text(b, 4, 158, "Y", S11, P.soft);
    lvu.vy = ui_text_r(b, U_R, 149, "", S22, P.ink);
    lvu.left = ui_text(b, 4, 177, "FLAT", S11, P.soft);
    lvu.stamp = clear_box(b, U_R - 70, 177, 70, 11);
    lvu.last[0] = 0;
    lvu.bx = lvu.by = INT32_MIN; lvu.sx[0] = lvu.sy[0] = 0; lvu.frozen = !lvs.frozen;
    if (!lvs.frozen) { lv_raw(&lvs.x, &lvs.y); }
    lv_render(); lv_keys();
}
static bool lv_key(Key k) {
    if (k == K_A_TAP) { lvs.frozen = !lvs.frozen; lv_keys(); lv_render(); return true; }
    if (k == K_B_TAP) {
        if (lv_zeroed()) cfg_set_int("lvl_z", 0);
        else {
            float x, y; lv_raw(&x, &y);
            cfg_set_int("lvl_zx", (int)lroundf(x * 100)); cfg_set_int("lvl_zy", (int)lroundf(y * 100)); cfg_set_int("lvl_z", 1);
        }
        lv_zload();
        ui_title_sub(lv_zeroed() ? "ZEROED" : "");
        lv_keys(); lv_render(); return true;
    }
    return false;
}
static void lv_tick(uint32_t) {
    if (lvs.frozen) return;
    float x, y; lv_raw(&x, &y);
    lvs.x += 0.3f * (x - lvs.x); lvs.y += 0.3f * (y - lvs.y);
    lv_render();
}
static void lv_leave() { lvs.frozen = false; }
void st_level() {
    float x = lvs.x - (lv_zeroed() ? lv_zx() : 0), y = lvs.y - (lv_zeroed() ? lv_zy() : 0);
    printf("#EVT utils.level x=%.2f y=%.2f flat=%d frozen=%d zeroed=%d\n", x, y, fmaxf(fabsf(x), fabsf(y)) <= 0.5f, lvs.frozen, lv_zeroed());
}
const App UAPP_LEVEL = {"utils.level", "LEVEL", U_MOD, lv_enter, lv_leave, lv_key, lv_tick, false, 50};

// =====================================================================
// INCLINE (single axis, 44 px readout, protractor gauge)
// =====================================================================
static struct { float a = 0; bool hold = false; int axis = 0; } inc;   // axis 0 long edge (y), 1 short edge (x)
static struct { BigPair bp; lv_obj_t *lab, *slope, *dots[12]; } incu;
#define INC_CX 67
#define INC_CY 182
static float inc_raw() {
    float ax, ay, az;
    u_accel(&ax, &ay, &az);
    if (inc.axis == 0) return LV_SY * atan2f(ay, sqrtf(ax * ax + az * az)) * R2D;
    return LV_SX * atan2f(ax, sqrtf(ay * ay + az * az)) * R2D;
}
static void inc_render() {
    float a = clampf(inc.a, -90, 90);
    float r = fabsf(a);
    int ip = (int)r, dec = (int)lroundf((r - ip) * 10);
    if (dec == 10) { ip++; dec = 0; }
    u_bigpair_set(incu.bp, fmt("%s%d", a < 0 && (ip || dec) ? "-" : "", ip), fmt(".%d" U_DEG, dec));
    ui_set_text(incu.lab, inc.hold ? (inc.axis ? "SHORT EDGE  HELD" : "LONG EDGE  HELD") : (inc.axis ? "SHORT EDGE" : "LONG EDGE"));
    if (r < 89.5f) ui_set_textf(incu.slope, "%.1f %%", tanf(a / R2D) * 100);
    else ui_set_text(incu.slope, "VERT");
    // needle: 0 deg points up, +90 right, -90 left
    float th = a / R2D;
    for (int i = 0; i < 12; i++) {
        float rr = 8 + i * 4;
        int x = INC_CX + (int)lroundf(sinf(th) * rr) - 1, y = INC_CY - (int)lroundf(cosf(th) * rr) - 1;
        lv_obj_set_pos(incu.dots[i], x, y);
    }
}
static void inc_enter(lv_obj_t* root) {
    ui_title(root, U_MOD, "INCLINE", "");
    lv_obj_t* b = ui_body(root);
    incu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    u_bigpair_build(incu.bp, b, 4, 22);
    ui_text(b, 4, 74, "SLOPE", S11, P.soft);
    incu.slope = ui_text_r(b, U_R, 74, "", S11, P.ink);
    ui_hline(b, 4, INC_CY, SCR_W - 8, P.rule);
    for (int d = -90; d <= 90; d += 15) {
        float th = d / R2D;
        int big = (d % 45) == 0;
        int s = big ? 3 : 2, rr = 58;
        int x = INC_CX + (int)lroundf(sinf(th) * rr) - s / 2, y = INC_CY - (int)lroundf(cosf(th) * rr) - s / 2;
        ui_rect(b, x, y, s, s, P.ink);
    }
    for (int i = 0; i < 12; i++) incu.dots[i] = ui_rect(b, INC_CX, INC_CY, 2, 2, P.orange);
    ui_rect(b, INC_CX - 2, INC_CY - 2, 5, 5, P.ink);
    if (!inc.hold) inc.a = inc_raw();
    inc_render();
    ui_keys("HOLD", false, "AXIS", false);
}
static bool inc_key(Key k) {
    if (k == K_A_TAP) { inc.hold = !inc.hold; ui_keys(inc.hold ? "LIVE" : "HOLD", false, "AXIS", false); inc_render(); return true; }
    if (k == K_B_TAP) { inc.axis ^= 1; inc.a = inc_raw(); inc_render(); return true; }
    return false;
}
static void inc_tick(uint32_t) {
    if (inc.hold) return;
    inc.a += 0.3f * (inc_raw() - inc.a);
    inc_render();
}
static void inc_leave() { inc.hold = false; }
void st_incline() { printf("#EVT utils.incline angle=%.2f axis=%s hold=%d\n", inc.a, inc.axis ? "short" : "long", inc.hold); }
const App UAPP_INCLINE = {"utils.incline", "INCLINE", U_MOD, inc_enter, inc_leave, inc_key, inc_tick, false, 50};

// =====================================================================
// STEPS (peak detection on |a|, background at 25 Hz from a global lv_timer)
// =====================================================================
static struct {
    bool loaded = false, open = false, dirty = false;
    int count = 0, day = -1;
    float lp = 1, mean = 1; bool above = false;
    uint32_t last_step = 0, last_save = 0; int pending = 0;
    uint32_t times[8]; int nt = 0;
    uint16_t hours[24];
} stp;
static struct { lv_obj_t *count, *count_s, *cad, *dist, *bars[24]; int maxh; } stu;
// st_bg / st_len: read once (first sample), then on STEPS enter and when B sets it. With background
// counting off the 25 Hz sampler touches neither NVS nor the IMU.
static int s_st_bg = -1, s_st_len = 72;
static void st_cfg_load() { s_st_bg = cfg_get_int("st_bg", 1) != 0; s_st_len = cfg_get_int("st_len", 72); }
static bool st_bg() {
    if (s_st_bg < 0) st_cfg_load();
    return s_st_bg;
}
static int local_day() { return (int)((u_epoch() + u_tz() * 60) / 86400); }
static void st_load() {
    if (stp.loaded) return;
    stp.loaded = true;
    stp.count = cfg_get_int("st_cnt", 0);
    stp.day = cfg_get_int("st_day", -1);
    memset(stp.hours, 0, sizeof stp.hours);
}
void utils_steps_save() {
    if (!stp.dirty) return;
    stp.dirty = false;
    stp.last_save = now_ms();
    cfg_set_int("st_cnt", stp.count);
    cfg_set_int("st_day", stp.day);
}
static void st_add(int n) {
    stp.count += n; stp.dirty = true;
    struct tm tm;
    if (u_local(&tm, 0)) stp.hours[tm.tm_hour] += n;
}
static void steps_feed(float m, uint32_t t) {   // one 25 Hz sample: |a| in g, taken at t
    stp.lp += 0.35f * (m - stp.lp);
    stp.mean += 0.02f * (m - stp.mean);
    if (!stp.above && stp.lp > stp.mean + 0.10f) {
        stp.above = true;
        uint32_t dt = t - stp.last_step;
        if (dt > 250) {
            stp.pending = dt > 2000 ? 1 : stp.pending + 1;
            stp.last_step = t;
            if (stp.pending == 4) st_add(4);
            else if (stp.pending > 4) st_add(1);
            if (stp.pending >= 4) {
                if (stp.nt == 8) { memmove(stp.times, stp.times + 1, 7 * sizeof(uint32_t)); stp.nt = 7; }
                stp.times[stp.nt++] = t;
            }
        }
    } else if (stp.above && stp.lp < stp.mean + 0.02f) stp.above = false;
}

// Standby: the BMI270 samples the accelerometer at 25 Hz in low-power mode into its own FIFO (gyro off) and the
// once-a-second timer drains it, instead of an I2C read every 40 ms with both sensors at full power.
#define IMU_ADDR 0x68
#define IMU_HZ 400000
static bool s_fifo = false;
static uint32_t s_fifo_n = 0;   // samples drained since boot
static uint8_t s_imu_saved[3];   // ACC_CONF, FIFO_CONFIG_1, PWR_CTRL
static float s_imu_g = 8.0f / 32768;
static bool imu_wr(uint8_t r, uint8_t v) { return M5.In_I2C.writeRegister8(IMU_ADDR, r, v, IMU_HZ); }
void utils_steps_fifo(bool on) {
    if (on == s_fifo || !M5.Imu.isEnabled()) return;
    static const uint8_t reg[3] = {0x40, 0x49, 0x7D};
    s_fifo = on;
    if (on) {
        for (int i = 0; i < 3; i++) s_imu_saved[i] = M5.In_I2C.readRegister8(IMU_ADDR, reg[i], IMU_HZ);
        s_imu_g = (float)(2 << (M5.In_I2C.readRegister8(IMU_ADDR, 0x41, IMU_HZ) & 3)) / 32768;
        if (!stp.open && !st_bg()) { imu_wr(0x7D, 0x00); return; }   // nobody counts: everything off
        imu_wr(0x7D, 0x04);   // accelerometer only
        imu_wr(0x40, 0x26);   // 25 Hz, average of 4, low power
        imu_wr(0x49, 0x40);   // FIFO: accelerometer frames, no headers
        imu_wr(0x7E, 0xB0);   // flush
    } else {
        for (int i = 0; i < 3; i++) imu_wr(reg[i], s_imu_saved[i]);
    }
}
static void steps_drain() {
    uint8_t l[2];
    if (!M5.In_I2C.readRegister(IMU_ADDR, 0x24, l, 2, IMU_HZ)) return;
    int n = (l[0] | (l[1] & 0x3F) << 8) / 6;
    uint32_t now = now_ms();
    static uint8_t b[32 * 6];
    while (n > 0) {
        int k = n > 32 ? 32 : n;
        if (!M5.In_I2C.readRegister(IMU_ADDR, 0x26, b, k * 6, IMU_HZ)) return;
        for (int i = 0; i < k; i++) {
            int16_t v[3]; memcpy(v, b + i * 6, 6);
            if (v[0] == -32768) continue;   // empty frame
            float x = v[0] * s_imu_g, y = v[1] * s_imu_g, z = v[2] * s_imu_g;
            steps_feed(sqrtf(x * x + y * y + z * z), now - (uint32_t)(n - 1 - i) * 40);
        }
        n -= k;
        s_fifo_n += k;
    }
}
void utils_steps_sample() {
    if (!stp.open && !st_bg()) return;
    if (g_ir_capture) return;   // internal I2C traffic puts false pulses on the IR receiver
    st_load();
    if (time_valid()) {
        int d = local_day();
        if (d != stp.day) {
            if (stp.day >= 0) stp.count = 0;
            stp.day = d; memset(stp.hours, 0, sizeof stp.hours); stp.dirty = true;
        }
    }
    if (s_fifo) steps_drain();
    else {
        float ax, ay, az;
        if (!u_accel(&ax, &ay, &az)) return;
        steps_feed(sqrtf(ax * ax + ay * ay + az * az), now_ms());
    }
    if (stp.dirty && now_ms() - stp.last_save > 120000) utils_steps_save();
}
static int st_cadence() {
    if (stp.nt < 3 || now_ms() - stp.times[stp.nt - 1] > 3000) return 0;
    uint32_t span = stp.times[stp.nt - 1] - stp.times[0];
    return span ? (int)((stp.nt - 1) * 60000u / span) : 0;
}
static void st_render() {
    if (stp.count < 10000) { ui_set_textf(stu.count, "%d", stp.count); ui_set_text(stu.count_s, ""); }
    else { ui_set_text(stu.count, ""); ui_set_textf(stu.count_s, "%d", stp.count); }
    int c = st_cadence();
    ui_set_text(stu.cad, c ? fmt("%d SPM", c) : "--");
    ui_set_textf(stu.dist, "%.2f KM", stp.count * s_st_len / 100000.0f);
    int mx = 1;
    for (int i = 0; i < 24; i++) if (stp.hours[i] > mx) mx = stp.hours[i];
    struct tm tm; bool ok = u_local(&tm, 0);
    for (int i = 0; i < 24; i++) {
        int h = stp.hours[i] * 46 / mx;
        if (stp.hours[i] && h < 1) h = 1;
        lv_obj_set_height(stu.bars[i], h ? h : 1);
        lv_obj_set_y(stu.bars[i], 166 - (h ? h : 1));
        lv_obj_set_style_bg_color(stu.bars[i], ok && i == tm.tm_hour ? P.orange : h ? P.ink : P.rule, 0);
    }
}
static void st_keys() { ui_keys("RESET", true, st_bg() ? "BG OFF" : "BG ON", false); }
static void steps_enter(lv_obj_t* root) {
    st_load(); st_cfg_load(); u_tz_reload();
    stp.open = true;
    ui_title(root, U_MOD, "STEPS", st_bg() ? "BG" : "OPEN ONLY");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "TODAY", S11, P.soft);
    stu.count = ui_text(b, 4, 22, "", S44, P.ink);
    stu.count_s = ui_text(b, 4, 36, "", S22, P.ink);
    ui_text(b, 4, 74, "CADENCE", S11, P.soft); stu.cad = ui_text_r(b, U_R, 74, "", S11, P.ink);
    ui_text(b, 4, 90, "DISTANCE", S11, P.soft); stu.dist = ui_text_r(b, U_R, 90, "", S11, P.ink);
    ui_dash(b, 4, 108, SCR_W - 8);
    int x0 = 4 + (127 - (24 * 5 - 1)) / 2;
    for (int i = 0; i < 24; i++) stu.bars[i] = ui_rect(b, x0 + i * 5, 165, 4, 1, P.rule);
    ui_text(b, x0, 170, "00", S11, P.soft);
    ui_text(b, x0 + 12 * 5 - 7, 170, "12", S11, P.soft);
    ui_text_r(b, x0 + 24 * 5 - 1, 170, "23", S11, P.soft);
    st_render(); st_keys();
}
static void steps_leave() { stp.open = false; utils_steps_save(); }
static bool steps_key(Key k) {
    if (k == K_A_HOLD) { stp.count = 0; memset(stp.hours, 0, sizeof stp.hours); stp.dirty = true; utils_steps_save(); st_render(); return true; }
    if (k == K_B_TAP) { cfg_set_int("st_bg", !st_bg()); st_cfg_load(); ui_title_sub(st_bg() ? "BG" : "OPEN ONLY"); st_keys(); return true; }
    return false;
}
static void steps_tick(uint32_t) { st_render(); }
void st_steps() { st_load(); printf("#EVT utils.steps count=%d cadence=%d bg=%d day=%d fifo=%d fifo_n=%u mean=%.2f\n", stp.count, st_cadence(), st_bg(), stp.day, s_fifo, (unsigned)s_fifo_n, stp.mean); }
const App UAPP_STEPS = {"utils.steps", "STEPS", U_MOD, steps_enter, steps_leave, steps_key, steps_tick, false, 500};

// =====================================================================
// VIBRATION (|a| deviation RMS / peak, zero-crossing frequency)
// =====================================================================
#define VB_N 256
static struct {
    float m[VB_N]; uint32_t t[VB_N]; int head = 0, n = 0;
    float rms = 0, peak = 0, hz = 0, rate = 0; bool hold = false;
    float hist[30]; int hn = 0;
    uint32_t last_calc = 0;
} vb;
static struct { lv_obj_t *big, *peak, *hz, *rate, *bars[30]; } vbu;
static void vb_calc() {
    uint32_t now = now_ms();
    // window: last 1 s
    int cnt = 0; float sum = 0;
    for (int i = 0; i < vb.n; i++) {
        int j = (vb.head - 1 - i + VB_N) % VB_N;
        if (now - vb.t[j] > 1000) break;
        sum += vb.m[j]; cnt++;
    }
    if (cnt < 8) return;
    float mean = sum / cnt, ss = 0, pk = 0;
    for (int i = 0; i < cnt; i++) {
        float d = vb.m[(vb.head - 1 - i + VB_N) % VB_N] - mean;
        ss += d * d; if (fabsf(d) > pk) pk = fabsf(d);
    }
    vb.rms = sqrtf(ss / cnt);
    if (pk > vb.peak) vb.peak = pk;
    // zero crossings with hysteresis, oldest to newest
    float hy = fmaxf(vb.rms * 0.5f, 0.004f);
    int state = 0, cross = 0; uint32_t t_first = 0, t_last = 0;
    for (int i = cnt - 1; i >= 0; i--) {
        int j = (vb.head - 1 - i + VB_N) % VB_N;
        float d = vb.m[j] - mean;
        int s = d > hy ? 1 : d < -hy ? -1 : 0;
        if (s && s != state) {
            if (state) { cross++; if (!t_first) t_first = vb.t[j]; t_last = vb.t[j]; }
            state = s;
        }
    }
    uint32_t span = vb.t[(vb.head - 1 + VB_N) % VB_N] - vb.t[(vb.head - cnt + VB_N) % VB_N];
    vb.rate = span ? (cnt - 1) * 1000.0f / span : 0;
    vb.hz = (cross >= 3 && t_last > t_first && vb.rms > 0.01f) ? (cross - 1) * 500.0f / (t_last - t_first) : 0;
    memmove(vb.hist, vb.hist + 1, 29 * sizeof(float));
    vb.hist[29] = vb.rms;
    if (vb.hn < 30) vb.hn++;
}
static void vb_render() {
    ui_set_textf(vbu.big, "%.2f", vb.rms > 9.99f ? 9.99f : vb.rms);
    ui_set_textf(vbu.peak, "%.2f G", vb.peak);
    ui_set_text(vbu.hz, vb.hz > 0 ? fmt("~%.0f HZ", vb.hz) : "--");
    ui_set_textf(vbu.rate, "%.0f HZ", vb.rate);
    float mx = 0.05f;
    for (int i = 0; i < 30; i++) if (vb.hist[i] > mx) mx = vb.hist[i];
    for (int i = 0; i < 30; i++) {
        int h = (int)(vb.hist[i] / mx * 44); if (h < 1) h = 1;
        lv_obj_set_height(vbu.bars[i], h);
        lv_obj_set_y(vbu.bars[i], 186 - h);
        lv_obj_set_style_bg_color(vbu.bars[i], i == 29 ? P.orange : P.ink, 0);
    }
}
static void vb_enter(lv_obj_t* root) {
    ui_title(root, U_MOD, "VIBRATION", "");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "RMS G", S11, P.soft);
    vbu.big = ui_text(b, 4, 22, "", S44, P.ink);
    ui_text(b, 4, 74, "PEAK", S11, P.soft); vbu.peak = ui_text_r(b, U_R, 74, "", S11, P.ink);
    ui_text(b, 4, 90, "FREQ", S11, P.soft); vbu.hz = ui_text_r(b, U_R, 90, "", S11, P.ink);
    ui_text(b, 4, 106, "SAMPLE RATE", S11, P.soft); vbu.rate = ui_text_r(b, U_R, 106, "", S11, P.soft);
    ui_dash(b, 4, 128, SCR_W - 8);
    int x0 = 4 + (127 - (30 * 4 - 1)) / 2;
    for (int i = 0; i < 30; i++) vbu.bars[i] = ui_rect(b, x0 + i * 4, 185, 3, 1, P.ink);
    vb.n = 0; vb.head = 0; vb.hn = 0; vb.peak = 0; vb.rms = 0; vb.hz = 0; vb.hold = false;
    memset(vb.hist, 0, sizeof vb.hist);
    vb_render();
    ui_keys("HOLD", false, "RESET", false);
}
static bool vb_key(Key k) {
    if (k == K_A_TAP) { vb.hold = !vb.hold; ui_keys(vb.hold ? "LIVE" : "HOLD", false, "RESET", false); return true; }
    if (k == K_B_TAP) { vb.peak = 0; vb_render(); return true; }
    return false;
}
static void vb_tick(uint32_t) {
    float ax, ay, az;
    if (u_accel(&ax, &ay, &az)) {
        vb.m[vb.head] = sqrtf(ax * ax + ay * ay + az * az);
        vb.t[vb.head] = now_ms();
        vb.head = (vb.head + 1) % VB_N;
        if (vb.n < VB_N) vb.n++;
    }
    if (now_ms() - vb.last_calc >= 250) {
        vb.last_calc = now_ms();
        if (!vb.hold) { vb_calc(); vb_render(); }
    }
}
void st_vibe() { printf("#EVT utils.vibe rms=%.4f peak=%.4f hz=%.1f rate=%.0f hold=%d\n", vb.rms, vb.peak, vb.hz, vb.rate, vb.hold); }
const App UAPP_VIBE = {"utils.vibe", "VIBRATION", U_MOD, vb_enter, nullptr, vb_key, vb_tick, false, 0};
