// 08 GROVE > GPS: NMEA (GGA + RMC) from an M5 Unit GPS on the Grove port, UART 9600 8N1.
// RX pin follows the UART app: G9 (yellow) unless cfg grove_swap=1, then G10 (white). The unit only
// talks, so the other pin is configured as TX and left idle.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "xmod.h"
#include "gps_nmea.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "driver/gpio.h"
#include "driver/uart.h"

#define G_MOD 8
#define G_PORT UART_NUM_1
#define G_BAUD 9600
#define G_STALE_MS 3000
#define DEG "\xC2\xB0"

static GpsFix g_fix;
static bool g_on, g_dms, g_dirty;
static int g_rx = 9, g_tx = 10;
static char g_line[100];
static int g_len;
static bool g_line_bad;
static uint32_t g_last_ok, g_last_rmc, g_last_draw;
static int g_shown_fix = -1;          // for #EVT on fix changes
static lv_obj_t* g_body;
static char g_note[19];
static uint32_t g_note_until;

static bool fresh() { return g_last_ok && now_ms() - g_last_ok < G_STALE_MS; }
static bool fixed() { return fresh() && nmea_fixed(g_fix); }

static void evt_state(const char* why) {
    printf("#EVT grove.gps %s fix=%d q=%d sats=%d lat=%.5f lon=%.5f alt=%.1f kmh=%.1f utc=%02d:%02d:%02d date=%04d-%02d-%02d ok=%lu bad=%lu\n",
           why, fixed() ? 1 : 0, g_fix.quality, g_fix.sats, g_fix.has_pos ? g_fix.lat : 0.0, g_fix.has_pos ? g_fix.lon : 0.0,
           g_fix.has_alt ? g_fix.alt : 0.0, g_fix.has_speed ? g_fix.kmh : 0.0, g_fix.hh < 0 ? 0 : g_fix.hh, g_fix.mi, g_fix.ss,
           g_fix.y, g_fix.mo, g_fix.d, (unsigned long)g_fix.n_ok, (unsigned long)g_fix.n_bad);
}

static void feed_line(const char* s) {
    int r = nmea_feed(g_fix, s);
    if (r > 0) {
        g_last_ok = now_ms();
        if (r == 2) g_last_rmc = g_last_ok;
        g_dirty = true;
        int f = fixed() ? 1 : 0;
        if (f != g_shown_fix) { g_shown_fix = f; evt_state(f ? "fix" : "nofix"); }
    } else if (r < 0) g_dirty = true;
}
static void put_byte(uint8_t c) {
    if (c == '$') { g_len = 0; g_line_bad = false; }
    if (c == '\r') return;
    if (c == '\n') {
        if (g_len && !g_line_bad) { g_line[g_len] = 0; feed_line(g_line); }
        g_len = 0; g_line_bad = false;
        return;
    }
    if (c < 0x20 || c > 0x7E) { g_line_bad = true; return; }   // noise / wrong baud: drop the sentence
    if (g_len + 1 >= (int)sizeof g_line) { g_line_bad = true; return; }
    g_line[g_len++] = (char)c;
}

static bool uart_open() {
    bool swap = cfg_num("grove_swap", 0) != 0;
    g_rx = swap ? 10 : 9; g_tx = swap ? 9 : 10;
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
    uart_config_t c = {};
    c.baud_rate = G_BAUD;
    c.data_bits = UART_DATA_8_BITS; c.parity = UART_PARITY_DISABLE; c.stop_bits = UART_STOP_BITS_1;
    c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE; c.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(G_PORT, 2048, 0, 0, nullptr, 0) != ESP_OK) return false;
    g_on = true;
    uart_param_config(G_PORT, &c);
    uart_set_pin(G_PORT, g_tx, g_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    gpio_pullup_en((gpio_num_t)g_rx);   // idle-high when nothing is plugged in
    return true;
}
static void uart_close() {
    if (g_on) { uart_driver_delete(G_PORT); g_on = false; }
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
}

static const char* coord_str(double v, bool lat) {
    char hemi = lat ? (v < 0 ? 'S' : 'N') : (v < 0 ? 'W' : 'E');
    if (!g_dms) return fmt("%.5f", v);
    double a = fabs(v);
    int d = (int)a;
    double mf = (a - d) * 60.0;
    int m = (int)mf;
    double s = (mf - m) * 60.0;
    if (s >= 59.95) { s = 0; if (++m == 60) { m = 0; d++; } }
    return fmt("%d" DEG "%02d'%04.1f\"%c", d, m, s, hemi);
}

static void render() {
    if (!g_body) return;
    lv_obj_clean(g_body);
    g_dirty = false;
    g_last_draw = now_ms();
    bool fr = fresh(), fx = fixed();
    bool speed_hero = fx && g_fix.has_speed;
    bool note = g_note[0] && now_ms() < g_note_until;
    ui_title_sub(note ? g_note : !g_on ? "UART ERR" : g_dms ? "DMS" : "DEG");
    ui_text(g_body, 4, 6, speed_hero ? "SPEED KM/H" : "SATELLITES", S11, P.soft);
    if (!fr) ui_stamp(g_body, SCR_W - 4, 6, "NO DATA", P.ink, true);
    else if (fx) ui_stamp(g_body, SCR_W - 4, 6, g_fix.quality >= 2 ? "DGPS" : "FIX", P.green, true);
    else ui_stamp(g_body, SCR_W - 4, 6, "NO FIX", P.ink, true);
    const char* hero = "--";
    if (speed_hero) hero = fmt("%.0f", g_fix.kmh > 9999 ? 9999.0 : g_fix.kmh);
    else if (fr && g_fix.sats >= 0) hero = fmt("%d", g_fix.sats > 99 ? 99 : g_fix.sats);
    ui_text(g_body, 4, 20, hero, S44, fr ? P.ink : P.soft);
    ui_dash(g_body, 4, 70, SCR_W - 8);

    bool pos = fx && g_fix.has_pos;
    // Draw each row as soon as it is formatted: fmt() is a small rotating buffer.
    int ry = 77;
    auto row = [&](const char* label, const char* val) {
        ui_text(g_body, 4, ry, label, S11, P.soft);
        ui_text_r(g_body, SCR_W - 4, ry, val, S11, P.ink);
        ry += 15;
    };
    row("LAT", pos ? coord_str(g_fix.lat, true) : "--");
    row("LON", pos ? coord_str(g_fix.lon, false) : "--");
    row("ALT", fx && g_fix.has_alt ? fmt("%.0f M", g_fix.alt) : "--");
    if (speed_hero) row("SATS", g_fix.sats >= 0 ? fmt("%d", g_fix.sats) : "--");
    else row("SPEED", fx && g_fix.has_speed ? fmt("%.1f KM/H", g_fix.kmh) : "--");
    row("UTC", fr && g_fix.hh >= 0 ? fmt("%02d:%02d:%02d", g_fix.hh, g_fix.mi, g_fix.ss) : "--");
    row("DATE", fr && g_fix.y ? fmt("%04d-%02d-%02d", g_fix.y, g_fix.mo, g_fix.d) : "--");
    ui_text(g_body, 4, 172, fmt("RX G%d %d OK%lu", g_rx, G_BAUD, (unsigned long)(g_fix.n_ok % 100000)), S11, P.soft);
    ui_keys("SET CLK", false, g_dms ? "DEG" : "DMS", false);
}

static void enter(lv_obj_t* root) {
    grove_power(true);
    ui_title(root, G_MOD, "GPS", "");
    g_body = ui_body(root);
    g_fix = GpsFix();
    g_len = 0; g_line_bad = false; g_last_ok = g_last_rmc = 0; g_shown_fix = -1; g_note[0] = 0;
    g_dms = cfg_num("gps_dms", 0) != 0;
    if (!uart_open()) printf("#EVT grove.gps uart_fail\n");
    render();
}
static void leave() { uart_close(); g_body = nullptr; grove_power(false); }
static void tick(uint32_t now) {
    if (g_on) {
        uint8_t b[128];
        int n, total = 0;
        while ((n = uart_read_bytes(G_PORT, b, sizeof b, 0)) > 0 && total < 2048) {
            for (int i = 0; i < n; i++) put_byte(b[i]);
            total += n;
        }
    }
    int f = fixed() ? 1 : 0;   // staleness turns a fix off without any new sentence
    if (g_shown_fix >= 0 && f != g_shown_fix) { g_shown_fix = f; g_dirty = true; evt_state(f ? "fix" : "nofix"); }
    if (g_last_ok && !fresh() && now - g_last_draw > 1000) g_dirty = true;
    if (g_note[0] && now >= g_note_until) { g_note[0] = 0; g_dirty = true; }
    if (g_dirty && now - g_last_draw >= 250) render();
}
static bool key(Key k) {
    if (k == K_A_TAP) {
        int64_t e = fixed() ? nmea_epoch(g_fix) : -1;
        if (e > 0) {
            e += (int64_t)((now_ms() - g_last_rmc) / 1000);   // age of the RMC sentence
            time_set_epoch(e);
            g_dirty_status = true;
            strlcpy(g_note, "CLOCK SET", sizeof g_note);
            printf("#EVT grove.gps clock %lld\n", (long long)e);
        } else {
            strlcpy(g_note, "NEED A FIX", sizeof g_note);
            printf("#EVT grove.gps clock nofix\n");
        }
        g_note_until = now_ms() + 2000;
        render();
        return true;
    }
    if (k == K_B_TAP) {
        g_dms = !g_dms;
        cfg_set_int("gps_dms", g_dms);
        render();
        return true;
    }
    return false;
}
static const App GROVE_GPS = {"grove.gps", "GPS", G_MOD, enter, leave, key, tick, false, 100};

// `gps` prints the parsed state; `gps feed <sentence>` injects NMEA (tests without the unit).
static void c_gps(int argc, char** argv) {
    if (argc >= 3 && !strcmp(argv[1], "feed")) {
        const App* a = nav_current();
        if (!a || strcmp(a->id, "grove.gps")) { printf("ERR open grove.gps first\n"); return; }
        char s[100];
        strlcpy(s, argv[2], sizeof s);
        for (char* p = s; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7E) *p = '?';
        int r = nmea_feed(g_fix, s);
        if (r > 0) { g_last_ok = now_ms(); if (r == 2) g_last_rmc = g_last_ok; }
        g_dirty = true;
        int f = fixed() ? 1 : 0;
        if (f != g_shown_fix) g_shown_fix = f;
        printf("#EVT grove.gps feed %s\n", r == 1 ? "gga" : r == 2 ? "rmc" : r < 0 ? "bad" : "ignored");
        evt_state("state");
        return;
    }
    evt_state("state");
}

void grove_gps_register() {
    modules_add_child(G_MOD, &GROVE_GPS);
    cli_register("gps", c_gps, "gps (state) | gps feed <$..*hh NMEA sentence> (grove.gps open)");
}
