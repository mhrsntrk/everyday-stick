#include "battlog.h"
// 07 UTILS > SYSTEM: battery, runtime estimates, flash split, firmware, OTA update.
// OTA: cfg ota_url (https URL of everyday-stick.bin); plain http only with cfg ota_insecure=1.
// CLI `ota [url]` runs the same update headless and prints `#EVT ota <pct>`.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "apps.h"
#include "xmod.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_https_ota.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"

void files_apps_register();   // utils_files.cpp

static lv_obj_t *l_pct, *l_v, *l_flash, *bar;
static lv_obj_t* s_body;
enum SysView : uint8_t { SV_MAIN, SV_OTA };
static SysView s_view;

// ---------------- OTA job state (job writes, UI tick reads) ----------------
enum OtaState : uint8_t { OS_IDLE, OS_CONNECT, OS_DOWNLOAD, OS_DONE, OS_FAIL, OS_UPTODATE };
static volatile OtaState s_os = OS_IDLE;
static volatile int s_pct = -1, s_kb = 0;
static volatile bool s_busy, s_abort, s_headless, s_force;
static volatile uint32_t s_seq;            // bumps on every visible change
static char s_url[256];
static char s_err[19];                     // short reason (FAILED view)
static char s_newver[19];                  // version string of the downloaded image

static void clean(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c < 0x20 || c > 0x7E) ? '?' : (char)c;
    }
    dst[i] = 0;
}

// Release builds come from GitHub; cfg ota_url overrides (e.g. a LAN server while developing).
// Every image must carry an RSA-3072 signature from the release key (SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT):
// esp_https_ota_finish refuses anything else, whoever serves it.
#define OTA_DEFAULT_URL "https://github.com/mhrsntrk/everyday-stick/releases/latest/download/everyday-stick.bin"
static void ota_url_get(char* url, size_t cap) {
    cfg_get("ota_url", url, cap);
    if (!url[0]) strlcpy(url, OTA_DEFAULT_URL, cap);
}
// "1.10.2" > "1.9.0": numeric per part.
static int ver_cmp(const char* a, const char* b) {
    while (*a || *b) {
        long x = strtol(a, (char**)&a, 10), y = strtol(b, (char**)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if (!isdigit((unsigned char)*a) || !isdigit((unsigned char)*b)) break;
    }
    return 0;
}

// nullptr if url may be used, else a short reason.
static const char* ota_url_problem(const char* url) {
    if (!url || !url[0]) return "SET ota_url";
    if (!strncmp(url, "https://", 8) && url[8]) return nullptr;
    if (!strncmp(url, "http://", 7) && url[7]) return cfg_num("ota_insecure", 0) == 1 ? nullptr : "HTTP REFUSED";
    return "BAD URL";
}

static void ota_fail(const char* why) {
    clean(s_err, sizeof s_err, why);
    s_os = OS_FAIL;
    s_seq = s_seq + 1;
    printf("#EVT ota fail %s\n", s_err);
}

static void ota_job(void*) {
    s_os = OS_CONNECT; s_pct = -1; s_kb = 0; s_err[0] = 0; s_newver[0] = 0; s_seq = s_seq + 1;
    printf("#EVT ota connecting\n");
    if (s_abort) ota_fail("CANCELLED");
    else if (!wifi_connect_known(10000)) ota_fail("NO SAVED NET");
    else {
        s_os = OS_DOWNLOAD; s_seq = s_seq + 1;
        esp_http_client_config_t hc = {};
        hc.url = s_url;
        hc.timeout_ms = 15000;
        hc.keep_alive_enable = true;
        hc.buffer_size = 4096;
        hc.buffer_size_tx = 2048;   // GitHub redirects to a long signed asset URL
        hc.max_redirection_count = 5;
        hc.user_agent = "everyday-stick";
        if (!strncmp(s_url, "https://", 8)) hc.crt_bundle_attach = esp_crt_bundle_attach;
        esp_https_ota_config_t oc = {};
        oc.http_config = &hc;
        oc.buffer_caps = MALLOC_CAP_SPIRAM;   // OTA buffer off the internal heap
        esp_https_ota_handle_t h = nullptr;
        esp_err_t e = esp_https_ota_begin(&oc, &h);
        if (e != ESP_OK || !h) ota_fail(esp_err_to_name(e));
        else {
            esp_app_desc_t d;
            if (esp_https_ota_get_img_desc(h, &d) == ESP_OK) { clean(s_newver, sizeof s_newver, d.version); printf("#EVT ota image %s\n", s_newver); }
            const esp_app_desc_t* me = esp_app_get_description();
            if (!s_force && s_newver[0] && me && ver_cmp(s_newver, me->version) <= 0) {
                esp_https_ota_abort(h); h = nullptr;
                s_os = OS_UPTODATE; s_seq = s_seq + 1;
                printf("#EVT ota uptodate %s\n", me->version);
            }
        }
        if (h) {
            int size = esp_https_ota_get_image_size(h);
            int last = -2, last_kb = -64;
            for (;;) {
                e = esp_https_ota_perform(h);
                if (e != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;
                if (s_abort) break;
                int rd = esp_https_ota_get_image_len_read(h);
                int pct = size > 0 ? (int)((int64_t)rd * 100 / size) : -1;
                if (pct > 100) pct = 100;
                s_kb = rd / 1024;
                if (pct != last) { last = pct; s_pct = pct; s_seq = s_seq + 1; if (pct >= 0) printf("#EVT ota %d\n", pct); }
                if (pct < 0 && s_kb - last_kb >= 64) { last_kb = s_kb; s_seq = s_seq + 1; printf("#EVT ota kb %d\n", s_kb); }
            }
            if (s_abort) { esp_https_ota_abort(h); ota_fail("CANCELLED"); }
            else if (e != ESP_OK) { esp_https_ota_abort(h); ota_fail(esp_err_to_name(e)); }
            else if (!esp_https_ota_is_complete_data_received(h)) { esp_https_ota_abort(h); ota_fail("INCOMPLETE"); }
            else {
                e = esp_https_ota_finish(h);
                if (e != ESP_OK) ota_fail(e == ESP_ERR_OTA_VALIDATE_FAILED ? "BAD IMAGE" : esp_err_to_name(e));
                else {
                    s_pct = 100; s_os = OS_DONE; s_seq = s_seq + 1;
                    const esp_partition_t* nx = esp_ota_get_boot_partition();
                    printf("#EVT ota 100\n#EVT ota done %s boot=%s\n", s_newver[0] ? s_newver : "-", nx ? nx->label : "-");
                }
            }
        }
    }
    // Hand the radio back unless another module's app now owns it.
    if (radio_owner_ok("utils.system")) wifi_down();
    s_busy = false;
    s_seq = s_seq + 1;
}

// Shared by the A key and the CLI. Returns nullptr on start, else the reason.
static const char* ota_start(const char* url, bool headless, bool force = false) {
    if (s_busy) return "BUSY";
    const char* why = ota_url_problem(url);
    if (why) return why;
    strlcpy(s_url, url, sizeof s_url);
    s_abort = false; s_headless = headless; s_force = force; s_busy = true;
    s_os = OS_CONNECT; s_err[0] = 0; s_seq = s_seq + 1;
    if (!netjob_submit(ota_job, nullptr)) { s_busy = false; return "QUEUE FULL"; }
    return nullptr;
}

// ---------------- MAIN view ----------------
static void draw_main(lv_obj_t* body) {
    PowerInfo p = power_info();
    ui_text(body, 4, 6, p.charging ? "BATTERY  CHARGING" : "BATTERY", S11, P.soft);
    l_pct = ui_text(body, 4, 20, fmt("%d", p.pct), S44, P.ink);
    int w = p.pct >= 100 ? 84 : p.pct >= 10 ? 56 : 28;
    ui_text(body, 4 + w + 3, 37, "%", S22, P.ink);
    l_v = ui_text_r(body, SCR_W - 4, 50, fmt("%.2f V", p.volts), S11, P.soft);
    // runtime estimates (not measured yet)
    const char* rows[3][2] = {{"IDLE EST", "~2 D"}, {"BLE", "~9 H"}, {"WI-FI", "~1 H"}};
    for (int i = 0; i < 3; i++) {
        ui_text(body, 4, 72 + i * 15, rows[i][0], S11, P.soft);
        ui_text_r(body, SCR_W - 4, 72 + i * 15, rows[i][1], S11, P.ink);
    }
    ui_dash(body, 4, 120, SCR_W - 8);
    size_t used = fs_used();
    const esp_partition_t* run = esp_ota_get_running_partition();
    float fw = 3.0f;   // one OTA slot reserved for the running image
    if (run) fw = run->size / 1048576.0f;
    float memo = fs_dir_bytes("/fs/memo") / 1048576.0f, pcap = fs_dir_bytes("/fs/pcap") / 1048576.0f;
    float other = used / 1048576.0f - memo - pcap; if (other < 0) other = 0;
    float total_mb = 8.0f, used_mb = fw + used / 1048576.0f;
    ui_text(body, 4, 128, "FLASH", S11, P.soft);
    l_flash = ui_text_r(body, SCR_W - 4, 128, fmt("%.1f/%.0f MB", used_mb, total_mb), S11, P.ink);
    bar = ui_box(body, 4, 143, SCR_W - 8, 9, P.ink);
    int bw = SCR_W - 10, x = 1;
    struct { float v; lv_color_t c; } seg[] = {{fw, P.ink}, {memo, P.orange}, {pcap, P.red}, {other, P.soft}};
    for (auto& s : seg) { int px = (int)(s.v / total_mb * bw + 0.5f); if (px > 0) { ui_rect(bar, x, 1, px, 7, s.c); x += px; } }
    int lx = 4;
    const char* lab[] = {"FW", "MEMO", "PCAP"};
    lv_color_t lc[] = {P.ink, P.orange, P.red};
    for (int i = 0; i < 3; i++) { ui_rect(body, lx, 159, 5, 5, lc[i]); ui_text(body, lx + 7, 156, lab[i], S11, P.ink); lx += 7 + (int)strlen(lab[i]) * 7 + 6; }
    (void)run;   // the running partition is shown on the OTA view
    static const char* const TH[3] = {"DAY", "NIGHT", "AUTO 20-07"};
    ui_text(body, 4, 175, "THEME", S11, P.soft);
    ui_text_r(body, SCR_W - 4, 175, TH[theme_mode()], S11, P.ink);
}

// ---------------- OTA view ----------------
static uint32_t s_seen;
static void draw_ota(lv_obj_t* body) {
    const esp_partition_t* run = esp_ota_get_running_partition();
    const esp_partition_t* nx = esp_ota_get_next_update_partition(nullptr);
    const esp_app_desc_t* me = esp_app_get_description();
    char ver[11]; clean(ver, sizeof ver, me ? me->version : "");
    ui_text(body, 4, 4, "RUNNING", S11, P.soft);
    ui_text_r(body, SCR_W - 4, 4, run ? run->label : "--", S11, P.ink);
    ui_text(body, 4, 18, "BUILD", S11, P.soft);   // app descriptor (git describe); title has FW_VERSION
    ui_text_r(body, SCR_W - 4, 18, ver, S11, P.ink);
    ui_text(body, 4, 32, "WRITES TO", S11, P.soft);
    ui_text_r(body, SCR_W - 4, 32, nx ? nx->label : "--", S11, P.ink);
    ui_dash(body, 4, 48, SCR_W - 8);

    OtaState st = s_os;
    char url[256] = "";
    if (s_busy || st != OS_IDLE) strlcpy(url, s_url, sizeof url); else ota_url_get(url, sizeof url);
    const char* why = (s_busy || st != OS_IDLE) ? nullptr : ota_url_problem(url);
    if (why && !strcmp(why, "SET ota_url")) {
        ui_text(body, 4, 58, "NO URL", S22, P.ink);
        ui_text(body, 4, 86, "SET ota_url", S11, P.ink);
        ui_text(body, 4, 99, "VIA CLI:", S11, P.soft);
        ui_text(body, 4, 112, "cfg set ota_url", S11, P.soft);
        ui_text(body, 4, 125, "https://.../", S11, P.soft);
        ui_text(body, 4, 138, "everyday-stick.bin", S11, P.soft);
        ui_keys("", false, "SYSTEM", false);
        return;
    }
    const char* host = strstr(url, "://");
    char hb[19]; clean(hb, sizeof hb, host ? host + 3 : url);
    ui_text(body, 4, 56, "FROM", S11, P.soft);
    ui_text(body, 4, 69, hb, S11, P.ink);

    int pct = s_pct;
    const char* big = st == OS_DOWNLOAD || st == OS_DONE ? (pct >= 0 ? fmt("%d", pct) : fmt("%.1f", s_kb / 1024.0f)) : "--";
    lv_obj_t* lb = ui_text(body, 4, 86, big, S44, st == OS_FAIL ? P.soft : P.ink);
    (void)lb;
    int w = (int)strlen(big) * 28;
    ui_text(body, 4 + w + 3, 103, (st == OS_DOWNLOAD || st == OS_DONE) && pct < 0 ? "MB" : "%", S22, P.ink);
    lv_obj_t* pb = ui_box(body, 4, 136, SCR_W - 8, 9, P.ink);
    if (pct > 0) ui_rect(pb, 1, 1, (SCR_W - 10) * (pct > 100 ? 100 : pct) / 100, 7, st == OS_DONE ? P.ink : P.orange);

    const char* line = "";
    const char* sub = "";
    lv_color_t lc = P.ink;
    switch (st) {
        case OS_IDLE:     line = why ? why : "READY"; lc = why ? P.redtext : P.ink; sub = why ? "SEE cfg ota_url" : "A: CHECK + UPDATE"; break;
        case OS_CONNECT:  line = "CONNECTING"; sub = "SAVED WI-FI"; break;
        case OS_DOWNLOAD: line = fmt("%d KB", (int)s_kb); sub = s_newver[0] ? fmt("TO %s", s_newver) : "DOWNLOADING"; break;
        case OS_DONE:     line = "REBOOT TO APPLY"; sub = s_newver[0] ? fmt("NEW %s", s_newver) : "IMAGE OK"; break;
        case OS_FAIL:     line = "FAILED"; lc = P.redtext; sub = s_err; break;
        case OS_UPTODATE: line = "UP TO DATE"; sub = "v" FW_VERSION " IS LATEST"; break;
    }
    ui_text(body, 4, 153, line, S11, lc);
    ui_text(body, 4, 167, fmt("%.18s", sub), S11, P.soft);
    if (s_busy) ui_keys("", false, "", false);
    else if (st == OS_DONE) ui_keys("REBOOT", true, "SYSTEM", false);
    else ui_keys(st == OS_FAIL ? "RETRY" : st == OS_UPTODATE ? "CHECK" : "START", false, "SYSTEM", false);
    ui_title_sub(st == OS_DOWNLOAD ? "UPDATING" : st == OS_DONE ? "READY" : "OTA");
}

static void redraw() {
    if (!s_body) return;
    lv_obj_clean(s_body);
    l_pct = l_v = l_flash = bar = nullptr;
    if (s_view == SV_OTA) { s_seen = s_seq; draw_ota(s_body); }
    else { ui_title_sub("v" FW_VERSION); draw_main(s_body); ui_keys("OTA", false, "THEME", false); }
}

static void ota_ui_start() {
    char url[256] = "";
    ota_url_get(url, sizeof url);
    const char* why = ota_start(url, false);
    if (why && strcmp(why, "BUSY")) { s_os = OS_IDLE; }   // the view explains a missing / refused URL
}

static void enter(lv_obj_t* root) {
    ui_title(root, 7, "SYSTEM", "v" FW_VERSION);
    s_body = ui_body(root);
    s_view = (s_busy || s_os == OS_DONE) ? SV_OTA : SV_MAIN;   // come back to a running or finished update
    redraw();
}
static void leave() {
    if (s_busy && !s_headless) s_abort = true;   // the job stops, then drops the radio
    s_body = nullptr;
    l_pct = l_v = l_flash = bar = nullptr;
}
static void tick(uint32_t now) {
    if (s_view == SV_OTA) { if (s_seq != s_seen) redraw(); return; }
    static uint32_t last = 0;   // PMIC reads stay at the old 2 s pace; the 250 ms tick is for OTA progress
    if (!l_pct || !l_v || now - last < 2000) return;
    last = now;
    PowerInfo p = power_info();
    ui_set_textf(l_pct, "%d", p.pct);
    ui_set_textf(l_v, "%.2f V", p.volts);
}
static bool key(Key k) {
    if (k == K_A_UP) return true;
    if (s_view == SV_MAIN) {
        if (k == K_A_TAP) {
            s_view = SV_OTA;
            if (s_os != OS_DONE) { if (!s_busy) s_os = OS_IDLE; ota_ui_start(); }
            redraw();
            return true;
        }
        if (k == K_B_TAP) {   // DAY -> NIGHT -> AUTO; the whole UI rebuilds in the new palette
            theme_set_mode((theme_mode() + 1) % 3);
            return true;
        }
        return false;
    }
    // OTA view
    if (k == K_A_TAP) {
        if (!s_busy && s_os != OS_DONE) { s_os = OS_IDLE; ota_ui_start(); redraw(); }
        return true;
    }
    if (k == K_A_HOLD) {
        if (s_os == OS_DONE && !s_busy) {
            printf("#EVT ota reboot\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(100));
            battlog_flush(); esp_restart();
        }
        return true;
    }
    if (k == K_B_TAP) {
        if (!s_busy) { s_view = SV_MAIN; redraw(); }
        return true;
    }
    return false;
}
static const App APP = {"utils.system", "SYSTEM", 7, enter, leave, key, tick, false, 250};

// ---------------- CLI ----------------
static void c_ota(int argc, char** argv) {
    static const char* const NAMES[] = {"idle", "connecting", "downloading", "done", "failed", "uptodate"};
    if (argc >= 2 && !strcmp(argv[1], "status")) {
        const esp_partition_t* run = esp_ota_get_running_partition();
        const esp_app_desc_t* me = esp_app_get_description();
        char ver[33]; clean(ver, sizeof ver, me ? me->version : "");
        printf("#EVT ota.status state=%s busy=%d pct=%d kb=%d running=%s version=%s err=%s\n", NAMES[s_os], (int)s_busy,
               (int)s_pct, (int)s_kb, run ? run->label : "-", ver, s_err[0] ? s_err : "-");
        return;
    }
    if (argc >= 2 && !strcmp(argv[1], "cancel")) { if (s_busy) s_abort = true; printf("ok\n"); return; }
    // "ota" checks the release (installs only if newer), "ota force" installs whatever is there, "ota <url>" too.
    char url[256] = "";
    bool force = argc >= 2;
    if (argc >= 2 && strcmp(argv[1], "force")) strlcpy(url, argv[1], sizeof url); else ota_url_get(url, sizeof url);
    const char* why = ota_start(url, true, force);
    if (why) { printf("ERR %s\n", why); return; }
    printf("ota started (wait for #EVT ota done / fail)\n");
}

void sys_apps_register() {
    files_apps_register();   // FILES sits right before SYSTEM in UTILS
    modules_add_child(7, &APP);
    cli_register("ota", c_ota, "ota [force|https-url] | status | cancel (default: GitHub latest release, cfg ota_url overrides)");
}
