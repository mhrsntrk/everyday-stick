#include "esp_attr.h"
// 01 MEMO: push-to-talk recorder, takes list/player, upload queue.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "memo.h"
#include "xmod.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mbedtls/base64.h"
#include <dirent.h>
#include <unistd.h>
#include <time.h>

extern const App MEMO_TAKES;

static const char* mmss(uint32_t ms) { uint32_t s = ms / 1000; return fmt("%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); }
static const char* take_label(int n) { return n < 100 ? fmt("TAKE %02d", n) : fmt("TAKE %03d", n); }

static const char* upload_state() {
    if (!memo_url_set()) return "NO URL";
    switch (g_sync.st) {
        case SY_CONNECT: return "CONNECTING";
        case SY_SEND: return fmt("SENDING %d/%d", g_sync.done + 1 > g_sync.total ? g_sync.total : g_sync.done + 1, g_sync.total);
        case SY_NOWIFI: if (g_memo_queue) return "NO WI-FI"; break;
        case SY_FAIL: if (g_memo_queue) return g_sync.http > 0 ? fmt("HTTP %d", g_sync.http) : "NET ERROR"; break;
        default: break;
    }
    return g_memo_queue ? "ON WI-FI" : "ALL SENT";
}

// ======================= RECORD =======================
static lv_obj_t *r_take, *r_time, *r_hint, *r_q, *r_free, *r_up, *r_stamp;
static lv_obj_t* r_bars[MEMO_BARS];
static uint32_t r_down_ms, r_seq_drawn;
static bool r_mic_ok;
// Mic power: released after 30 s without a key or a take, and while the screen is off; prepared
// again on wake, or on A down (the take then starts with the codec's ~1 s warm-up).
#define REC_IDLE_MS 30000
static bool r_released;
static uint32_t r_act_ms;
static struct { RecState st; int take, q, sec; uint32_t rows_at; char free_s[12], up[20]; } rd;   // last drawn

static void rec_draw_bars() {
    bool live = g_rec.st == RS_REC;
    int head = g_rec.bar_head;
    for (int i = 0; i < MEMO_BARS; i++) {
        int idx = (head + 1 + i) % MEMO_BARS;   // oldest on the left, newest on the right
        int h = g_rec.bars[idx]; if (h < 1) h = 1; if (h > 28) h = 28;
        lv_obj_set_height(r_bars[i], h);
        lv_obj_set_y(r_bars[i], 84 + (28 - h) / 2);
        lv_color_t c = (i == MEMO_BARS - 1 && live) ? P.red : P.ink;
        lv_obj_set_style_bg_color(r_bars[i], c, 0);
    }
    r_seq_drawn = g_rec.seq;
}

static void rec_rows() {   // each row only when its text changed
    int q = g_memo_queue;
    if (q != rd.q) { rd.q = q; ui_set_text(r_q, q == 1 ? "1 TAKE" : fmt("%d TAKES", q)); }
    char b[20];
    snprintf(b, sizeof b, "%.1f MB", memo_free_mb());
    if (strcmp(b, rd.free_s)) { strlcpy(rd.free_s, b, sizeof rd.free_s); ui_set_text(r_free, b); }
    const char* u = upload_state();
    if (strcmp(u, rd.up)) { strlcpy(rd.up, u, sizeof rd.up); ui_set_text(r_up, u); }
}

static void rec_enter(lv_obj_t* root) {
    lv_obj_t* t = ui_title(root, 1, "MEMO", "");
    r_stamp = ui_stamp(t, SCR_W - 4, 3, "REC", P.redtext, true);
    lv_obj_add_flag(r_stamp, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* b = ui_body(root);
    r_mic_ok = rec_prepare();
    r_released = false; r_act_ms = now_ms();
    rd.st = (RecState)0xFF; rd.take = -1; rd.q = -1; rd.sec = -1; rd.rows_at = 0; rd.free_s[0] = 0; rd.up[0] = 0;
    r_take = ui_text(b, 4, 8, take_label(memo_next_num()), S11, P.soft);
    r_time = ui_text(b, 4, 22, "0:00", S44, P.ink);
    for (int i = 0; i < MEMO_BARS; i++) r_bars[i] = ui_rect(b, 4 + i * 3, 97, 2, 1, P.ink);
    r_hint = ui_text(b, 4, 118, r_mic_ok ? "HOLD A: RECORD" : "MIC ERROR", S11, r_mic_ok ? P.soft : P.redtext);
    ui_dash(b, 4, 134, SCR_W - 8);
    const char* lab[3] = {"QUEUE", "FREE", "UPLOAD"};
    lv_obj_t** val[3] = {&r_q, &r_free, &r_up};
    for (int i = 0; i < 3; i++) {
        ui_text(b, 4, 142 + i * 15, lab[i], S11, P.soft);
        *val[i] = ui_text_r(b, SCR_W - 4, 142 + i * 15, "", S11, P.ink);
    }
    memo_refresh_queue();
    rec_rows();
    rec_draw_bars();
    ui_keys("REC", true, "TAKES", false);
}

static void rec_leave() { rec_release(); }   // saves a take that is still recording

static void rec_tick(uint32_t now) {
    RecState st = g_rec.st;
    bool rec = st == RS_REC;
    static bool was_off = false;
    bool off = power_screen_off();
    if (rec || st == RS_SAVING) r_act_ms = now;
    if (off != was_off) {   // wake: power the mic again so a press records at once
        was_off = off;
        if (!off && r_released) { r_released = false; r_act_ms = now; r_mic_ok = rec_prepare(); }
    }
    if (r_mic_ok && !r_released && !rec_busy() && (off || now - r_act_ms > REC_IDLE_MS)) {
        rec_release();   // codec off until wake / A down
        r_released = true; r_mic_ok = false;
        printf("#EVT memo mic off\n");
    }
    if (!r_mic_ok && !r_released && (r_mic_ok = rec_prepare())) { ui_set_text(r_hint, "HOLD A: RECORD"); rd.st = (RecState)0xFF; }
    if (rec) {
        lv_obj_t* s = r_stamp;
        if ((now / 500) & 1) lv_obj_add_flag(s, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s, LV_OBJ_FLAG_HIDDEN);
        power_activity();
    } else if (rd.st == RS_REC) lv_obj_add_flag(r_stamp, LV_OBJ_FLAG_HIDDEN);
    if (rec || st == RS_SAVING) {
        int sec = (int)(g_rec.ms / 1000);
        if (sec != rd.sec) { rd.sec = sec; ui_set_text(r_time, mmss(g_rec.ms)); }
    }
    if (g_rec.seq != r_seq_drawn) rec_draw_bars();
    // hint + take label: on a state change (or a new take number) only
    if (st != rd.st || ((rec || st == RS_SAVED) && g_rec.take != rd.take)) {
        switch (st) {
            case RS_REC: ui_set_text(r_hint, "RELEASE: SAVE"); ui_set_text(r_take, take_label(g_rec.take)); break;
            case RS_SAVING: ui_set_text(r_hint, "SAVING"); break;
            case RS_SAVED: ui_set_text(r_hint, fmt("SAVED %s", take_label(g_rec.take))); ui_set_text(r_take, take_label(memo_next_num())); break;
            case RS_SHORT: ui_set_text(r_hint, "TOO SHORT: HOLD"); break;
            case RS_FULL: ui_set_text(r_hint, "STORAGE FULL"); break;
            case RS_ERROR: ui_set_text(r_hint, "MIC ERROR"); break;
            default: break;
        }
        if (st != rd.st) { rec_draw_bars(); if (st != RS_REC && st != RS_SAVING) rd.sec = -1; }
        rd.st = st; rd.take = g_rec.take;
        rd.rows_at = 0;   // state changes (a save) refresh the rows at once
    }
    if (!rd.rows_at || now - rd.rows_at >= 1000) { rd.rows_at = now ? now : 1; rec_rows(); }
}

static bool rec_key(Key k) {
    switch (k) {
        case K_A_DOWN:
            r_act_ms = now_ms();
            if (!r_mic_ok) { r_released = false; r_mic_ok = rec_prepare(); if (!r_mic_ok) return true; }
            if (rec_start(0, false)) { r_down_ms = now_ms(); ui_set_text(r_time, "0:00"); }
            return true;
        case K_A_TAP:
        case K_A_UP:
            if (g_rec.st == RS_REC) rec_stop(now_ms() - r_down_ms < MEMO_MIN_MS);
            return true;
        case K_A_HOLD: return true;
        case K_B_TAP:
            r_act_ms = now_ms();
            if (g_rec.st == RS_REC) rec_stop(now_ms() - r_down_ms < MEMO_MIN_MS);
            nav_push(&MEMO_TAKES);
            return true;
        default: return false;   // hold B = back (leave saves a running take)
    }
}

static const App MEMO_REC = {"memo.rec", "MEMO", 1, rec_enter, rec_leave, rec_key, rec_tick, false, 100};

// ======================= TAKES =======================
#define T_ROWS 7
EXT_RAM_BSS_ATTR static TakeInfo t_list[64];
static int t_n, t_sel, t_top;
static bool t_confirm;
static lv_obj_t* t_body;
// The playing row's time label: playback progress updates this one label, not the whole list.
static lv_obj_t* t_play_lbl;
static int t_play_num = -1, t_play_sec = -1;

static const char* created_short(const char* iso) {
    // "2026-12-20T14:58:00Z" UTC -> local "12-20 14:58"
    int Y, M, D, h, m, s;
    if (sscanf(iso, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return "NO DATE";
    struct tm tm = {};
    tm.tm_year = Y - 1900; tm.tm_mon = M - 1; tm.tm_mday = D; tm.tm_hour = h; tm.tm_min = m; tm.tm_sec = s;
    time_t t = mktime(&tm) + tz_offset_min() * 60;   // TZ is UTC on this device
    gmtime_r(&t, &tm);
    return fmt("%02d-%02d %02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
}

static void takes_render() {
    lv_obj_clean(t_body);
    t_play_lbl = nullptr; t_play_num = g_play.playing ? g_play.num : -1; t_play_sec = (int)(g_play.pos_ms / 1000);
    if (t_confirm && t_n) {
        TakeInfo& ti = t_list[t_sel];
        ui_title_sub("DELETE");
        ui_text(t_body, 4, 8, "DELETE", S22, P.ink);
        ui_text(t_body, 4, 32, fmt("%s?", take_label(ti.num)), S22, P.ink);
        ui_text(t_body, 4, 62, fmt("%s  %s", mmss(ti.ms), ti.created[0] ? created_short(ti.created) : ""), S11, P.soft);
        if (!ti.uploaded) ui_stamp(t_body, 4, 80, "NOT UPLOADED", P.redtext);
        ui_dash(t_body, 4, 100, SCR_W - 8);
        ui_text(t_body, 4, 108, "HOLD A: DELETE", S11, P.soft);
        ui_text(t_body, 4, 123, "B: KEEP", S11, P.soft);
        ui_keys("DELETE", true, "KEEP", false);
        return;
    }
    ui_title_sub(t_n ? fmt("%d/%d", t_sel + 1, t_n) : "0");
    if (!t_n) {
        ui_text(t_body, 4, 8, "NO TAKES YET", S11, P.ink);
        ui_text(t_body, 4, 23, "HOLD A IN MEMO", S11, P.soft);
        ui_text(t_body, 4, 36, "REC TO RECORD", S11, P.soft);
        ui_keys("", false, "", false);
        return;
    }
    if (t_sel < t_top) t_top = t_sel;
    if (t_sel >= t_top + T_ROWS) t_top = t_sel - T_ROWS + 1;
    for (int i = 0; i < T_ROWS && t_top + i < t_n; i++) {
        int idx = t_top + i;
        TakeInfo& ti = t_list[idx];
        bool sel = idx == t_sel;
        lv_obj_t* r = ui_rect(t_body, 0, i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        bool playing = g_play.playing && g_play.num == ti.num;
        ui_text(r, 4, 1, take_label(ti.num), S11, ink);
        lv_obj_t* tl = ui_text_r(r, SCR_W - 4, 1, playing ? fmt("%s/%s", mmss(g_play.pos_ms), mmss(ti.ms)) : mmss(ti.ms), S11, ink);
        if (playing) t_play_lbl = tl;
        ui_text(r, 4, 12, ti.created[0] ? created_short(ti.created) : "NO DATE", S11, soft);
        ui_text_r(r, SCR_W - 4, 12, ti.uploaded ? "SENT" : "QUEUED", S11, soft);
    }
    if (t_n > T_ROWS) {
        int h = T_ROWS * 24, th = h * T_ROWS / t_n; if (th < 6) th = 6;
        ui_rect(t_body, SCR_W - 2, (h - th) * t_top / (t_n - T_ROWS), 2, th, P.ink);
    }
    ui_text(t_body, 4, 176, "HOLD A: DELETE", S11, P.soft);
    ui_keys(g_play.playing ? "STOP" : "PLAY", false, "NEXT", false);
}

static void takes_load() {
    t_n = memo_list(t_list, 64);
    if (t_sel >= t_n) t_sel = t_n ? t_n - 1 : 0;
}

static void takes_enter(lv_obj_t* root) {
    ui_title(root, 1, "TAKES", "");
    t_body = ui_body(root);
    t_confirm = false;
    takes_load();
    t_sel = t_n ? t_n - 1 : 0;   // newest
    takes_render();
}
static void takes_leave() { play_stop(); t_confirm = false; }

static void takes_tick(uint32_t) {
    static bool was_playing = false;
    static int saved_take = -1;
    if (g_play.playing) power_activity();
    // a take saved in the background (recorder finishing after B, or memo rec over CLI)
    if (g_rec.st == RS_SAVED && g_rec.take != saved_take) {
        saved_take = g_rec.take;
        if (!t_confirm && !g_play.playing) { takes_load(); takes_render(); }
    }
    bool playing = g_play.playing;
    if (!t_confirm) {
        if (playing != was_playing || (playing && g_play.num != t_play_num)) takes_render();
        else if (playing && t_play_lbl) {
            int sec = (int)(g_play.pos_ms / 1000);
            if (sec != t_play_sec) {   // right-aligned label: ui_text_r pins its right edge
                t_play_sec = sec;
                const TakeInfo* ti = nullptr;
                for (int i = 0; i < t_n; i++) if (t_list[i].num == t_play_num) ti = &t_list[i];
                if (ti) ui_set_text(t_play_lbl, fmt("%s/%s", mmss(g_play.pos_ms), mmss(ti->ms)));
            }
        }
    }
    was_playing = playing;
}

static bool takes_key(Key k) {
    if (t_confirm) {
        if (k == K_A_HOLD) {
            int num = t_list[t_sel].num;
            play_stop();
            memo_delete(num);
            printf("#EVT memo deleted %03d\n", num);
            t_confirm = false;
            takes_load();
            takes_render();
            return true;
        }
        if (k == K_B_TAP || k == K_A_TAP) { t_confirm = false; takes_render(); return true; }
        return k == K_A_UP || k == K_A_DOWN;
    }
    if (!t_n) return false;
    switch (k) {
        case K_A_TAP:
            if (g_play.playing) play_stop(); else play_start(t_list[t_sel].num);
            takes_render();
            return true;
        case K_A_HOLD:
            if (g_play.playing) play_stop();
            t_confirm = true;
            takes_render();
            return true;
        case K_B_TAP:
            if (g_play.playing) play_stop();
            t_sel = (t_sel + 1) % t_n; takes_render(); return true;
        default: return false;
    }
}

const App MEMO_TAKES = {"memo.takes", "TAKES", 1, takes_enter, takes_leave, takes_key, takes_tick, false, 250};

// ======================= SYNC =======================
static lv_obj_t *s_body;
// Rebuild only when something shown changed. memo_url_set() is an NVS read: refreshed every 5 s.
static struct { bool url; uint32_t url_at; uint32_t sig; } sy;
static uint32_t sync_sig() {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    mix((uint32_t)g_memo_queue); mix(sy.url); mix(g_sync.st); mix((uint32_t)g_sync.done); mix((uint32_t)g_sync.total);
    mix((uint32_t)g_sync.http); mix((uint32_t)g_sync.ok); mix((uint32_t)g_sync.fail);
    return h;
}
static void sync_render() {
    lv_obj_clean(s_body);
    sy.url = memo_url_set(); sy.url_at = now_ms() | 1;
    sy.sig = sync_sig();
    int q = g_memo_queue;
    ui_title_sub(fmt("%dQ", q));
    if (!sy.url) {
        ui_text(s_body, 4, 8, "NO URL", S22, P.ink);
        ui_text(s_body, 4, 38, "SET memo_url", S11, P.ink);
        ui_text(s_body, 4, 51, "VIA CLI:", S11, P.ink);
        ui_dash(s_body, 4, 70, SCR_W - 8);
        ui_text(s_body, 4, 78, "cfg set memo_url", S11, P.soft);
        ui_text(s_body, 4, 91, "  https://...", S11, P.soft);
        ui_text(s_body, 4, 104, "cfg set memo_token", S11, P.soft);
        ui_text(s_body, 4, 117, "  <token>", S11, P.soft);
        ui_keys("RETRY", false, "TAKES", false);
        return;
    }
    const char* big = "READY";
    switch (g_sync.st) {
        case SY_CONNECT: big = "WI-FI.."; break;
        case SY_SEND: big = "SENDING"; break;
        case SY_DONE: big = q ? "READY" : "ALL SENT"; break;
        case SY_NOWIFI: big = "NO WI-FI"; break;
        case SY_FAIL: big = g_sync.http > 0 ? fmt("HTTP %d", g_sync.http) : "NET ERR"; break;
        default: break;
    }
    ui_text(s_body, 4, 8, "UPLOAD", S11, P.soft);
    ui_text(s_body, 4, 22, big, S22, P.ink);
    if (g_sync.st == SY_SEND || g_sync.st == SY_DONE || g_sync.st == SY_FAIL) {
        int w = SCR_W - 8;
        lv_obj_t* bar = ui_box(s_body, 4, 52, w, 9, P.ink);
        int tot = g_sync.total ? g_sync.total : 1;
        int fw = (w - 2) * g_sync.done / tot;
        if (fw > 0) ui_rect(bar, 1, 1, fw, 7, P.ink);
        if (g_sync.st == SY_SEND && g_sync.done < g_sync.total) {
            int cw = (w - 2) / tot; if (cw < 1) cw = 1;
            if (1 + fw + cw > w - 1) cw = w - 2 - fw;
            if (cw > 0) ui_rect(bar, 1 + fw, 1, cw, 7, P.orange);
        }
    }
    ui_dash(s_body, 4, 72, SCR_W - 8);
    struct { const char* l; const char* v; } rows[] = {
        {"QUEUE", q == 1 ? "1 TAKE" : fmt("%d TAKES", q)},
        {"SENT", fmt("%d", g_sync.ok)},
        {"FAILED", fmt("%d", g_sync.fail)},
        {"KEEP", cfg_num("memo_keep", 1) ? "YES" : "DELETE"},
        {"FORMAT", "OPUS 16K"},
    };
    for (int i = 0; i < 5; i++) {
        ui_text(s_body, 4, 80 + i * 15, rows[i].l, S11, P.soft);
        ui_text_r(s_body, SCR_W - 4, 80 + i * 15, rows[i].v, S11, P.ink);
    }
    ui_keys("SYNC", false, "TAKES", false);
}
static void sync_enter(lv_obj_t* root) {
    ui_title(root, 1, "SYNC", "");
    s_body = ui_body(root);
    memo_refresh_queue();
    if (memo_url_set()) { g_sync.st = SY_CONNECT; memo_sync_submit(); }
    sync_render();
}
static void sync_tick(uint32_t now) {
    if (now - sy.url_at > 5000) { sy.url = memo_url_set(); sy.url_at = now | 1; }
    if (sync_sig() != sy.sig) sync_render();
}
static bool sync_key(Key k) {
    if (k == K_A_TAP) { if (memo_url_set()) { g_sync.st = SY_CONNECT; memo_sync_submit(); } sync_render(); return true; }
    if (k == K_B_TAP) { nav_push(&MEMO_TAKES); return true; }
    return false;
}
// No leave(): an upload in progress may finish while the user is on the launcher
// or a menu; the job stops itself (and leaves Wi-Fi alone) when another app opens.
static const App MEMO_SYNC = {"memo.sync", "SYNC", 1, sync_enter, nullptr, sync_key, sync_tick, false, 500};

// ======================= CLI =======================
static void c_memo(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "ls")) {
        EXT_RAM_BSS_ATTR static TakeInfo l[64];
        int n = memo_list(l, 64);
        for (int i = 0; i < n; i++)
            printf("%03d ms=%u bytes=%u created=%s up=%d\n", l[i].num, (unsigned)l[i].ms, (unsigned)l[i].bytes,
                   l[i].created[0] ? l[i].created : "-", l[i].uploaded);
        printf("takes=%d pending=%d free=%.2fMB next=%03d\n", n, memo_pending(), memo_free_mb(), memo_next_num());
        return;
    }
    if (!strcmp(sub, "get") && argc > 2) {
        int num = atoi(argv[2]);
        FILE* f = fopen(memo_path(num, "opus"), "rb");
        if (!f) { printf("ERR no take %03d\n", num); return; }
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        printf("#FILE %03d.opus %ld\n", num, sz);
        static unsigned char in[540], out[800];
        size_t n, olen;
        while ((n = fread(in, 1, sizeof in, f)) > 0) {
            mbedtls_base64_encode(out, sizeof out, &olen, in, n);
            out[olen] = 0;
            printf("%s\n", out);
        }
        fclose(f);
        fflush(stdout);
        return;
    }
    if (!strcmp(sub, "rec") && argc > 2) {
        int s = atoi(argv[2]);
        if (s < 1 || s > MEMO_MAX_MS / 1000) { printf("ERR seconds 1..%d\n", MEMO_MAX_MS / 1000); return; }
        if (!rec_start((uint32_t)s * 1000, true)) { printf("ERR recorder busy or mic failed\n"); return; }
        printf("recording %ds as %03d (wait for #EVT memo saved)\n", s, g_rec.take);
        return;
    }
    if (!strcmp(sub, "stop")) { rec_stop(false); printf("ok\n"); return; }
    if (!strcmp(sub, "up")) {
        if (!memo_url_set()) { printf("ERR memo_url not set\n"); return; }
        memo_sync_submit(); printf("sync queued (wait for #EVT memo sync)\n"); return;
    }
    if (!strcmp(sub, "del") && argc > 2) {   // "del last": the newest take (test scripts clean up after themselves)
        int num = atoi(argv[2]);
        if (!strcmp(argv[2], "last")) { static TakeInfo all[64]; int n = memo_list(all, 64); num = n ? all[n - 1].num : -1; }
        fputs(num > 0 && memo_delete(num) ? "ok\n" : "ERR no such take\n", stdout);
        return;
    }
    if (!strcmp(sub, "play") && argc > 2) { fputs(play_start(atoi(argv[2])) ? "playing\n" : "ERR busy\n", stdout); return; }
    printf("usage: memo ls | get <n> | rec <s> | stop | up | del <n> | play <n>\n");
}

static const char* memo_info_str() {
    static char b[6];
    int q = g_memo_queue;
    if (q <= 0) return "";
    snprintf(b, sizeof b, q > 99 ? "99Q" : "%dQ", q);
    return b;
}

void memo_apps_register() {
    modules_add_child(1, &MEMO_REC);
    modules_add_child(1, &MEMO_TAKES);
    modules_add_child(1, &MEMO_SYNC);
    modules_set_info(1, memo_info_str);
    // drop half-written takes from a power loss during save
    if (DIR* d = opendir(MEMO_DIR)) {
        struct dirent* e;
        char p[300];
        while ((e = readdir(d))) if (strstr(e->d_name, ".tmp")) { snprintf(p, sizeof p, MEMO_DIR "/%s", e->d_name); unlink(p); }
        closedir(d);
    }
    memo_refresh_queue();
    cli_register("memo", c_memo, "memo ls|get <n>|rec <s>|stop|up|del <n>|del last|play <n>");
}
