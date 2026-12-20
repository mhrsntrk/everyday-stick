#include "esp_attr.h"
// 07 UTILS: METRONOME, DB METER, TUNER, TONE, MORSE (ES8311 speaker / mic, never both).
#include "utils_common.h"
#include <M5Unified.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* NOTE[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

// ---------------- shared mic capture (two buffers, polled from tick) ----------------
#define MIC_RATE 16000
#define MIC_N 2048
EXT_RAM_BSS_ATTR static int16_t s_mbuf[2][MIC_N];
static int s_mnext = 0, s_mlen = 1024;
static bool s_mic = false;
static void mic_start(int len) {
    u_snd_end();
    if (M5.Speaker.isRunning()) M5.Speaker.end();
    s_mlen = len;
    s_mic = M5.Mic.begin();
    s_mnext = 0;
    if (s_mic) { M5.Mic.record(s_mbuf[0], s_mlen, MIC_RATE); M5.Mic.record(s_mbuf[1], s_mlen, MIC_RATE); }
}
static void mic_stop() { if (s_mic) { M5.Mic.end(); s_mic = false; } }
// Returns a finished buffer (and re-queues it), or nullptr.
static int16_t* mic_poll() {
    if (!s_mic || M5.Mic.isRecording() >= 2) return nullptr;
    int16_t* done = s_mbuf[s_mnext];
    EXT_RAM_BSS_ATTR static int16_t work[MIC_N];
    memcpy(work, done, s_mlen * sizeof(int16_t));
    M5.Mic.record(done, s_mlen, MIC_RATE);
    s_mnext ^= 1;
    return work;
}
// Integer accumulation (the S3 FPU is single precision only; doubles are emulated in software).
static float rms_of(const int16_t* x, int n, float* mean_out = nullptr) {
    if (n <= 0) { if (mean_out) *mean_out = 0; return 0; }
    int64_t s = 0, ss = 0;
    for (int i = 0; i < n; i++) { int32_t v = x[i]; s += v; ss += v * v; }
    float mean = (float)s / n;
    float var = (float)(ss * n - s * s) / ((float)n * n);   // exact in int64 for n <= 2048
    if (mean_out) *mean_out = mean;
    return var > 0 ? sqrtf(var) : 0;
}

// =====================================================================
// METRONOME (FreeRTOS task for timing, 4/4 accent on beat 1)
// =====================================================================
static struct { volatile bool run = false, alive = false; volatile int bpm = 120; volatile uint32_t beat = 0; uint32_t taps[4]; int ntap = 0; } mt;
static struct { lv_obj_t *bpm, *name, *cells[4]; int shown = -2, bpm_shown = -1; } mu;
static bool s_mt_dirty;     // bpm changed since the last NVS write
static uint32_t s_mt_at;
static void mt_task(void*) {
    uint32_t next = now_ms();
    while (mt.run) {
        uint32_t now = now_ms();
        if ((int32_t)(now - next) >= 0) {
            bool acc = (mt.beat % 4) == 0;
            M5.Speaker.tone(acc ? 1760 : 880, acc ? 40 : 25, 0, true);
            mt.beat = mt.beat + 1;
            next += 60000u / (uint32_t)mt.bpm;
            if ((int32_t)(now - next) > 0) next = now + 60000u / (uint32_t)mt.bpm;   // fell behind (bpm change)
        }
        vTaskDelay(1);
    }
    mt.alive = false;
    vTaskDelete(nullptr);
}
static const char* tempo_name(int b) {
    return b < 60 ? "LARGO" : b < 76 ? "ADAGIO" : b < 108 ? "ANDANTE" : b < 120 ? "MODERATO" : b < 168 ? "ALLEGRO" : "PRESTO";
}
static void mt_render() {
    if (mu.bpm_shown != mt.bpm) {   // 44 px number + tempo name only when the tempo changes
        mu.bpm_shown = mt.bpm;
        ui_set_textf(mu.bpm, "%d", mt.bpm);
        ui_set_text(mu.name, tempo_name(mt.bpm));
    }
    int cur = mt.run && mt.beat ? (int)((mt.beat - 1) % 4) : -1;
    if (cur == mu.shown) return;
    mu.shown = cur;
    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_bg_color(mu.cells[i], P.orange, 0);
        lv_obj_set_style_bg_opa(mu.cells[i], i == cur ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(mu.cells[i], i == cur ? 0 : 1, 0);
    }
}
static void mt_stop() {
    mt.run = false;
    for (int i = 0; i < 50 && mt.alive; i++) vTaskDelay(1);
    u_snd_end();
}
static void mt_keys() { ui_keys(mt.run ? "STOP" : "START", false, "TAP", false); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void mt_set(int b) { if (b < 40) b = 40; if (b > 240) b = 240; mt.bpm = b; s_mt_dirty = true; s_mt_at = now_ms(); }
static void mt_save() { if (s_mt_dirty) { s_mt_dirty = false; cfg_set_int("metro_bpm", mt.bpm); } }
static void mt_enter(lv_obj_t* root) {
    mt.bpm = clampi(cfg_get_int("metro_bpm", 120), 40, 240);
    ui_title(root, U_MOD, "METRONOME", "4/4");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "TEMPO", S11, P.soft);
    mu.name = ui_text_r(b, U_R, 7, "", S11, P.soft);
    mu.bpm = ui_text(b, 4, 22, "", S44, P.ink);
    ui_text(b, 4 + 84 + 4, 22 + 30, "BPM", S11, P.ink);
    int cw = (127 - 9) / 4;
    for (int i = 0; i < 4; i++) {
        mu.cells[i] = ui_box(b, 4 + i * (cw + 3), 80, cw, 40, P.ink);
        char d[2] = {(char)('1' + i), 0};
        ui_pnum(b, 4 + i * (cw + 3) + 4, 80 + 40 - 9, d, P.ink);
    }
    ui_rect(b, 4 + 4, 80 + 4, cw - 8, 2, P.ink);   // accent bar on beat 1
    ui_dash(b, 4, 132, SCR_W - 8);
    ui_text(b, 4, 140, "ACCENT", S11, P.soft); ui_text_r(b, U_R, 140, "BEAT 1", S11, P.ink);
    ui_text(b, 4, 172, "B TAPS", S11, P.soft); ui_text_r(b, U_R, 172, "SET TEMPO", S11, P.ink);
    mu.shown = -2; mu.bpm_shown = -1;
    mt_render(); mt_keys();
}
static void mt_leave() { mt_stop(); mt_save(); }
static bool mt_key(Key k) {
    if (k == K_A_TAP) {
        if (mt.run) mt_stop();
        else {
            u_snd_begin();
            mt.beat = 0; mt.run = true; mt.alive = true;
            if (xTaskCreatePinnedToCore(mt_task, "metro", 3072, nullptr, 5, nullptr, 1) != pdPASS) { mt.run = false; mt.alive = false; }
        }
        mu.shown = -2; mt_render(); mt_keys(); return true;
    }
    if (k == K_B_TAP) {   // tap tempo: average of the last intervals under 2 s
        uint32_t t = now_ms();
        if (mt.ntap && t - mt.taps[mt.ntap - 1] > 2000) mt.ntap = 0;
        if (mt.ntap == 4) { memmove(mt.taps, mt.taps + 1, 3 * sizeof(uint32_t)); mt.ntap = 3; }
        mt.taps[mt.ntap++] = t;
        if (mt.ntap >= 2) mt_set((int)lroundf(60000.0f * (mt.ntap - 1) / (t - mt.taps[0])));
        mt_render(); return true;
    }
    return false;
}
static void mt_tick(uint32_t) {
    mt_render();
    if (s_mt_dirty && now_ms() - s_mt_at > 1500) mt_save();
}
void st_metro() { printf("#EVT utils.metro run=%d bpm=%d beat=%lu\n", mt.run, mt.bpm, (unsigned long)mt.beat); }
const App UAPP_METRO = {"utils.metro", "METRONOME", U_MOD, mt_enter, mt_leave, mt_key, mt_tick, false, 20};

// =====================================================================
// DB METER (dBFS + cfg db_off -> approx dB SPL; uncalibrated)
// =====================================================================
static struct { float dbfs = -90, spl = 0, peak = 0, acc = 0; int nacc = 0; bool hold = false; float hist[30]; uint32_t last = 0; } dbm;
static struct { BigPair bp; lv_obj_t *peak, *fs, *bars[30]; } dbu;
static int s_db_off = -1;   // NVS read on enter, not per render
static int db_off() { if (s_db_off < 0) s_db_off = clampi(cfg_get_int("db_off", 94), 0, 200); return s_db_off; }
static void db_render() {
    u_bigpair_set(dbu.bp, fmt("%d", (int)lroundf(dbm.spl)), "DB");
    ui_set_textf(dbu.peak, "%d DB", (int)lroundf(dbm.peak));
    ui_set_textf(dbu.fs, "%.1f", dbm.dbfs);
    int mx = 0;
    for (int i = 0; i < 30; i++) if (dbm.hist[i] > dbm.hist[mx]) mx = i;
    for (int i = 0; i < 30; i++) {
        int h = (int)((dbm.hist[i] - 30) * 66 / 80); if (h < 1) h = 1; if (h > 66) h = 66;
        lv_obj_set_height(dbu.bars[i], h);
        lv_obj_set_y(dbu.bars[i], 186 - h);
        lv_obj_set_style_bg_color(dbu.bars[i], i == mx && dbm.hist[i] > 30 ? P.orange : P.ink, 0);
    }
}
static void db_enter(lv_obj_t* root) {
    s_db_off = -1;
    ui_title(root, U_MOD, "DB METER", fmt("OFF %d", db_off()));
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "LEVEL  FAST", S11, P.soft);
    ui_text_r(b, U_R, 7, "~SPL", S11, P.soft);
    u_bigpair_build(dbu.bp, b, 4, 22);
    ui_text(b, 4, 74, "PEAK", S11, P.soft); dbu.peak = ui_text_r(b, U_R, 74, "", S11, P.ink);
    ui_text(b, 4, 90, "DBFS", S11, P.soft); dbu.fs = ui_text_r(b, U_R, 90, "", S11, P.ink);
    ui_dash(b, 4, 112, SCR_W - 8);
    int x0 = 4 + (127 - (30 * 4 - 1)) / 2;
    for (int i = 0; i < 30; i++) { dbu.bars[i] = ui_rect(b, x0 + i * 4, 185, 3, 1, P.ink); dbm.hist[i] = 0; }
    dbm.peak = 0; dbm.hold = false; dbm.nacc = 0; dbm.acc = 0;
    mic_start(1024);
    if (!s_mic) ui_title_sub("NO MIC");
    db_render();
    ui_keys("HOLD", false, "RESET", false);
}
static void db_leave() { mic_stop(); }
static bool db_key(Key k) {
    if (k == K_A_TAP) { dbm.hold = !dbm.hold; ui_keys(dbm.hold ? "LIVE" : "HOLD", false, "RESET", false); return true; }
    if (k == K_B_TAP) { dbm.peak = 0; db_render(); return true; }
    return false;
}
static void db_tick(uint32_t) {
    int16_t* x = mic_poll();
    if (x && !dbm.hold) {
        float r = rms_of(x, s_mlen);
        dbm.acc += r * r; dbm.nacc++;
    }
    if (now_ms() - dbm.last >= 250 && dbm.nacc) {
        dbm.last = now_ms();
        float r = sqrtf(dbm.acc / dbm.nacc);
        dbm.acc = 0; dbm.nacc = 0;
        dbm.dbfs = 20.0f * log10f(r / 32768.0f + 1e-6f);
        dbm.spl = dbm.dbfs + db_off();
        if (dbm.spl < 0) dbm.spl = 0;
        if (dbm.spl > dbm.peak) dbm.peak = dbm.spl;
        memmove(dbm.hist, dbm.hist + 1, 29 * sizeof(float));
        dbm.hist[29] = dbm.spl;
        db_render();
    }
}
void st_db() { printf("#EVT utils.db spl=%.1f dbfs=%.1f peak=%.1f off=%d mic=%d hold=%d\n", dbm.spl, dbm.dbfs, dbm.peak, db_off(), s_mic, dbm.hold); }
// 50 ms poll: two 64 ms mic buffers are queued, so this never starves the capture.
const App UAPP_DB = {"utils.db", "DB METER", U_MOD, db_enter, db_leave, db_key, db_tick, false, 50};

// =====================================================================
// TUNER (YIN pitch detection)
// =====================================================================
static struct { float hz = 0, cents = 0, target = 0; int note = -1; bool hold = false, quiet = true; } tn;
static struct { BigPair bp; lv_obj_t *cents, *hz, *needle, *stamp, *target, *sig; char last[12]; } tnu;
EXT_RAM_BSS_ATTR static float s_yin[513];
static int s_a4 = 0;   // cached tun_a4 (NVS read on enter and when B changes it)
static float tuner_a4() {
    if (!s_a4) { int a = cfg_get_int("tun_a4", 440); s_a4 = a < 400 || a > 480 ? 440 : a; }
    return (float)s_a4;
}
// YIN on the 16 kHz buffer decimated 2:1 to 8 kHz (pair average = crude low-pass; the tuner range
// tops out at ~1.6 kHz). Window 512 + lag 256 at 8 kHz: 31 Hz .. 1.6 kHz, a quarter of the old work;
// the lag is then refined on the 16 kHz samples.
#define YIN_RATE (MIC_RATE / 2)
static float yin(const int16_t* in, int n, float* rms_out) {
    EXT_RAM_BSS_ATTR static float x[MIC_N / 2];
    float mean;
    float r = rms_of(in, n, &mean);
    *rms_out = r;
    if (r < 250) return 0;
    int m = n / 2;
    for (int i = 0; i < m; i++) x[i] = 0.5f * ((float)in[2 * i] + (float)in[2 * i + 1]) - mean;
    const int TMAX = 256;
    int W = m - TMAX;
    if (W > 512) W = 512;
    if (W < 128) return 0;
    s_yin[0] = 1;
    float run = 0;
    int tau_hit = -1;
    for (int tau = 1; tau <= TMAX; tau++) {
        float d = 0;
        for (int j = 0; j < W; j++) { float e = x[j] - x[j + tau]; d += e * e; }
        run += d;
        s_yin[tau] = run > 0 ? d * tau / run : 1;
        if (tau > 5 && tau_hit < 0 && s_yin[tau - 1] < 0.15f && s_yin[tau] >= s_yin[tau - 1]) { tau_hit = tau - 1; break; }
    }
    if (tau_hit < 2) return 0;
    float a = s_yin[tau_hit - 1], b = s_yin[tau_hit], c = s_yin[tau_hit + 1];
    float den = a - 2 * b + c;
    float t = tau_hit + (fabsf(den) > 1e-9f ? 0.5f * (a - c) / den : 0);
    // Refine at the full 16 kHz rate (the 8 kHz lag alone reads ~+3 cents at A4, +10 at A5): raw
    // difference over 7 lags around 2t, parabola through the minimum. ~7k MACs.
    int c0 = (int)lroundf(2 * t);
    const int W2 = 1024;
    if (c0 - 3 < 1 || c0 + 3 + W2 > n) return YIN_RATE / t;
    float dd[7];
    for (int k = 0; k < 7; k++) {
        int lag = c0 - 3 + k;
        float d = 0;
        for (int j = 0; j < W2; j++) { float e = (float)(in[j] - in[j + lag]); d += e * e; }
        dd[k] = d;
    }
    int bi = 1;
    for (int k = 2; k < 6; k++) if (dd[k] < dd[bi]) bi = k;
    float d2 = dd[bi - 1] - 2 * dd[bi] + dd[bi + 1];
    float t2 = (c0 - 3 + bi) + (fabsf(d2) > 1e-9f ? 0.5f * (dd[bi - 1] - dd[bi + 1]) / d2 : 0);
    return t2 > 1 ? MIC_RATE / t2 : YIN_RATE / t;
}
static void tn_render() {
    char s[12];
    if (tn.note < 0) {
        u_bigpair_set(tnu.bp, "-", "");
        ui_set_text(tnu.cents, "");
        ui_set_text(tnu.hz, "-- HZ");
        ui_set_text(tnu.target, "--");
        lv_obj_add_flag(tnu.needle, LV_OBJ_FLAG_HIDDEN);
        strcpy(s, tn.quiet ? "QUIET" : "?");
    } else {
        const char* nm = NOTE[tn.note % 12];
        u_bigpair_set(tnu.bp, fmt("%c", nm[0]), fmt("%s%d", nm[1] ? "#" : "", tn.note / 12 - 1));
        ui_set_textf(tnu.cents, "%+d", (int)lroundf(tn.cents));
        ui_set_textf(tnu.hz, "%.1f HZ", tn.hz);
        ui_set_textf(tnu.target, "%.2f HZ", tn.target);
        float c = tn.cents < -50 ? -50 : tn.cents > 50 ? 50 : tn.cents;
        lv_obj_clear_flag(tnu.needle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_x(tnu.needle, 4 + (int)lroundf((c + 50) * 126 / 100) - 1);
        strcpy(s, fabsf(tn.cents) <= 5 ? "IN TUNE" : tn.cents < 0 ? "FLAT" : "SHARP");
    }
    ui_set_text(tnu.sig, tn.quiet ? "QUIET" : "OK");
    if (strcmp(s, tnu.last)) {
        strcpy(tnu.last, s);
        lv_obj_clean(tnu.stamp);
        if (tn.note >= 0) u_stamp(tnu.stamp, 80, 0, s, !strcmp(s, "IN TUNE") ? P.green : P.ink, true);
    }
}
static void tn_enter(lv_obj_t* root) {
    s_a4 = 0;
    ui_title(root, U_MOD, "TUNER", fmt("A4=%d", (int)tuner_a4()));
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 7, "NOTE", S11, P.soft);
    ui_text_r(b, U_R, 7, "CENTS", S11, P.soft);
    u_bigpair_build(tnu.bp, b, 4, 22);
    tnu.cents = ui_text_r(b, U_R, 22, "", S22, P.ink);
    tnu.hz = ui_text_r(b, U_R, 52, "", S11, P.soft);
    // needle scale: -50..+50 cents over 126 px
    ui_hline(b, 4, 104, 127, P.ink);
    for (int c = -50; c <= 50; c += 10) {
        int x = 4 + (c + 50) * 126 / 100;
        int h = c == 0 ? 9 : (c % 50 == 0 ? 6 : 3);
        ui_rect(b, x, 104 - h, 1, h, P.ink);
    }
    ui_text(b, 4, 108, "-50", S11, P.soft);
    ui_text_r(b, U_R, 108, "+50", S11, P.soft);
    tnu.needle = ui_rect(b, 66, 78, 3, 24, P.orange);
    tnu.stamp = ui_rect(b, U_R - 80, 124, 80, 11, P.paper);
    lv_obj_set_style_bg_opa(tnu.stamp, LV_OPA_TRANSP, 0);
    ui_dash(b, 4, 142, SCR_W - 8);
    ui_text(b, 4, 150, "TARGET", S11, P.soft); tnu.target = ui_text_r(b, U_R, 150, "", S11, P.ink);
    ui_text(b, 4, 166, "SIGNAL", S11, P.soft); tnu.sig = ui_text_r(b, U_R, 166, "", S11, P.ink);
    tnu.last[0] = 0;
    tn.note = -1; tn.hold = false; tn.quiet = true;
    mic_start(MIC_N);
    if (!s_mic) ui_title_sub("NO MIC");
    tn_render();
    ui_keys("HOLD", false, "A4 REF", false);
}
static void tn_leave() { mic_stop(); }
static bool tn_key(Key k) {
    if (k == K_A_TAP) { tn.hold = !tn.hold; ui_keys(tn.hold ? "LIVE" : "HOLD", false, "A4 REF", false); return true; }
    if (k == K_B_TAP) {
        int a = (int)tuner_a4();
        a = a == 440 ? 442 : a == 442 ? 432 : a == 432 ? 415 : 440;
        cfg_set_int("tun_a4", a);
        s_a4 = a;
        ui_title_sub(fmt("A4=%d", a));
        return true;
    }
    return false;
}
static void tn_tick(uint32_t) {
    int16_t* x = mic_poll();
    if (!x || tn.hold) return;
    float r;
    float f = yin(x, s_mlen, &r);
    tn.quiet = r < 250;
    if (f < 30 || f > 1700) { tn.note = -1; tn_render(); return; }
    float a4 = tuner_a4();
    float midi = 69 + 12 * log2f(f / a4);
    int n = (int)lroundf(midi);
    if (n < 0 || n > 127) { tn.note = -1; tn_render(); return; }
    tn.hz = f; tn.note = n; tn.cents = (midi - n) * 100;
    tn.target = a4 * powf(2, (n - 69) / 12.0f);
    tn_render();
}
void st_tuner() { printf("#EVT utils.tuner hz=%.2f note=%s%d cents=%.1f a4=%d quiet=%d mic=%d\n", tn.note >= 0 ? tn.hz : 0, tn.note >= 0 ? NOTE[tn.note % 12] : "-", tn.note >= 0 ? tn.note / 12 - 1 : 0, tn.cents, (int)tuner_a4(), tn.quiet, s_mic); }
// 50 ms poll: buffers are 128 ms, two queued.
const App UAPP_TUNER = {"utils.tuner", "TUNER", U_MOD, tn_enter, tn_leave, tn_key, tn_tick, false, 50};

// =====================================================================
// TONE (20 Hz - 20 kHz, 4 waveforms)
// =====================================================================
static uint8_t s_wav[4][32];
static const char* WAVE[4] = {"SINE", "SQUARE", "TRIANGLE", "SAW"};
static const int T_STEPS[] = {20, 50, 100, 200, 440, 1000, 2000, 5000, 10000, 15000, 20000};
static struct { float hz = 440; int wave = 0; bool on = false; } tg;
static struct { lv_obj_t *lab, *big, *wave, *note, *vol, *dots[32]; } tgu;
static void tg_tables() {
    static bool done = false;
    if (done) return;
    done = true;
    for (int i = 0; i < 32; i++) {
        float p = i / 32.0f;
        s_wav[0][i] = (uint8_t)lroundf(128 + 100 * sinf(p * 6.2831853f));
        s_wav[1][i] = i < 16 ? 210 : 46;
        s_wav[2][i] = (uint8_t)lroundf(p < 0.5f ? 28 + 400 * p : 228 - 400 * (p - 0.5f));
        s_wav[3][i] = (uint8_t)lroundf(28 + 200 * p);
    }
}
static void tg_play() {
    if (!tg.on) return;
    u_snd_begin();
    M5.Speaker.tone(tg.hz, UINT32_MAX, 0, true, s_wav[tg.wave], 32, false);
}
static void tg_render() {
    if (tg.hz >= 10000) { ui_set_text(tgu.lab, "FREQ KHZ"); ui_set_textf(tgu.big, "%.1f", tg.hz / 1000); }
    else { ui_set_text(tgu.lab, "FREQ HZ"); ui_set_textf(tgu.big, "%d", (int)lroundf(tg.hz)); }
    ui_set_text(tgu.wave, WAVE[tg.wave]);
    float midi = 69 + 12 * log2f(tg.hz / 440);
    int n = (int)lroundf(midi);
    if (n >= 0 && n <= 127) ui_set_textf(tgu.note, "%s%d %+d", NOTE[n % 12], n / 12 - 1, (int)lroundf((midi - n) * 100));
    else ui_set_text(tgu.note, "--");
    ui_set_text(tgu.vol, power_info().usb ? "63%" : "50%");
    for (int i = 0; i < 32; i++) lv_obj_set_y(tgu.dots[i], 186 - 1 - (s_wav[tg.wave][i] - 28) * 38 / 200);
    ui_title_sub(tg.on ? "ON" : "");
}
static void tg_keys() { ui_keys(tg.on ? "STOP" : "PLAY", false, "STEP", false); }
static void tg_enter(lv_obj_t* root) {
    tg_tables();
    tg.hz = clampi(cfg_get_int("tone_hz", 440), 20, 20000); tg.wave = cfg_get_int("tone_w", 0) & 3; tg.on = false;
    ui_title(root, U_MOD, "TONE", "");
    lv_obj_t* b = ui_body(root);
    tgu.lab = ui_text(b, 4, 7, "", S11, P.soft);
    tgu.big = ui_text(b, 4, 22, "", S44, P.ink);
    ui_text(b, 4, 74, "WAVE", S11, P.soft); tgu.wave = ui_text_r(b, U_R, 74, "", S11, P.ink);
    ui_text(b, 4, 90, "NOTE", S11, P.soft); tgu.note = ui_text_r(b, U_R, 90, "", S11, P.ink);
    ui_text(b, 4, 106, "VOLUME", S11, P.soft); tgu.vol = ui_text_r(b, U_R, 106, "", S11, P.ink);
    ui_text(b, 4, 122, "HOLD A: WAVE", S11, P.soft);
    ui_dash(b, 4, 140, SCR_W - 8);
    for (int i = 0; i < 32; i++) tgu.dots[i] = ui_rect(b, 4 + i * 4, 170, 2, 2, P.ink);
    tg_render(); tg_keys();
}
static bool s_tg_dirty;   // tone_hz / tone_w changed since the last NVS write
static uint32_t s_tg_at;
static void tg_save() {
    if (!s_tg_dirty) return;
    s_tg_dirty = false;
    cfg_set_int("tone_hz", (int)lroundf(tg.hz)); cfg_set_int("tone_w", tg.wave);
}
static void tg_leave() { tg.on = false; u_snd_end(); tg_save(); }
static void tg_set(float hz) {
    if (hz < 20) hz = 20;
    if (hz > 20000) hz = 20000;
    tg.hz = hz; s_tg_dirty = true; s_tg_at = now_ms();
    tg_play();
}
static void tg_tick(uint32_t) { if (s_tg_dirty && now_ms() - s_tg_at > 1500) tg_save(); }
static bool tg_key(Key k) {
    if (k == K_A_TAP) { tg.on = !tg.on; if (tg.on) tg_play(); else u_snd_end(); }
    else if (k == K_A_HOLD) { tg.wave = (tg.wave + 1) & 3; s_tg_dirty = true; s_tg_at = now_ms(); tg_play(); }
    else if (k == K_B_TAP) {
        int n = T_STEPS[0];
        for (int s : T_STEPS) if (s > tg.hz + 0.5f) { n = s; break; }
        tg_set(n);
    }
    else return false;
    tg_render(); tg_keys();
    return true;
}
void st_tone() { printf("#EVT utils.tone on=%d hz=%.1f wave=%s\n", tg.on, tg.hz, WAVE[tg.wave]); }
const App UAPP_TONE = {"utils.tone", "TONE", U_MOD, tg_enter, tg_leave, tg_key, tg_tick, false, 500};

// =====================================================================
// MORSE (trainer + flasher)
// =====================================================================
static const char* MCODE[36] = {".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--",
                                "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--..",
                                "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----."};
static const char* PRESET[] = {"SOS", "HELLO", "CQ CQ", "73", "OK"};
#define M_NPRE 5
#define M_NITEMS (1 + M_NPRE + 36)
static struct { int item = 0; bool play = false; int seg = 0, nseg = 0; uint32_t seg_end = 0; char text[24]; } mo;
EXT_RAM_BSS_ATTR static struct { uint16_t dur; uint8_t on, ch; } s_seg[400];
static struct { lv_obj_t *lab, *big, *pat, *info, *lamp; } mou;
static const char* m_code(char c) {
    if (c >= 'A' && c <= 'Z') return MCODE[c - 'A'];
    if (c >= '0' && c <= '9') return MCODE[26 + c - '0'];
    return nullptr;
}
static void m_item_text(int i, char* out, size_t n) {
    if (i == 0) {
        if (!cfg_get("morse_name", out, n)) strlcpy(out, "EVERYDAY", n);
        for (char* p = out; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    } else if (i <= M_NPRE) strlcpy(out, PRESET[i - 1], n);
    else { int k = i - 1 - M_NPRE; out[0] = k < 26 ? 'A' + k : '0' + (k - 26); out[1] = 0; }
}
static void m_pattern(char c, char* out) {   // ".-" -> "· -" readable dots
    const char* code = m_code(c);
    out[0] = 0;
    if (!code) return;
    for (const char* p = code; *p; p++) { strcat(out, *p == '.' ? U_DOT : "-"); }
}
static void m_build() {
    int unit = 1200 / clampi(cfg_get_int("morse_wpm", 12), 5, 40);
    mo.nseg = 0;
    for (int ci = 0; mo.text[ci] && mo.nseg < 390; ci++) {
        char c = mo.text[ci];
        if (c == ' ') { s_seg[mo.nseg++] = {(uint16_t)(unit * 4), 0, (uint8_t)ci}; continue; }   // 3 already added + 4 = 7
        const char* code = m_code(c);
        if (!code) continue;
        for (const char* p = code; *p; p++) {
            s_seg[mo.nseg++] = {(uint16_t)(unit * (*p == '.' ? 1 : 3)), 1, (uint8_t)ci};
            s_seg[mo.nseg++] = {(uint16_t)(unit * (p[1] ? 1 : 3)), 0, (uint8_t)ci};
        }
    }
}
static void m_lamp(bool on) {
    lv_obj_set_style_bg_opa(mou.lamp, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}
static void m_render() {
    m_item_text(mo.item, mo.text, sizeof mo.text);
    bool single = mo.text[1] == 0;
    ui_set_text(mou.lab, mo.item == 0 ? "NAME" : mo.item <= M_NPRE ? "TEXT" : "LETTER");
    char shown[10]; strlcpy(shown, mo.text, sizeof shown);
    ui_set_text(mou.big, shown);
    lv_obj_set_style_text_font(mou.big, single ? &font_dm44 : &font_dm22, 0);
    int ci = mo.play && mo.seg >= 0 && mo.seg < mo.nseg ? s_seg[mo.seg].ch : 0;
    if (ci >= (int)strlen(mo.text)) ci = 0;
    char pat[40]; m_pattern(mo.text[ci], pat);
    ui_set_text(mou.pat, pat);
    ui_set_text(mou.info, single ? fmt("%d/%d  WPM %d", mo.item + 1, M_NITEMS, clampi(cfg_get_int("morse_wpm", 12), 5, 40))
                                 : fmt("CHAR %d/%d %c", ci + 1, (int)strlen(mo.text), mo.text[ci]));
    ui_title_sub(fmt("%d/%d", mo.item + 1, M_NITEMS));
}
static void m_stop() { mo.play = false; m_lamp(false); u_snd_end(); }
static void m_keys() { ui_keys(mo.play ? "STOP" : "PLAY", false, "NEXT", false); }
static void mo_enter(lv_obj_t* root) {
    ui_title(root, U_MOD, "MORSE", "");
    lv_obj_t* b = ui_body(root);
    mou.lab = ui_text(b, 4, 7, "", S11, P.soft);
    mou.big = ui_text(b, 4, 22, "", S44, P.ink);
    mou.pat = ui_text(b, 4, 72, "", S22, P.ink);
    mou.info = ui_text(b, 4, 100, "", S11, P.soft);
    mou.lamp = ui_box(b, 4, 118, SCR_W - 8, 68, P.ink);
    lv_obj_set_style_bg_color(mou.lamp, P.ink, 0);
    mo.play = false;
    m_render(); m_lamp(false); m_keys();
}
static void mo_leave() { mo.play = false; u_snd_end(); }   // no LVGL calls in leave
static bool mo_key(Key k) {
    if (k == K_A_TAP) {
        if (mo.play) m_stop();
        else { m_item_text(mo.item, mo.text, sizeof mo.text); m_build(); mo.seg = -1; mo.seg_end = now_ms(); mo.play = mo.nseg > 0; printf("#EVT utils.morse play %s\n", mo.text); }
    } else if (k == K_B_TAP) { m_stop(); mo.item = (mo.item + 1) % M_NITEMS; }
    else return false;
    m_render(); m_keys();
    return true;
}
static void mo_tick(uint32_t) {
    if (!mo.play) return;
    uint32_t now = now_ms();
    if ((int32_t)(now - mo.seg_end) < 0) return;
    mo.seg++;
    if (mo.seg >= mo.nseg) { m_stop(); m_render(); m_keys(); printf("#EVT utils.morse done\n"); return; }
    mo.seg_end = now + s_seg[mo.seg].dur;
    if (s_seg[mo.seg].on) { u_beep(700, s_seg[mo.seg].dur); m_lamp(true); }
    else m_lamp(false);
    if (!s_seg[mo.seg].on) m_render();
}
void st_morse() { printf("#EVT utils.morse item=%d text=%s play=%d seg=%d/%d\n", mo.item, mo.text, mo.play, mo.seg, mo.nseg); }
// 10 ms: the shortest element is 30 ms (40 WPM); the beep itself is timed by the speaker.
const App UAPP_MORSE = {"utils.morse", "MORSE", U_MOD, mo_enter, mo_leave, mo_key, mo_tick, false, 10};
