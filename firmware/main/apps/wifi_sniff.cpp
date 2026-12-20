// Module 03 WIFI: promiscuous-mode monitors. Receive only; nothing here transmits.
// DEAUTH WATCH, PCAP (+ `pcap` CLI), CROWD, FLOCK DETECT, REMOTE ID.
// Promiscuous callbacks run in the Wi-Fi task: they only filter, copy a few bytes and queue them.
#include "wifi_core.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/message_buffer.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "cli.h"
#include "mbedtls/base64.h"

static inline const wifi_promiscuous_pkt_t* PKT(void* b) { return (const wifi_promiscuous_pkt_t*)b; }
static inline int frame_len(const wifi_promiscuous_pkt_t* p) { int l = (int)p->rx_ctrl.sig_len - 4; return l < 0 ? 0 : l; }  // strip FCS

// Scale a 13-channel series so the histogram tallest bar is 15 px (3 px per unit, 5 units).
static void hist_scaled(lv_obj_t* p, int y, const uint32_t* v, int live) {
    uint32_t mx = 0;
    for (int i = 0; i < 13; i++) if (v[i] > mx) mx = v[i];
    int s[13];
    for (int i = 0; i < 13; i++) s[i] = mx <= 5 ? (int)v[i] : (int)((v[i] * 5 + mx - 1) / mx);
    wf_hist(p, y, s, live, 3);
}

// =====================================================================
// DEAUTH WATCH
// =====================================================================
struct DaEvt { uint8_t bssid[6]; uint8_t ch; uint8_t sub; };
struct DaSrc { uint8_t bssid[6]; uint32_t n; uint8_t ch; };
static QueueHandle_t da_q;
static volatile uint32_t da_ch_raw[14];
static uint32_t da_ch[13], da_total = 0, da_sec[10], da_sec_id = 0, da_alert_until = 0;
static DaSrc da_src[16];
static int da_nsrc = 0;
static bool da_hop = true, da_alert = false;
static int da_thr = 10;
static lv_obj_t* da_body;
static uint32_t da_last_draw = 0;
static bool da_dirty = true;
static int da_drawn_rate = -1, da_drawn_ch = -1, da_drawn_alert = -1;
static uint32_t da_drawn_sid = 0;

static void da_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t* p = PKT(buf);
    const uint8_t* f = p->payload;
    if (frame_len(p) < 24) return;
    uint8_t fc = f[0];
    if (fc != 0xC0 && fc != 0xA0) return;   // deauthentication / disassociation
    int ch = p->rx_ctrl.channel;
    if (ch >= 1 && ch <= 13) da_ch_raw[ch] = da_ch_raw[ch] + 1;
    DaEvt e;
    memcpy(e.bssid, f + 16, 6);
    e.ch = ch; e.sub = fc;
    xQueueSend(da_q, &e, 0);
}
static int da_rate() { uint32_t s = 0; for (auto v : da_sec) s += v; return (int)s; }
static void da_render() {
    if (!da_body) return;
    da_dirty = false;
    lv_obj_clean(da_body);
    int rate = da_rate(), thr = da_thr;
    int ch = wf_channel_now();
    if (da_alert) {
        ui_rect(da_body, 0, 0, SCR_W, 46, P.red);
        ui_text(da_body, 4, 5, "DEAUTH", S22, P.key);
        ui_text(da_body, 4, 32, fmt("%d/10S  CH%02d", rate, ch), S11, P.key);
    } else {
        ui_text(da_body, 4, 4, "PER 10 S", S11, P.soft);
        ui_text(da_body, 4, 18, fmt("%d", rate), S22, P.ink);
        ui_stamp(da_body, SCR_W - 4, 4, "QUIET", P.green, true);
        ui_text_r(da_body, SCR_W - 4, 29, fmt("ALERT AT %d", thr), S11, P.soft);
    }
    for (int i = 0; i < 13; i++) da_ch[i] = da_ch_raw[i + 1];
    hist_scaled(da_body, 50, da_ch, ch);
    ui_text(da_body, 4, 82, "SOURCES", S11, P.soft);
    ui_text_r(da_body, SCR_W - 4, 82, fmt("ALL %lu", (unsigned long)da_total), S11, P.soft);
    // top 6 sources by count
    int order[16];
    for (int i = 0; i < da_nsrc; i++) order[i] = i;
    for (int i = 1; i < da_nsrc; i++) { int k = order[i], j = i - 1; while (j >= 0 && da_src[order[j]].n < da_src[k].n) { order[j + 1] = order[j]; j--; } order[j + 1] = k; }
    for (int i = 0; i < da_nsrc && i < 6; i++) {
        const DaSrc& s = da_src[order[i]];
        ui_text(da_body, 4, 97 + i * 14, wf_mac_tail(s.bssid), S11, P.ink);
        ui_text_r(da_body, SCR_W - 4, 97 + i * 14, fmt("%lu", (unsigned long)s.n), S11, P.ink);
    }
    if (!da_nsrc) ui_text(da_body, 4, 97, "NONE SEEN", S11, P.soft);
    ui_title_sub(da_hop ? "HOP" : fmt("CH%02d", ch));
}
static void da_reset() {
    memset((void*)da_ch_raw, 0, sizeof da_ch_raw);
    memset(da_sec, 0, sizeof da_sec);
    da_total = 0; da_nsrc = 0; da_alert = false; da_alert_until = 0;
    if (da_q) xQueueReset(da_q);
}
static void da_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "DEAUTH", "HOP");
    da_body = ui_body(root);
    ui_keys("RESET", true, da_hop ? "LOCK" : "HOP", false);
    if (!da_q) da_q = xQueueCreate(64, sizeof(DaEvt));
    da_thr = cfg_get_int("deauth_thr", 10);
    da_reset();
    if (!wf_up() || !wf_promisc(WIFI_PROMIS_FILTER_MASK_MGMT, da_cb, 1)) { ui_text(da_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    da_render();
}
static void da_leave() { wf_leave(); da_body = nullptr; }
static void da_tick(uint32_t now) {
    if (!da_body) return;
    if (da_hop) wf_hop_tick(now, 300);
    uint32_t sid = now / 1000;
    if (sid != da_sec_id) {
        for (uint32_t s = da_sec_id + 1; s <= sid && s <= da_sec_id + 10; s++) da_sec[s % 10] = 0;
        da_sec_id = sid;
    }
    DaEvt e;
    while (xQueueReceive(da_q, &e, 0) == pdTRUE) {
        da_dirty = true;
        da_total++; da_sec[sid % 10]++;
        int i = 0;
        for (; i < da_nsrc; i++) if (!memcmp(da_src[i].bssid, e.bssid, 6)) break;
        if (i == da_nsrc && da_nsrc < 16) { memcpy(da_src[i].bssid, e.bssid, 6); da_src[i].n = 0; da_nsrc++; }
        if (i < da_nsrc) { da_src[i].n++; da_src[i].ch = e.ch; }
    }
    int thr = da_thr;
    int rate = da_rate();
    if (rate >= thr) {
        if (!da_alert) printf("#EVT wifi.deauth alert rate=%d ch=%d\n", rate, wf_channel_now());
        da_alert = true; da_alert_until = now + 10000;
    } else if (da_alert && now > da_alert_until) da_alert = false;
    // Redraw only on change: new frames, rate / alert change, the locked channel changing, or (hopping) once
    // a second so the orange live-channel mark follows the hopper. Nothing while the screen is off.
    int ch = wf_channel_now();
    if (rate != da_drawn_rate || (int)da_alert != da_drawn_alert) da_dirty = true;
    if (ch != da_drawn_ch && (!da_hop || sid != da_drawn_sid)) da_dirty = true;
    if (da_dirty && now - da_last_draw >= 500 && !power_screen_off()) {
        da_last_draw = now; da_drawn_rate = rate; da_drawn_alert = da_alert; da_drawn_ch = ch; da_drawn_sid = sid;
        da_render();
    }
}
static bool da_key(Key k) {
    if (k == K_A_HOLD) { da_reset(); da_render(); return true; }
    if (k == K_B_TAP) { da_hop = !da_hop; ui_keys("RESET", true, da_hop ? "LOCK" : "HOP", false); da_render(); return true; }
    return false;
}
static void da_dump() {
    printf("#EVT wifi.deauth total=%lu rate=%d alert=%d hop=%d ch=%d\n", (unsigned long)da_total, da_rate(), da_alert, da_hop, wf_channel_now());
    for (int i = 0; i < da_nsrc; i++) printf("#EVT wifi.deauth.src %s n=%lu ch=%d\n", wf_mac(da_src[i].bssid), (unsigned long)da_src[i].n, da_src[i].ch);
}
static void da_enter_w(lv_obj_t* r) { g_wf_dump = da_dump; da_enter(r); }
static void da_leave_w() { g_wf_dump = nullptr; da_leave(); }
const App WF_DEAUTH = {"wifi.deauth", "DEAUTH WATCH", WF_MOD, da_enter_w, da_leave_w, da_key, da_tick, false, 50};

// =====================================================================
// PCAP
// =====================================================================
#define PC_SNAP 2400
static MessageBufferHandle_t pc_mb;
static volatile bool pc_rec = false;
static volatile uint32_t pc_seen = 0, pc_drop = 0, pc_saved = 0, pc_bytes = 0;
static int64_t pc_t0_epoch_us = 0, pc_t0_us = 0;
static uint32_t pc_cap = 0, pc_last_seen = 0, pc_fps = 0, pc_fps_t = 0;
static int pc_ch = 6;
static char pc_name[32] = "";
static uint32_t pc_dir_base = 0;          // bytes in /fs/pcap, walked on enter / start / after a stop
static bool pc_dir_stale = false;
static int pc_keys_state = -1, pc_fill_w = -1, pc_fill_rec = -1, pc_name_state = -1;
static lv_obj_t *pc_body, *pc_o_rec, *pc_o_idle, *pc_o_ch, *pc_o_fps, *pc_o_val[4], *pc_o_name, *pc_o_fill, *pc_o_dir;

static void pc_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA) return;
    pc_seen = pc_seen + 1;
    if (!pc_rec) return;
    static uint8_t rec[16 + PC_SNAP];
    const wifi_promiscuous_pkt_t* p = PKT(buf);
    uint32_t len = frame_len(p), incl = len > PC_SNAP ? PC_SNAP : len;
    int64_t ts = pc_t0_epoch_us + (esp_timer_get_time() - pc_t0_us);
    uint32_t hdr[4] = {(uint32_t)(ts / 1000000), (uint32_t)(ts % 1000000), incl, len};
    memcpy(rec, hdr, 16);
    memcpy(rec + 16, p->payload, incl);
    if (xMessageBufferSend(pc_mb, rec, 16 + incl, 0) == 0) pc_drop = pc_drop + 1;
}
static void pc_writer(uint32_t gen, void* arg) {
    FILE* f = (FILE*)arg;
    static uint8_t buf[16 + PC_SNAP];
    uint32_t last_flush = now_ms(), last_sync = last_flush, synced = pc_bytes;
    while (pc_rec && wf_alive(gen)) {
        size_t n = xMessageBufferReceive(pc_mb, buf, sizeof buf, pdMS_TO_TICKS(100));
        if (n) {
            if (pc_bytes + n > pc_cap) { pc_rec = false; printf("#EVT wifi.pcap cap_reached %s\n", pc_name); break; }
            if (fwrite(buf, 1, n, f) != n) { pc_rec = false; printf("#EVT wifi.pcap write_error\n"); break; }
            pc_bytes = pc_bytes + n; pc_saved = pc_saved + 1;
        }
        uint32_t t = now_ms();
        if (t - last_flush > 1000) { fflush(f); last_flush = t; }
        // commit to flash every 64 KB or 10 s, so a crash or power loss keeps the capture so far
        if (pc_bytes - synced >= 64 * 1024 || (t - last_sync > 10000 && pc_bytes != synced)) {
            fflush(f); fsync(fileno(f));
            synced = pc_bytes; last_sync = t; last_flush = t;
        }
    }
    pc_rec = false;
    fclose(f);
    printf("#EVT wifi.pcap closed %s frames=%lu bytes=%lu\n", pc_name, (unsigned long)pc_saved, (unsigned long)pc_bytes);
}
static void pc_stop() {
    if (!pc_rec) return;
    pc_rec = false;
    uint32_t t0 = now_ms();
    while (wf_job_running() && now_ms() - t0 < 1500) vTaskDelay(pdMS_TO_TICKS(10));
}
static bool pc_start() {
    size_t freeb = fs_total() > fs_used() ? fs_total() - fs_used() : 0;
    uint32_t cap = cfg_get_int("pcap_kb", 512) * 1024;
    if (freeb < 64 * 1024) return false;
    if (cap > freeb - 48 * 1024) cap = freeb - 48 * 1024;
    int n = cfg_get_int("pcap_n", 0) + 1;
    cfg_set_int("pcap_n", n);
    snprintf(pc_name, sizeof pc_name, "c%03d_ch%02d.pcap", n % 1000, pc_ch);
    pc_dir_base = fs_dir_bytes("/fs/pcap");   // before the new file exists; SIZE adds pc_bytes while recording
    pc_dir_stale = false;
    FILE* f = fopen(fmt("/fs/pcap/%s", pc_name), "wb");
    if (!f) return false;
    setvbuf(f, nullptr, _IOFBF, 4096);
    uint32_t gh[6] = {0xA1B2C3D4, 0x00040002, 0, 0, PC_SNAP, 105};   // pcap v2.4, LINKTYPE_IEEE802_11
    fwrite(gh, 1, 24, f);
    if (!pc_mb) pc_mb = xMessageBufferCreate(24 * 1024);
    if (!pc_mb) { fclose(f); return false; }
    xMessageBufferReset(pc_mb);
    pc_cap = cap; pc_bytes = 24; pc_saved = 0; pc_drop = 0;
    pc_t0_us = esp_timer_get_time();
    pc_t0_epoch_us = time_valid() ? (int64_t)time(nullptr) * 1000000 : 0;
    pc_rec = true;
    if (!wf_run(pc_writer, f, "wf_pcap", 4096)) { pc_rec = false; fclose(f); return false; }
    printf("#EVT wifi.pcap start %s ch=%d cap=%lu\n", pc_name, pc_ch, (unsigned long)cap);
    return true;
}
static void pc_show(lv_obj_t* o, bool on) {   // touch the flag only on change (each change invalidates)
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == on) { if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); }
}
// Built once in enter; pc_update() only changes text, visibility and the bar width.
static void pc_build() {
    lv_obj_clean(pc_body);
    ui_text(pc_body, 4, 4, "CHANNEL", S11, P.soft);
    pc_o_rec = ui_stamp(pc_body, SCR_W - 4, 4, "REC", P.redtext, true);
    pc_o_idle = ui_text_r(pc_body, SCR_W - 4, 4, "IDLE", S11, P.soft);
    pc_o_ch = ui_text(pc_body, 4, 17, "", S44, P.ink);
    ui_text_r(pc_body, SCR_W - 4, 24, "FRAMES/S", S11, P.soft);
    pc_o_fps = ui_text_r(pc_body, SCR_W - 4, 39, "", S22, P.ink);
    ui_dash(pc_body, 4, 66, SCR_W - 8);
    static const char* const names[4] = {"SEEN", "SAVED", "DROPPED", "SIZE"};
    for (int i = 0; i < 4; i++) {
        ui_text(pc_body, 4, 72 + i * 15, names[i], S11, P.soft);
        pc_o_val[i] = ui_text_r(pc_body, SCR_W - 4, 72 + i * 15, "", S11, P.ink);
    }
    pc_o_name = ui_text(pc_body, 4, 134, "", S11, P.soft);
    lv_obj_t* bar = ui_box(pc_body, 4, 151, SCR_W - 8, 9, P.ink);
    pc_o_fill = ui_rect(bar, 1, 1, 1, 7, P.soft);
    pc_o_dir = ui_text(pc_body, 4, 166, "", S11, P.soft);
    pc_keys_state = -1;
}
static void pc_update() {
    if (!pc_body || !pc_o_ch) return;
    bool rec = pc_rec;
    // the dir walk runs on enter and once after a recording ends (file closed), never per tick
    if (!rec && pc_dir_stale && !wf_job_running()) { pc_dir_base = fs_dir_bytes("/fs/pcap"); pc_dir_stale = false; }
    if (rec) pc_dir_stale = true;
    if (power_screen_off()) return;   // nothing to see; catch up on wake
    pc_show(pc_o_rec, rec && (now_ms() / 500) % 2 == 0);
    pc_show(pc_o_idle, !rec);
    ui_set_textf(pc_o_ch, "%02d", pc_ch);
    ui_set_textf(pc_o_fps, "%lu", (unsigned long)pc_fps);
    ui_set_textf(pc_o_val[0], "%lu", (unsigned long)pc_seen);
    ui_set_textf(pc_o_val[1], "%lu", (unsigned long)pc_saved);
    ui_set_textf(pc_o_val[2], "%lu", (unsigned long)pc_drop);
    ui_set_textf(pc_o_val[3], "%lu/%lu KB", (unsigned long)(pc_bytes / 1024), (unsigned long)(pc_cap / 1024));
    ui_set_text(pc_o_name, pc_name[0] ? pc_name : "NO FILE YET");
    int name_state = pc_name[0] ? 1 : 0;
    if (name_state != pc_name_state) { pc_name_state = name_state; lv_obj_set_style_text_color(pc_o_name, name_state ? P.ink : P.soft, 0); }
    int w = pc_cap ? (int)((uint64_t)pc_bytes * (SCR_W - 10) / pc_cap) : 0;
    if (w > 0) {
        if (w != pc_fill_w) { pc_fill_w = w; lv_obj_set_width(pc_o_fill, w); }
        if ((int)rec != pc_fill_rec) { pc_fill_rec = rec; lv_obj_set_style_bg_color(pc_o_fill, rec ? P.red : P.soft, 0); }
        pc_show(pc_o_fill, true);
    } else pc_show(pc_o_fill, false);
    uint32_t dir = rec ? pc_dir_base + pc_bytes : pc_dir_base;
    ui_set_textf(pc_o_dir, "PCAP DIR %lu KB", (unsigned long)(dir / 1024));
    if (pc_keys_state != (int)rec) { pc_keys_state = rec; ui_keys(rec ? "STOP" : "REC", true, "CH", false); }
}
static void pc_dump() {
    printf("#EVT wifi.pcap rec=%d ch=%d seen=%lu saved=%lu drop=%lu bytes=%lu file=%s\n", pc_rec, pc_ch, (unsigned long)pc_seen,
           (unsigned long)pc_saved, (unsigned long)pc_drop, (unsigned long)pc_bytes, pc_name);
}
static void pc_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "PCAP", "802.11");
    pc_body = ui_body(root);
    pc_o_ch = nullptr;
    g_wf_dump = pc_dump;
    pc_seen = 0; pc_fps = 0; pc_last_seen = 0; pc_fps_t = now_ms(); pc_keys_state = -1;
    if (!wf_up() || !wf_promisc(WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA, pc_cb, pc_ch)) {
        ui_text(pc_body, 4, 8, "RADIO FAILED", S11, P.redtext); ui_keys("", false, "", false); return;
    }
    pc_dir_base = fs_dir_bytes("/fs/pcap"); pc_dir_stale = false;
    pc_fill_w = -1; pc_fill_rec = -1; pc_name_state = -1;
    pc_build();
    pc_update();
}
static void pc_leave() { pc_stop(); wf_leave(); pc_body = nullptr; pc_o_ch = nullptr; g_wf_dump = nullptr; }
static void pc_tick(uint32_t now) {
    if (!pc_body) return;
    if (now - pc_fps_t >= 1000) { pc_fps = (pc_seen - pc_last_seen) * 1000 / (now - pc_fps_t); pc_last_seen = pc_seen; pc_fps_t = now; }
    pc_update();
}
static bool pc_key(Key k) {
    if (k == K_A_HOLD) {
        if (pc_rec) { pc_stop(); pc_dir_stale = true; }
        else if (!pc_start()) ui_title_sub("FLASH FULL");
        pc_update();
        return true;
    }
    if (k == K_B_TAP) {
        pc_ch = pc_ch % 13 + 1;
        if (!wf_channel(pc_ch)) { pc_ch = 1; wf_channel(1); }
        pc_update();
        return true;
    }
    return false;
}
const App WF_PCAP = {"wifi.pcap", "PCAP", WF_MOD, pc_enter, pc_leave, pc_key, pc_tick, false, 250};

// pcap ls | get <name> | rm <name|all>
static void c_pcap(int argc, char** argv) {
    if (argc >= 2 && !strcmp(argv[1], "ls")) {
        DIR* d = opendir("/fs/pcap");
        if (!d) { printf("ERR no /fs/pcap\n"); return; }
        struct dirent* e;
        while ((e = readdir(d))) {
            struct stat st;
            if (!stat(fmt("/fs/pcap/%s", e->d_name), &st)) printf("%s %ld\n", e->d_name, (long)st.st_size);
        }
        closedir(d);
        return;
    }
    if (argc >= 3 && !strcmp(argv[1], "get")) {
        if (strchr(argv[2], '/')) { printf("ERR bad name\n"); return; }
        if (pc_rec && !strcmp(argv[2], pc_name)) { printf("ERR recording\n"); return; }
        FILE* f = fopen(fmt("/fs/pcap/%s", argv[2]), "rb");
        if (!f) { printf("ERR no file\n"); return; }
        fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
        printf("#PCAP %s %ld base64\n", argv[2], size);
        static unsigned char in[384], out[520];
        size_t n; int lines = 0;
        while ((n = fread(in, 1, sizeof in, f)) > 0) {
            size_t olen = 0;
            mbedtls_base64_encode(out, sizeof out, &olen, in, n);
            out[olen] = 0;
            printf("%s\n", out);
            if (++lines % 32 == 0) { fflush(stdout); vTaskDelay(1); }
        }
        fclose(f);
        fflush(stdout);
        return;
    }
    if (argc >= 3 && !strcmp(argv[1], "rm")) {
        if (!strcmp(argv[2], "all")) {
            DIR* d = opendir("/fs/pcap"); struct dirent* e; int k = 0;
            while (d && (e = readdir(d))) if (!(pc_rec && !strcmp(e->d_name, pc_name)) && !unlink(fmt("/fs/pcap/%s", e->d_name))) k++;
            if (d) closedir(d);
            printf("removed %d\n", k);
        } else if (strchr(argv[2], '/')) printf("ERR bad name\n");
        else printf("%s\n", unlink(fmt("/fs/pcap/%s", argv[2])) ? "ERR no file" : "ok");
        return;
    }
    printf("usage: pcap ls | get <name> | rm <name|all>\n");
}

// =====================================================================
// CROWD (probe requests; salted hashes only, never raw MACs)
// =====================================================================
static QueueHandle_t cr_q;
static uint32_t cr_salt = 0;
static uint32_t cr_set[512];
static int cr_count = 0, cr_rand = 0, cr_hist[10], cr_nhist = 0;
static uint32_t cr_probes = 0, cr_min_start = 0, cr_last_draw = 0;
static bool cr_dirty = true;
static int cr_drawn_ch = -1;
static lv_obj_t* cr_body;
static const uint8_t CR_CH[3] = {1, 6, 11};

static void cr_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t* p = PKT(buf);
    if (frame_len(p) < 24 || p->payload[0] != 0x40) return;   // probe request
    const uint8_t* m = p->payload + 10;
    uint32_t h = 2166136261u ^ cr_salt;                          // FNV-1a over salt + MAC
    for (int i = 0; i < 6; i++) { h ^= m[i]; h *= 16777619u; }
    h = (h & ~1u) | ((m[0] & 2) ? 1 : 0);                        // bit 0 carries "randomised MAC"
    if (!h) h = 2;
    xQueueSend(cr_q, &h, 0);
}
static void cr_clear_min() { memset(cr_set, 0, sizeof cr_set); cr_count = 0; cr_rand = 0; }
static void cr_render() {
    if (!cr_body) return;
    cr_dirty = false;
    lv_obj_clean(cr_body);
    ui_text(cr_body, 4, 4, "DEVICES THIS MIN", S11, P.soft);
    ui_text(cr_body, 4, 17, cr_count >= 400 ? "400+" : fmt("%d", cr_count), S44, P.ink);
    ui_text(cr_body, 4, 66, "LAST MIN", S11, P.soft);
    ui_text_r(cr_body, SCR_W - 4, 66, cr_nhist ? fmt("%d", cr_hist[cr_nhist - 1]) : "--", S11, P.ink);
    ui_text(cr_body, 4, 80, "RANDOM MAC", S11, P.soft);
    ui_text_r(cr_body, SCR_W - 4, 80, cr_count ? fmt("%d%%", cr_rand * 100 / cr_count) : "--", S11, P.ink);
    ui_dash(cr_body, 4, 96, SCR_W - 8);
    // 10-minute history: 9 finished minutes + the current one (orange live mark)
    int vals[10], n = 0;
    int start = cr_nhist > 9 ? cr_nhist - 9 : 0;
    for (int i = start; i < cr_nhist; i++) vals[n++] = cr_hist[i];
    vals[n++] = cr_count;
    int mx = 1;
    for (int i = 0; i < n; i++) if (vals[i] > mx) mx = vals[i];
    for (int i = 0; i < n; i++) {
        int slot = 10 - n + i;
        int h = vals[i] * 50 / mx; if (vals[i] && h < 1) h = 1;
        if (h) ui_rect(cr_body, 4 + slot * 13, 152 - h, 10, h, i == n - 1 ? P.orange : P.ink);
    }
    ui_hline(cr_body, 4, 152, SCR_W - 8, P.ink);
    ui_text(cr_body, 4, 156, "-10M", S11, P.soft);
    ui_text_r(cr_body, SCR_W - 4, 156, "NOW", S11, P.soft);
    ui_text(cr_body, 4, 175, fmt("PROBES %lu", (unsigned long)cr_probes), S11, P.soft);
    cr_drawn_ch = wf_channel_now();
    ui_title_sub(fmt("CH%02d", cr_drawn_ch));
}
static void cr_reset() {
    cr_clear_min(); cr_nhist = 0; cr_probes = 0; cr_min_start = now_ms();
    cr_salt = esp_random();
    if (cr_q) xQueueReset(cr_q);
}
static void cr_dump() {
    printf("#EVT wifi.crowd now=%d rand=%d probes=%lu hist=", cr_count, cr_rand, (unsigned long)cr_probes);
    for (int i = 0; i < cr_nhist; i++) printf("%s%d", i ? "," : "", cr_hist[i]);
    printf("\n");
}
static void cr_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "CROWD", "");
    cr_body = ui_body(root);
    ui_keys("RESET", true, "", false);
    g_wf_dump = cr_dump;
    if (!cr_q) cr_q = xQueueCreate(128, sizeof(uint32_t));
    cr_reset();
    if (!wf_up() || !wf_promisc(WIFI_PROMIS_FILTER_MASK_MGMT, cr_cb, 1)) { ui_text(cr_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    cr_render();
}
static void cr_leave() { wf_leave(); cr_body = nullptr; g_wf_dump = nullptr; }
static void cr_tick(uint32_t now) {
    if (!cr_body) return;
    wf_hop_tick(now, 400, CR_CH, 3);
    uint32_t h;
    while (xQueueReceive(cr_q, &h, 0) == pdTRUE) {
        cr_dirty = true;
        cr_probes++;
        if (cr_count >= 400) continue;
        uint32_t i = (h >> 1) & 511;
        while (cr_set[i] && cr_set[i] != h) i = (i + 1) & 511;
        if (!cr_set[i]) { cr_set[i] = h; cr_count++; if (h & 1) cr_rand++; }
    }
    if (now - cr_min_start >= 60000) {
        cr_min_start += 60000;
        if (cr_nhist == 10) { memmove(cr_hist, cr_hist + 1, 9 * sizeof(int)); cr_nhist = 9; }
        cr_hist[cr_nhist++] = cr_count;
        printf("#EVT wifi.crowd minute %d\n", cr_count);
        cr_clear_min();
        cr_dirty = true;
    }
    if (power_screen_off()) return;
    // the hopper's channel only lives in the title: update it alone, rebuild the body only on new data
    int ch = wf_channel_now();
    if (ch != cr_drawn_ch) { cr_drawn_ch = ch; ui_title_sub(fmt("CH%02d", ch)); }
    if (cr_dirty && now - cr_last_draw >= 1000) { cr_last_draw = now; cr_render(); }
}
static bool cr_key(Key k) {
    if (k == K_A_HOLD) { cr_reset(); cr_render(); return true; }   // cr_render clears cr_dirty
    return false;
}
const App WF_CROWD = {"wifi.crowd", "CROWD", WF_MOD, cr_enter, cr_leave, cr_key, cr_tick, false, 50};

// =====================================================================
// FLOCK DETECT
// Signature data: flock-you-esp32 fy_detect.h (Apache-2.0; github.com/simeononsecurity/flock-you-esp32),
// fetched 2026-12-20, each OUI re-checked against the IEEE MA-L registry. Tiering here:
//   HIGH  SSID keyword, exact factory MAC, or an OUI registered to Flock Safety / ShotSpotter -> alert
//   MID   OUIs seen on Flock cameras in the community dataset but registered to Liteon / USI
//         (contract manufacturers that also make laptop Wi-Fi cards) -> listed, no alert
//   Dropped: dataset OUIs registered to Espressif / Silicon Labs / Samsung (every ESP32 / phone would match).
// Blind spot: these cameras also use 5 GHz (ch 157); this stick hears 2.4 GHz only.
// =====================================================================
static const uint8_t FL_OUI_HIGH[][3] = {{0xB4, 0x1E, 0x52} /* Flock Safety */, {0xD4, 0x11, 0xD6} /* ShotSpotter */};
static const uint8_t FL_OUI_MID[][3] = {
    {0x70, 0xC9, 0x4E}, {0x3C, 0x91, 0x80}, {0xD8, 0xF3, 0xBC}, {0x80, 0x30, 0x49}, {0xB8, 0x35, 0x32}, {0x14, 0x5A, 0xFC},
    {0x74, 0x4C, 0xA1}, {0x08, 0x3A, 0x88}, {0x9C, 0x2F, 0x9D}, {0xC0, 0x35, 0x32}, {0x94, 0x08, 0x53}, {0xE4, 0xAA, 0xEA},
    {0x24, 0xB2, 0xB9}, {0xB8, 0x1E, 0xA4}, {0x70, 0x08, 0x94}, {0x58, 0x00, 0xE3}, {0x5C, 0x93, 0xA2}, {0x64, 0x6E, 0x69},
    {0xE0, 0x4F, 0x43}, {0x82, 0x6B, 0xF2}, {0xF4, 0x6A, 0xDD}, {0xF8, 0xA2, 0xD6}, {0x14, 0xB5, 0xCD}, {0x00, 0xF4, 0x8D},
    {0xD0, 0x39, 0x57}, {0xE8, 0xD0, 0xFC}, {0xE0, 0x0A, 0xF6},
};
static const uint8_t FL_EXACT[][6] = {{0x00, 0x03, 0x7F, 0x50, 0x00, 0x01}, {0x00, 0x03, 0x7F, 0x4F, 0x00, 0x16}};
static const char* const FL_SSID[] = {"flock", "penguin", "pigvision", "fs ext battery", "flck"};   // "flocksafety" is covered by "flock"
enum { FR_SSID = 1, FR_OUI, FR_EXACT, FR_OUI_MID };
struct FlEvt { uint8_t mac[6]; int8_t rssi; uint8_t ch, tier, reason; char ssid[33]; };
struct FlDev { uint8_t mac[6]; int8_t rssi; uint8_t ch, tier, reason; char ssid[33]; uint32_t first, last, hits; };
static QueueHandle_t fl_q;
static FlDev fl_dev[12];
static int fl_n = 0, fl_sel = 0;
static lv_obj_t* fl_body;
static uint32_t fl_last_draw = 0, fl_drawn_sid = 0;
static bool fl_dirty = true;
static int fl_drawn_ch = -1;

static bool ci_contains(const char* s, int sl, const char* k) {
    int kl = strlen(k);
    for (int i = 0; i + kl <= sl; i++) if (!strncasecmp(s + i, k, kl)) return true;
    return false;
}
static void fl_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t* p = PKT(buf);
    const uint8_t* f = p->payload;
    int len = frame_len(p);
    uint8_t fc = f[0];
    if (len < 24 || (fc != 0x80 && fc != 0x40 && fc != 0x50)) return;
    const uint8_t* src = f + 10;
    int ie = fc == 0x40 ? 24 : 36;
    const char* ssid = nullptr; int sl = 0;
    if (ie + 2 <= len && f[ie] == 0 && f[ie + 1] <= 32 && ie + 2 + f[ie + 1] <= len) { ssid = (const char*)f + ie + 2; sl = f[ie + 1]; }
    uint8_t tier = 0, reason = 0;
    for (auto& e : FL_EXACT) if (!memcmp(src, e, 6)) { tier = 3; reason = FR_EXACT; }
    if (!tier) for (auto& o : FL_OUI_HIGH) if (!memcmp(src, o, 3)) { tier = 3; reason = FR_OUI; }
    if (!tier && ssid) for (auto k : FL_SSID) if (ci_contains(ssid, sl, k)) { tier = 3; reason = FR_SSID; break; }
    if (!tier) for (auto& o : FL_OUI_MID) if (!memcmp(src, o, 3)) { tier = 2; reason = FR_OUI_MID; break; }
    if (!tier) return;
    FlEvt e;
    memcpy(e.mac, src, 6);
    e.rssi = p->rx_ctrl.rssi; e.ch = p->rx_ctrl.channel; e.tier = tier; e.reason = reason;
    wf_sanitize(e.ssid, sizeof e.ssid, ssid ? ssid : "", sl);
    xQueueSend(fl_q, &e, 0);
}
static const char* fl_reason(uint8_t r) { return r == FR_SSID ? "SSID" : r == FR_OUI ? "OUI REG" : r == FR_EXACT ? "FACTORY MAC" : "OUI MFR"; }
static int fl_recent_high(uint32_t now, int* best) {
    int n = 0; *best = -127;
    for (int i = 0; i < fl_n; i++) if (fl_dev[i].tier == 3 && now - fl_dev[i].last < 60000) { n++; if (fl_dev[i].rssi > *best) *best = fl_dev[i].rssi; }
    return n;
}
static void fl_render() {
    if (!fl_body) return;
    fl_dirty = false;
    lv_obj_clean(fl_body);
    uint32_t now = now_ms();
    fl_drawn_sid = now / 1000;
    int best, nh = fl_recent_high(now, &best), nmid = 0;
    for (int i = 0; i < fl_n; i++) if (fl_dev[i].tier == 2) nmid++;
    if (nh) {
        ui_rect(fl_body, 0, 0, SCR_W, 46, P.red);
        ui_text(fl_body, 4, 5, "FLOCK", S22, P.key);
        ui_text(fl_body, 4, 32, fmt("%d NEAR  %d dBm", nh, best), S11, P.key);
    } else {
        ui_text(fl_body, 4, 4, "ALPR NEARBY", S11, P.soft);
        ui_text(fl_body, 4, 18, "CLEAR", S22, P.green);
        ui_text_r(fl_body, SCR_W - 4, 29, nmid ? fmt("%d MAYBE", nmid > 9 ? 9 : nmid) : "2.4 GHZ", S11, P.soft);
    }
    if (fl_sel >= fl_n) fl_sel = 0;
    int top = fl_sel >= 5 ? fl_sel - 4 : 0;
    for (int i = 0; i < 5 && top + i < fl_n; i++) {
        const FlDev& d = fl_dev[top + i];
        bool sel = top + i == fl_sel;
        lv_obj_t* r = ui_rect(fl_body, 0, 50 + i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : (d.tier == 3 ? P.redtext : P.ink), soft = sel ? P.onOrange : P.soft;
        ui_text(r, 4, 2, d.ssid[0] ? wf_clip(d.ssid, 18) : wf_mac(d.mac), S11, ink);
        uint32_t age = (now - d.last) / 1000;
        ui_text(r, 4, 13, fmt("%s %d %s", d.tier == 3 ? "HIGH" : "MID", d.rssi, age < 60 ? fmt("%luS", (unsigned long)age) : fmt("%luM", (unsigned long)(age / 60))), S11, soft);
    }
    if (!fl_n) { ui_text(fl_body, 4, 56, "NOTHING SEEN", S11, P.soft); ui_text(fl_body, 4, 70, "HOPPING CH 1-13", S11, P.soft); }
    fl_drawn_ch = wf_channel_now();
    ui_title_sub(fmt("CH%02d", fl_drawn_ch));
}
static void fl_dump() {
    for (int i = 0; i < fl_n; i++) {
        const FlDev& d = fl_dev[i];
        printf("#EVT wifi.flock.dev %s tier=%d reason=%s ssid=%s rssi=%d ch=%d hits=%lu age=%lus\n", wf_mac(d.mac), d.tier, fl_reason(d.reason), d.ssid,
               d.rssi, d.ch, (unsigned long)d.hits, (unsigned long)((now_ms() - d.last) / 1000));
    }
    printf("#EVT wifi.flock n=%d\n", fl_n);
}
static void fl_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "FLOCK", "");
    fl_body = ui_body(root);
    ui_keys("CLEAR", true, "NEXT", false);
    g_wf_dump = fl_dump;
    if (!fl_q) fl_q = xQueueCreate(16, sizeof(FlEvt));
    xQueueReset(fl_q);
    if (!wf_up() || !wf_promisc(WIFI_PROMIS_FILTER_MASK_MGMT, fl_cb, 1)) { ui_text(fl_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    fl_render();
}
static void fl_leave() { wf_leave(); fl_body = nullptr; g_wf_dump = nullptr; }
static void fl_tick(uint32_t now) {
    if (!fl_body) return;
    wf_hop_tick(now, 250);
    FlEvt e;
    while (xQueueReceive(fl_q, &e, 0) == pdTRUE) {
        fl_dirty = true;
        int i = 0;
        for (; i < fl_n; i++) if (!memcmp(fl_dev[i].mac, e.mac, 6)) break;
        if (i == fl_n) {
            if (fl_n == 12) {   // evict the oldest
                int o = 0; for (int k = 1; k < 12; k++) if (fl_dev[k].last < fl_dev[o].last) o = k;
                i = o;
            } else fl_n++;
            memset(&fl_dev[i], 0, sizeof(FlDev));
            memcpy(fl_dev[i].mac, e.mac, 6);
            fl_dev[i].first = now;
            printf("#EVT wifi.flock new %s tier=%d reason=%s ssid=%s rssi=%d\n", wf_mac(e.mac), e.tier, fl_reason(e.reason), e.ssid, e.rssi);
        }
        FlDev& d = fl_dev[i];
        d.rssi = e.rssi; d.ch = e.ch; d.last = now; d.hits++;
        if (e.tier >= d.tier) { d.tier = e.tier; d.reason = e.reason; }
        if (e.ssid[0]) strcpy(d.ssid, e.ssid);
    }
    if (power_screen_off()) return;
    int ch = wf_channel_now();
    if (ch != fl_drawn_ch) { fl_drawn_ch = ch; ui_title_sub(fmt("CH%02d", ch)); }
    // rows show per-device age in seconds (and the 60 s NEAR window): with devices listed, redraw as the second rolls
    if (fl_n && now / 1000 != fl_drawn_sid) fl_dirty = true;
    if (fl_dirty && now - fl_last_draw >= 500) { fl_last_draw = now; fl_render(); }
}
static bool fl_key(Key k) {
    if (k == K_A_HOLD) { fl_n = 0; fl_sel = 0; fl_render(); return true; }
    if ((k == K_B_TAP) && fl_n) { fl_sel = (fl_sel + 1) % fl_n; fl_render(); return true; }
    return false;
}
const App WF_FLOCK = {"wifi.flock", "FLOCK DETECT", WF_MOD, fl_enter, fl_leave, fl_key, fl_tick, false, 50};

// =====================================================================
// REMOTE ID (ASTM F3411 over Wi-Fi Beacon and Wi-Fi NAN)
// Frame layouts follow opendroneid-core-c (libopendroneid/wifi.c, odid_wifi.h, opendroneid.h):
//   Beacon: vendor IE 0xDD, OUI FA:0B:BC, type 0x0D, message counter, message pack
//   NAN:    action frame to 51:6F:9A:01:00:00, category 4, action 9, OUI 50:6F:9A type 0x13,
//           Service Descriptor Attribute (id 3) with service id 88:69:19:9D:92:09, then counter + pack
//   Pack:   [0xF<<4|ver][size 25][count] then count x 25-byte messages
// =====================================================================
struct RidEvt { uint8_t mac[6]; int8_t rssi; uint8_t nan; uint8_t len; uint8_t pack[3 + 9 * 25]; };
struct Drone {
    uint8_t mac[6]; int8_t rssi; uint8_t nan, ua_type, id_type, status;
    char id[21], op[21];
    bool has_loc, has_op;
    double lat, lon, op_lat, op_lon;
    float alt, height, speed, vspeed; int dir;
    uint32_t last, msgs;
};
static QueueHandle_t rid_q;
static Drone rid_d[8];
static int rid_n = 0, rid_sel = 0;
static lv_obj_t* rid_body;
static uint32_t rid_last_draw = 0, rid_drawn_sid = 0;
static bool rid_dirty = true;
static Drone rid_detail;

static void rid_push(const uint8_t* mac, int8_t rssi, bool nan, const uint8_t* pack, int len) {
    if (len < 3 || (pack[0] >> 4) != 0xF || pack[1] != 25) return;
    RidEvt e;
    memcpy(e.mac, mac, 6); e.rssi = rssi; e.nan = nan;
    int n = 3 + pack[2] * 25;
    if (pack[2] > 9 || n > len) return;
    e.len = n;
    memcpy(e.pack, pack, n);
    xQueueSend(rid_q, &e, 0);
}
static void rid_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t* p = PKT(buf);
    const uint8_t* f = p->payload;
    int len = frame_len(p);
    if (len < 30) return;
    if (f[0] == 0x80) {                          // beacon: walk the IEs
        for (int i = 36; i + 2 <= len;) {
            int t = f[i], l = f[i + 1];
            if (i + 2 + l > len) break;
            if (t == 0xDD && l >= 8 && f[i + 2] == 0xFA && f[i + 3] == 0x0B && f[i + 4] == 0xBC && f[i + 5] == 0x0D) {
                rid_push(f + 10, p->rx_ctrl.rssi, false, f + i + 7, l - 5);
                return;
            }
            i += 2 + l;
        }
    } else if (f[0] == 0xD0) {                   // action: NAN service discovery frame
        static const uint8_t da[6] = {0x51, 0x6F, 0x9A, 0x01, 0x00, 0x00};
        static const uint8_t sid[6] = {0x88, 0x69, 0x19, 0x9D, 0x92, 0x09};
        if (memcmp(f + 4, da, 6) || f[24] != 0x04 || f[25] != 0x09 || f[26] != 0x50 || f[27] != 0x6F || f[28] != 0x9A || f[29] != 0x13) return;
        for (int i = 30; i + 3 <= len;) {
            int id = f[i], l = f[i + 1] | (f[i + 2] << 8);
            if (i + 3 + l > len) break;
            if (id == 0x03 && l >= 11 && !memcmp(f + i + 3, sid, 6)) {
                int si_len = f[i + 12];
                if (si_len >= 1 && i + 13 + si_len <= len) rid_push(f + 10, p->rx_ctrl.rssi, true, f + i + 14, si_len - 1);
                return;
            }
            i += 3 + l;
        }
    }
}
static int32_t le32(const uint8_t* b) { return (int32_t)(b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24)); }
static uint16_t le16(const uint8_t* b) { return b[0] | (b[1] << 8); }
static void rid_copy_str(char* out, const uint8_t* in) {
    int i = 0;
    for (; i < 20 && in[i]; i++) out[i] = (in[i] < 0x20 || in[i] > 0x7E) ? '?' : in[i];
    out[i] = 0;
}
static void rid_decode(Drone& d, const uint8_t* pack) {
    int n = pack[2];
    for (int k = 0; k < n; k++) {
        const uint8_t* m = pack + 3 + k * 25;
        switch (m[0] >> 4) {
            case 0:   // Basic ID
                d.id_type = m[1] >> 4; d.ua_type = m[1] & 15;
                if (m[2]) rid_copy_str(d.id, m + 2);
                break;
            case 1: { // Location / vector
                d.status = m[1] >> 4;
                bool mult = m[1] & 1, ew = m[1] & 2;
                d.dir = m[2] + (ew ? 180 : 0);
                d.speed = mult ? m[3] * 0.75f + 255 * 0.25f : m[3] * 0.25f;
                d.vspeed = (int8_t)m[4] * 0.5f;
                int32_t la = le32(m + 5), lo = le32(m + 9);
                if (la || lo) { d.lat = la * 1e-7; d.lon = lo * 1e-7; d.has_loc = true; }
                d.alt = le16(m + 15) * 0.5f - 1000;      // geodetic altitude
                d.height = le16(m + 17) * 0.5f - 1000;
                break;
            }
            case 4: { // System: operator location
                int32_t la = le32(m + 2), lo = le32(m + 6);
                if (la || lo) { d.op_lat = la * 1e-7; d.op_lon = lo * 1e-7; d.has_op = true; }
                break;
            }
            case 5:   // Operator ID
                if (m[2]) rid_copy_str(d.op, m + 2);
                break;
            default: break;
        }
    }
}
static void rid_render() {
    if (!rid_body) return;
    rid_dirty = false;
    lv_obj_clean(rid_body);
    uint32_t now = now_ms();
    rid_drawn_sid = now / 1000;
    ui_title_sub(fmt("%d UAS", rid_n));
    if (!rid_n) {
        ui_text(rid_body, 4, 8, "LISTENING CH 6", S11, P.ink);
        ui_text(rid_body, 4, 24, "WI-FI BEACON + NAN", S11, P.soft);
        ui_text(rid_body, 4, 37, "BLE RID: MODULE 04", S11, P.soft);
        return;
    }
    if (rid_sel >= rid_n) rid_sel = 0;
    int top = rid_sel >= 7 ? rid_sel - 6 : 0;
    for (int i = 0; i < 7 && top + i < rid_n; i++) {
        const Drone& d = rid_d[top + i];
        bool sel = top + i == rid_sel;
        lv_obj_t* r = ui_rect(rid_body, 0, i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        ui_text(r, 4, 2, d.id[0] ? wf_clip(d.id, 18) : wf_mac(d.mac), S11, ink);
        uint32_t age = (now - d.last) / 1000;
        ui_text(r, 4, 13, d.has_loc ? fmt("%d ALT %.0fM %luS", d.rssi, d.alt, (unsigned long)age) : fmt("%d NO FIX %luS", d.rssi, (unsigned long)age), S11, soft);
    }
}
static void rid_dump() {
    for (int i = 0; i < rid_n; i++) {
        const Drone& d = rid_d[i];
        printf("#EVT wifi.rid.uas %s id=%s op=%s nan=%d rssi=%d loc=%d lat=%.6f lon=%.6f alt=%.1f h=%.1f spd=%.1f dir=%d oplat=%.6f oplon=%.6f msgs=%lu\n",
               wf_mac(d.mac), d.id, d.op, d.nan, d.rssi, d.has_loc, d.lat, d.lon, d.alt, d.height, d.speed, d.dir, d.op_lat, d.op_lon, (unsigned long)d.msgs);
    }
    printf("#EVT wifi.rid n=%d\n", rid_n);
}
static void rid_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "REMOTE ID", "");
    rid_body = ui_body(root);
    ui_keys("INFO", false, "NEXT", false);
    g_wf_dump = rid_dump;
    if (!rid_q) rid_q = xQueueCreate(8, sizeof(RidEvt));
    xQueueReset(rid_q);
    if (!wf_up() || !wf_promisc(WIFI_PROMIS_FILTER_MASK_MGMT, rid_cb, cfg_get_int("rid_ch", 6))) { ui_text(rid_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    rid_render();
}
static void rid_leave() { wf_leave(); rid_body = nullptr; g_wf_dump = nullptr; }
static void rid_tick(uint32_t now) {
    if (!rid_body) return;
    RidEvt e;
    while (xQueueReceive(rid_q, &e, 0) == pdTRUE) {
        rid_dirty = true;
        int i = 0;
        for (; i < rid_n; i++) if (!memcmp(rid_d[i].mac, e.mac, 6)) break;
        if (i == rid_n) {
            if (rid_n == 8) { int o = 0; for (int k = 1; k < 8; k++) if (rid_d[k].last < rid_d[o].last) o = k; i = o; }
            else rid_n++;
            memset(&rid_d[i], 0, sizeof(Drone));
            memcpy(rid_d[i].mac, e.mac, 6);
        }
        Drone& d = rid_d[i];
        bool had_id = d.id[0];
        rid_decode(d, e.pack);
        d.rssi = e.rssi; d.nan = e.nan; d.last = now; d.msgs++;
        if (!had_id && d.id[0]) printf("#EVT wifi.rid new %s id=%s nan=%d\n", wf_mac(d.mac), d.id, d.nan);
    }
    if (power_screen_off()) return;
    if (rid_n && now / 1000 != rid_drawn_sid) rid_dirty = true;   // rows show age in seconds
    if (rid_dirty && now - rid_last_draw >= 500) { rid_last_draw = now; rid_render(); }
}
static const char* const UA_TYPES[16] = {"NONE", "AEROPLANE", "MULTIROTOR", "GYROPLANE", "VTOL", "ORNITHOPTR", "GLIDER", "KITE",
                                         "BALLOON", "CAPTIVE", "AIRSHIP", "PARACHUTE", "ROCKET", "TETHERED", "OBSTACLE", "OTHER"};
static void rd_enter(lv_obj_t* root) {
    const Drone& d = rid_detail;
    ui_title(root, WF_MOD, "UAS INFO", d.nan ? "NAN" : "BEACON");
    lv_obj_t* b = ui_body(root);
    ui_text(b, 4, 4, d.id[0] ? wf_clip(d.id, 18) : "NO BASIC ID", S11, P.ink);
    const char* rows[][2] = {
        {"TYPE", UA_TYPES[d.ua_type & 15]},
        {"LAT", d.has_loc ? fmt("%.5f", d.lat) : "--"},
        {"LON", d.has_loc ? fmt("%.5f", d.lon) : "--"},
        {"ALT", d.has_loc ? fmt("%.0f M", d.alt) : "--"},
        {"HEIGHT", d.has_loc ? fmt("%.0f M", d.height) : "--"},
        {"SPEED", d.has_loc ? fmt("%.1f M/S %d", d.speed, d.dir) : "--"},
        {"OP LAT", d.has_op ? fmt("%.5f", d.op_lat) : "--"},
        {"OP LON", d.has_op ? fmt("%.5f", d.op_lon) : "--"},
        {"RSSI", fmt("%d dBm", d.rssi)},
    };
    int y = 22;
    for (auto& r : rows) { ui_text(b, 4, y, r[0], S11, P.soft); ui_text_r(b, SCR_W - 4, y, r[1], S11, P.ink); y += 15; }
    ui_dash(b, 4, y + 1, SCR_W - 8);
    ui_text(b, 4, y + 6, d.op[0] ? wf_clip(d.op, 18) : "NO OPERATOR ID", S11, d.op[0] ? P.ink : P.soft);
    ui_keys("", false, "BACK", true);
}
static const App WF_RID_INFO = {"wifi.rid.info", "UAS INFO", WF_MOD, rd_enter, nullptr, nullptr, nullptr, false, 0};
static bool rid_key(Key k) {
    if ((k == K_B_TAP) && rid_n) { rid_sel = (rid_sel + 1) % rid_n; rid_render(); return true; }
    if (k == K_A_TAP && rid_n) { rid_detail = rid_d[rid_sel]; wf_push(&WF_RID_INFO); return true; }
    return false;
}
const App WF_RID = {"wifi.rid", "REMOTE ID", WF_MOD, rid_enter, rid_leave, rid_key, rid_tick, false, 50};

void wifi_sniff_cli_register() { cli_register("pcap", c_pcap, "pcap ls | get <name> | rm <name|all>"); }
