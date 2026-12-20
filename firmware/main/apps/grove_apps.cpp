#include "esp_attr.h"
// 08 GROVE: I2C scan, auto-detected sensors, UART terminal, continuity tester.
// Grove port: G9 yellow, G10 white, 5V red, GND black. All four apps share G9/G10,
// so every leave() frees its driver and resets both pins.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "xmod.h"
#include "grove.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

// ======================= bus task =======================
enum GMode : uint8_t { GM_SCAN, GM_SENS, GM_ONCE };
struct Dev { uint8_t addr; SensKind kind; };
#define MAX_DEV 24
#define MAX_SENS 8
static Dev g_dev[MAX_DEV];
static int g_ndev;
EXT_RAM_BSS_ATTR static Sensor g_sens[MAX_SENS];
static int g_nsens;
static volatile int g_found = -1;          // launcher info; -1 = never scanned
static volatile bool g_quit, g_rescan, g_scanning;
static volatile uint32_t g_seq;
static TaskHandle_t g_task;
static SemaphoreHandle_t g_mx;
static GMode g_mode;

static void push_hist(Sensor& s, float v) {
    s.hist_head = (s.hist_head + 1) % HIST;
    s.hist[s.hist_head] = v;
    if (s.hist_n < HIST) s.hist_n++;
}

static void do_scan() {
    g_scanning = true; g_seq = g_seq + 1;
    Dev found[MAX_DEV];
    int n = 0;
    for (int a = 0x08; a < 0x78 && n < MAX_DEV && !g_quit; a++)
        if (gbus_probe((uint8_t)a)) found[n++] = {(uint8_t)a, SK_NONE};
    for (int i = 0; i < n && !g_quit; i++) found[i].kind = sens_identify(found[i].addr);
    Sensor sens[MAX_SENS];
    int ns = 0;
    if (g_mode == GM_SENS) {
        int mohm = cfg_num("grove_shunt", 100);   // INA219 shunt in milliohm
        for (int i = 0; i < n && ns < MAX_SENS; i++) {
            if (found[i].kind == SK_NONE || found[i].kind == SK_MLX90640 || found[i].kind == SK_BME680 || found[i].kind == SK_HDC1080) continue;
            Sensor& s = sens[ns];
            memset(&s, 0, sizeof s);
            s.kind = found[i].kind; s.addr = found[i].addr;
            if (s.kind == SK_INA219) s.cal[0] = (uint8_t)(mohm < 1 ? 1 : mohm > 255 ? 255 : mohm);
            if (sens_readable(s.kind)) sens_init(s);
            ns++;
        }
    }
    xSemaphoreTake(g_mx, portMAX_DELAY);
    memcpy(g_dev, found, sizeof(Dev) * n); g_ndev = n;
    memcpy(g_sens, sens, sizeof(Sensor) * ns); g_nsens = ns;
    xSemaphoreGive(g_mx);
    g_found = n;
    for (int i = 0; i < n; i++)
        printf("#EVT grove dev 0x%02X %s\n", found[i].addr, found[i].kind ? sens_name(found[i].kind) : addr_guess(found[i].addr));
    printf("#EVT grove scan n=%d\n", n);
    g_scanning = false; g_seq = g_seq + 1;
}

static void bus_task(void*) {
    gbus_begin();
    bool first = true;
    uint32_t last_read = 0;
    while (!g_quit) {
        if (first || g_rescan) { first = false; g_rescan = false; do_scan(); if (g_mode == GM_ONCE) break; }
        if (g_mode == GM_SENS && now_ms() - last_read >= 1000) {
            last_read = now_ms();
            for (int i = 0; i < g_nsens && !g_quit && !g_rescan; i++) {
                Sensor s;
                xSemaphoreTake(g_mx, portMAX_DELAY); s = g_sens[i]; xSemaphoreGive(g_mx);
                if (!sens_readable(s.kind)) continue;
                bool ok = sens_read(s);
                if (ok) { push_hist(s, s.v[0]); s.t_last = now_ms(); }
                s.ok = ok;
                xSemaphoreTake(g_mx, portMAX_DELAY); if (i < g_nsens) g_sens[i] = s; xSemaphoreGive(g_mx);
            }
            g_seq = g_seq + 1;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    for (int i = 0; i < g_nsens; i++) sens_stop(g_sens[i]);
    gbus_end();
    g_task = nullptr;
    vTaskDelete(nullptr);
}

static bool bus_start(GMode m) {
    if (g_task) { g_mode = m; g_rescan = true; return true; }
    g_mode = m; g_quit = false; g_rescan = false;
    return xTaskCreatePinnedToCore(bus_task, "grove", 6144, nullptr, 4, &g_task, 1) == pdPASS;
}
static void bus_stop() {
    if (!g_task) return;
    g_quit = true;
    uint32_t t0 = now_ms();
    while (g_task && now_ms() - t0 < 2000) vTaskDelay(pdMS_TO_TICKS(10));   // SCD4x identify waits 500 ms
}

// ======================= I2C SCAN =======================
static Menu sc_menu;
static lv_obj_t* sc_body;
static uint32_t sc_seq;
static char sc_lab[MAX_DEV][8], sc_val[MAX_DEV][13];

static void scan_render() {
    lv_obj_clean(sc_body);
    sc_seq = g_seq;
    if (g_scanning || g_found < 0) {
        ui_title_sub("...");
        ui_text(sc_body, 4, 8, "SCANNING", S11, P.ink);
        ui_text(sc_body, 4, 23, "0x08-0x77", S11, P.soft);
        ui_keys("", false, "", false);
        return;
    }
    xSemaphoreTake(g_mx, portMAX_DELAY);
    int n = g_ndev;
    for (int i = 0; i < n; i++) {
        snprintf(sc_lab[i], sizeof sc_lab[i], "0x%02X", g_dev[i].addr);
        snprintf(sc_val[i], sizeof sc_val[i], "%s", g_dev[i].kind ? sens_name(g_dev[i].kind) : addr_guess(g_dev[i].addr));
    }
    xSemaphoreGive(g_mx);
    ui_title_sub(fmt("%d", n));
    ui_keys("RESCAN", false, n ? "NEXT" : "", false);
    if (!n) {
        const char* l[] = {"NO DEVICES", "CHECK THE CABLE:", "YELLOW = SDA G9", "WHITE  = SCL G10", "RED 5V, BLACK GND"};
        for (int i = 0; i < 5; i++) ui_text(sc_body, 4, 8 + i * 15, l[i], S11, i ? P.soft : P.ink);
        return;
    }
    int sel = sc_menu.sel;
    sc_menu = Menu();
    menu_build(sc_menu, sc_body, 0, 190, 19);
    for (int i = 0; i < n; i++) menu_set(sc_menu, i, sc_lab[i], sc_val[i]);
    sc_menu.sel = sel < n ? sel : 0;
    menu_render(sc_menu);
}
static void scan_enter(lv_obj_t* root) {
    grove_power(true);   // the Grove port is fed by the PM1 5 V boost
    ui_title(root, 8, "I2C SCAN", "");
    sc_body = ui_body(root);
    sc_menu = Menu();
    g_found = -1;
    bus_start(GM_SCAN);
    scan_render();
}
static void scan_leave() { bus_stop(); grove_power(false); }
static void scan_tick(uint32_t) { if (g_seq != sc_seq) scan_render(); }
static bool scan_key(Key k) {
    if (k == K_A_TAP) { if (!g_scanning) { g_scanning = true; bus_start(GM_SCAN); scan_render(); } return true; }
    if ((k == K_B_TAP) && sc_menu.count) { menu_next(sc_menu); return true; }
    return false;
}
static const App GROVE_SCAN = {"grove.scan", "I2C SCAN", 8, scan_enter, scan_leave, scan_key, scan_tick, false, 200};

// ======================= SENSORS =======================
static lv_obj_t* se_body;
static int se_sel;
static uint32_t se_seq;

// Fit a value into 4 characters for the 44 px numeral.
static const char* fit4(float v) {
    float a = fabsf(v);
    if (a < 10 && v >= 0) return fmt("%.2f", v);
    if (a < 100 && v > -10) return fmt("%.1f", v);
    if (a < 10000 && v > -1000) return fmt("%.0f", v);
    if (a < 1000000) return fmt("%.0fK", v / 1000);
    return "HIGH";
}

struct View { const char* label; const char* unit; const char* second; const char* rows[3][2]; };

static View view_of(const Sensor& s) {
    View w = {};
    switch (s.kind) {
        case SK_SHT3X: case SK_SHT4X:
            w.label = "TEMP"; w.unit = "\xC2\xB0" "C"; w.second = fmt("%.1f %%RH", s.v[1]); break;
        case SK_BMP280: case SK_QMP6988:
            w.label = "PRES"; w.unit = "HPA"; w.second = fmt("%.1f\xC2\xB0" "C", s.v[1]); break;
        case SK_BME280:
            w.label = "PRES"; w.unit = "HPA"; w.second = fmt("%.1f\xC2\xB0" "C", s.v[1]);
            w.rows[0][0] = "HUMIDITY"; w.rows[0][1] = fmt("%.1f %%", s.v[2]); break;
        case SK_SCD4X:
            w.label = "CO2"; w.unit = "PPM"; w.second = fmt("%.1f\xC2\xB0" "C", s.v[1]);
            w.rows[0][0] = "HUMIDITY"; w.rows[0][1] = fmt("%.1f %%", s.v[2]);
            w.rows[1][0] = "AIR"; w.rows[1][1] = s.v[0] < 800 ? "FRESH" : s.v[0] < 1400 ? "STUFFY" : "OPEN A WINDOW"; break;
        case SK_SGP30:
            w.label = "ECO2"; w.unit = "PPM"; w.second = fmt("%.0f PPB", s.v[1]);
            w.rows[0][0] = "SECOND LINE"; w.rows[0][1] = "TVOC";
            w.rows[1][0] = "WARM-UP"; w.rows[1][1] = "~15 S"; break;
        case SK_BH1750:
            w.label = "LIGHT"; w.unit = "LUX"; w.second = s.v[0] > 0 ? fmt("EV %.1f", s.v[1]) : "EV --";
            w.rows[0][0] = "EV @ ISO"; w.rows[0][1] = "100";
            if (s.v[0] > 0) {   // shutter at f/2.8 for this EV: t = N^2 / 2^EV
                float t = 7.84f / powf(2.0f, s.v[1]);
                w.rows[1][0] = "F/2.8";
                w.rows[1][1] = t >= 1 ? fmt("%.0f S", t) : fmt("1/%.0f S", 1.0f / t);
            }
            break;
        case SK_INA219:
            w.label = "BUS"; w.unit = "V"; w.second = fmt("%.0f MA", s.v[1]);
            w.rows[0][0] = "POWER"; w.rows[0][1] = fmt("%.0f MW", s.v[2]);
            w.rows[1][0] = "SHUNT"; w.rows[1][1] = fmt("%d MOHM", s.cal[0]); break;
        case SK_MLX90614:
            w.label = "OBJ"; w.unit = "\xC2\xB0" "C"; w.second = fmt("AMB %.1f", s.v[1]); break;
        default: break;
    }
    return w;
}

static void sens_render() {
    lv_obj_clean(se_body);
    se_seq = g_seq;
    if (g_scanning || g_found < 0) {
        ui_title_sub("...");
        ui_text(se_body, 4, 8, "DETECTING", S11, P.ink);
        ui_keys("", false, "", false);
        return;
    }
    xSemaphoreTake(g_mx, portMAX_DELAY);
    int n = g_nsens;
    Sensor s = {};
    if (se_sel >= n) se_sel = 0;
    if (n) s = g_sens[se_sel];
    xSemaphoreGive(g_mx);
    ui_keys("RESCAN", false, n > 1 ? "NEXT" : "", false);
    if (!n) {
        ui_title_sub("0");
        const char* l[] = {"NO SENSORS", "SUPPORTED:", "SHT3X SHT4X", "BMP280 BME280", "QMP6988 SCD40", "SGP30 BH1750", "INA219 MLX90614"};
        for (int i = 0; i < 7; i++) ui_text(se_body, 4, 8 + i * 15, l[i], S11, i ? P.soft : P.ink);
        return;
    }
    ui_title_sub(fmt("%d/%d", se_sel + 1, n));
    if (!sens_readable(s.kind)) {
        ui_text(se_body, 4, 6, fmt("%s 0x%02X", sens_name(s.kind), s.addr), S11, P.soft);
        ui_text(se_body, 4, 22, "NO DRIVER", S22, P.ink);
        ui_text(se_body, 4, 52, "DETECTED, BUT NOT", S11, P.soft);
        ui_text(se_body, 4, 65, "READ IN THIS BUILD", S11, P.soft);
        return;
    }
    View w = view_of(s);
    ui_text(se_body, 4, 6, fmt("%s %s", w.label, w.unit), S11, P.soft);
    bool have = s.hist_n > 0;
    if (have && !s.ok) ui_stamp(se_body, SCR_W - 4, 6, "STALE", P.redtext, true);
    else ui_text_r(se_body, SCR_W - 4, 6, sens_name(s.kind), S11, P.soft);
    ui_text(se_body, 4, 20, have ? fit4(s.v[0]) : "--", S44, P.ink);
    ui_text(se_body, 4, 68, have ? w.second : "WAITING", S22, have ? P.ink : P.soft);
    // mini history: 31 bars, 3 px + 1 px gap, auto-scaled; newest bar is the orange live mark
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < s.hist_n; i++) { float v = s.hist[(s.hist_head - i + HIST) % HIST]; lo = fminf(lo, v); hi = fmaxf(hi, v); }
    float span = hi - lo; if (span < 1e-3f) span = 1e-3f;
    for (int i = 0; i < s.hist_n; i++) {
        float v = s.hist[(s.hist_head - i + HIST) % HIST];
        int h = 2 + (int)((v - lo) / span * 24 + 0.5f);
        int x = 4 + (HIST - 1 - i) * 4;
        ui_rect(se_body, x, 98 + 26 - h, 3, h, i == 0 ? P.orange : P.ink);
    }
    ui_hline(se_body, 4, 125, SCR_W - 8, P.rule);
    ui_dash(se_body, 4, 133, SCR_W - 8);
    ui_text(se_body, 4, 141, "ADDRESS", S11, P.soft);
    ui_text_r(se_body, SCR_W - 4, 141, fmt("0x%02X", s.addr), S11, P.ink);
    for (int i = 0; i < 2 && w.rows[i][0]; i++) {
        ui_text(se_body, 4, 156 + i * 15, w.rows[i][0], S11, P.soft);
        ui_text_r(se_body, SCR_W - 4, 156 + i * 15, w.rows[i][1], S11, P.ink);
    }
}
static void sens_enter(lv_obj_t* root) {
    grove_power(true);   // the Grove port is fed by the PM1 5 V boost
    ui_title(root, 8, "SENSORS", "");
    se_body = ui_body(root);
    se_sel = 0;
    g_found = -1;
    bus_start(GM_SENS);
    sens_render();
}
static void sens_leave() { bus_stop(); grove_power(false); }
static void sens_tick(uint32_t) { if (g_seq != se_seq) sens_render(); }
static bool sens_key(Key k) {
    if (k == K_A_TAP) { if (!g_scanning) { g_scanning = true; bus_start(GM_SENS); sens_render(); } return true; }
    if ((k == K_B_TAP) && g_nsens) { se_sel = (se_sel + 1) % g_nsens; sens_render(); return true; }
    return false;
}
static const App GROVE_SENS = {"grove.sensors", "SENSORS", 8, sens_enter, sens_leave, sens_key, sens_tick, false, 250};

// ======================= UART TERM =======================
#define U_PORT UART_NUM_1
#define U_LINES 12
#define U_COLS 18
static const int U_BAUDS[] = {9600, 115200, 38400};
static int u_baud_i;
static char u_lines[U_LINES][U_COLS + 1];
static bool u_sent[U_LINES];          // line was something we sent (drawn soft)
static int u_head, u_col;              // u_head = line being filled
static int u_preset;
static bool u_on, u_dirty;
static lv_obj_t* u_body;
static lv_obj_t* u_lbl[10];            // the 10 visible lines: received data updates these only
static int u_rx = 9, u_tx = 10;

static const char* PRESETS[] = {"AT\r\n", "ATI\r\n", "\r\n", "help\r\n", nullptr /* cfg grove_tx */};
static const char* preset_text(int i, char* buf, size_t n) {
    if (PRESETS[i]) return PRESETS[i];
    char raw[96];
    if (!cfg_get("grove_tx", raw, sizeof raw) || !raw[0]) return nullptr;
    size_t k = 0;   // interpret \r \n \t escapes
    for (const char* p = raw; *p && k + 1 < n; p++) {
        if (*p == '\\' && p[1]) { p++; buf[k++] = *p == 'r' ? '\r' : *p == 'n' ? '\n' : *p == 't' ? '\t' : *p; }
        else buf[k++] = *p;
    }
    buf[k] = 0;
    return buf;
}
static const char* esc(const char* s) {
    static char b[40];
    size_t k = 0;
    for (; *s && k + 3 < sizeof b; s++) {
        if (*s == '\r') { b[k++] = '\\'; b[k++] = 'r'; }
        else if (*s == '\n') { b[k++] = '\\'; b[k++] = 'n'; }
        else b[k++] = *s;
    }
    b[k] = 0;
    return b;
}

static void u_newline(bool sent) {
    u_head = (u_head + 1) % U_LINES;
    u_lines[u_head][0] = 0; u_col = 0; u_sent[u_head] = sent;
}
static void u_put(char c, bool sent) {
    if (c == '\r') return;
    if (c == '\n') { u_newline(false); return; }
    if (u_col >= U_COLS || u_sent[u_head] != sent) u_newline(sent);
    u_lines[u_head][u_col++] = (c >= 32 && c < 127) ? c : '.';
    u_lines[u_head][u_col] = 0;
}

static bool uart_open() {
    if (u_on) { uart_driver_delete(U_PORT); u_on = false; }
    bool swap = cfg_num("grove_swap", 0) != 0;
    u_rx = swap ? 10 : 9; u_tx = swap ? 9 : 10;
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
    uart_config_t c = {};
    c.baud_rate = U_BAUDS[u_baud_i];
    c.data_bits = UART_DATA_8_BITS; c.parity = UART_PARITY_DISABLE; c.stop_bits = UART_STOP_BITS_1;
    c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE; c.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(U_PORT, 4096, 0, 0, nullptr, 0) != ESP_OK) return false;
    u_on = true;
    uart_param_config(U_PORT, &c);
    uart_set_pin(U_PORT, u_tx, u_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    gpio_pullup_en((gpio_num_t)u_rx);   // idle-high line when nothing is connected
    return true;
}

static void uart_render() {
    lv_obj_clean(u_body);
    u_dirty = false;
    ui_title_sub(fmt("%d", U_BAUDS[u_baud_i]));
    char pb[64];
    const char* pt = preset_text(u_preset, pb, sizeof pb);
    ui_text(u_body, 4, 4, fmt("RX G%d TX G%d", u_rx, u_tx), S11, P.soft);
    ui_text(u_body, 4, 17, fmt("TX: %s", pt ? esc(pt) : "--"), S11, P.ink);
    ui_dash(u_body, 4, 31, SCR_W - 8);
    if (!u_on) { ui_text(u_body, 4, 38, "UART ERROR", S11, P.redtext); }
    for (int i = 0; i < 10; i++) {   // newest at the bottom
        int idx = (u_head - 9 + i + U_LINES) % U_LINES;
        u_lbl[i] = ui_text(u_body, 4, 37 + i * 13, u_lines[idx], S11, u_sent[idx] ? P.soft : P.ink);
    }
    ui_text(u_body, 4, 176, "HOLD A: BAUD", S11, P.soft);
    ui_keys("SEND", false, "PRESET", false);
}
// Received bytes: retext the 10 line labels (no screen rebuild). The text guard skips unchanged rows.
static void uart_lines() {
    u_dirty = false;
    for (int i = 0; i < 10; i++) {
        int idx = (u_head - 9 + i + U_LINES) % U_LINES;
        if (!u_lbl[i]) continue;
        if (strcmp(lv_label_get_text(u_lbl[i]), u_lines[idx])) ui_set_text(u_lbl[i], u_lines[idx]);
        lv_color_t c = u_sent[idx] ? P.soft : P.ink;
        if (!lv_color_eq(lv_obj_get_style_text_color(u_lbl[i], LV_PART_MAIN), c)) lv_obj_set_style_text_color(u_lbl[i], c, 0);
    }
}
static void uart_enter(lv_obj_t* root) {
    grove_power(true);   // the Grove port is fed by the PM1 5 V boost
    ui_title(root, 8, "UART", "");
    u_body = ui_body(root);
    memset(u_lines, 0, sizeof u_lines); memset(u_sent, 0, sizeof u_sent);
    u_head = 0; u_col = 0;
    u_baud_i = cfg_num("grove_baud", 115200) == 9600 ? 0 : cfg_num("grove_baud", 115200) == 38400 ? 2 : 1;
    uart_open();
    uart_render();
}
static void uart_leave() {
    grove_power(false);
    for (auto& l : u_lbl) l = nullptr;
    if (u_on) { uart_driver_delete(U_PORT); u_on = false; }
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
}
static void uart_tick(uint32_t) {
    if (u_on) {
        uint8_t b[128];
        int n, total = 0;
        while ((n = uart_read_bytes(U_PORT, b, sizeof b, 0)) > 0 && total < 4096) {
            for (int i = 0; i < n; i++) u_put((char)b[i], false);
            total += n;
        }
        if (total) { printf("#EVT grove uart rx %d\n", total); u_dirty = true; }
    }
    if (u_dirty) uart_lines();
}
static bool uart_key(Key k) {
    if (k == K_A_TAP) {
        char pb[64];
        const char* t = preset_text(u_preset, pb, sizeof pb);
        if (t && u_on) {
            uart_write_bytes(U_PORT, t, strlen(t));
            if (u_col) u_newline(true); else u_sent[u_head] = true;
            u_put('>', true); u_put(' ', true);
            for (const char* p = t; *p; p++) if (*p != '\r' && *p != '\n') u_put(*p, true);
            u_newline(false);
            uart_render();
        }
        return true;
    }
    if (k == K_A_HOLD) {
        u_baud_i = (u_baud_i + 1) % 3;
        cfg_set_int("grove_baud", U_BAUDS[u_baud_i]);
        uart_open();
        uart_render();
        return true;
    }
    if (k == K_B_TAP) {
        char pb[64];
        do u_preset = (u_preset + 1) % 5; while (!preset_text(u_preset, pb, sizeof pb));
        uart_render();
        return true;
    }
    return k == K_A_UP;
}
static const App GROVE_UART = {"grove.uart", "UART", 8, uart_enter, uart_leave, uart_key, uart_tick, false, 100};

// ======================= CONTINUITY =======================
static lv_obj_t *c_body, *c_big, *c_stamp, *c_count;
static bool c_conn, c_mute;
static int c_hits, c_stable;
static bool c_raw_last;

static void cont_draw_state() {
    ui_set_text(c_big, c_conn ? "CONNECTED" : "OPEN");
    if (c_conn) lv_obj_clear_flag(c_stamp, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(c_stamp, LV_OBJ_FLAG_HIDDEN);
    ui_set_text(c_count, fmt("%d", c_hits));
}
static void cont_enter(lv_obj_t* root) {
    ui_title(root, 8, "CONTINUITY", "");
    c_body = ui_body(root);
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
    gpio_set_direction(GPIO_NUM_9, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_9, 0);
    gpio_set_direction(GPIO_NUM_10, GPIO_MODE_INPUT);
    gpio_set_pull_mode(GPIO_NUM_10, GPIO_PULLUP_ONLY);
    M5.Mic.end();
    M5.Speaker.begin();
    M5.Speaker.setVolume(160);
    c_conn = false; c_hits = 0; c_stable = 0; c_raw_last = false;
    c_mute = cfg_num("grove_mute", 0) != 0;
    ui_text(c_body, 4, 8, "PROBES", S11, P.soft);
    c_stamp = ui_stamp(c_body, SCR_W - 4, 8, "CONTINUITY", P.green, true);
    c_big = ui_text(c_body, 4, 26, "OPEN", S22, P.ink);
    ui_dash(c_body, 4, 60, SCR_W - 8);
    ui_text(c_body, 4, 68, "YELLOW G9", S11, P.soft);  ui_text_r(c_body, SCR_W - 4, 68, "PROBE 1", S11, P.ink);
    ui_text(c_body, 4, 83, "WHITE G10", S11, P.soft);  ui_text_r(c_body, SCR_W - 4, 83, "PROBE 2", S11, P.ink);
    ui_text(c_body, 4, 98, "HITS", S11, P.soft);
    c_count = ui_text_r(c_body, SCR_W - 4, 98, "0", S11, P.ink);
    ui_text(c_body, 4, 122, "UNPOWERED WIRES", S11, P.soft);
    ui_text(c_body, 4, 135, "ONLY. KEEP RED 5V", S11, P.soft);
    ui_text(c_body, 4, 148, "AWAY FROM PROBES.", S11, P.soft);
    cont_draw_state();
    ui_title_sub(c_mute ? "MUTE" : "");
    ui_keys(c_mute ? "SOUND" : "MUTE", false, "", false);
}
static void cont_leave() {
    M5.Speaker.stop();
    M5.Speaker.end();
    gpio_reset_pin(GPIO_NUM_9); gpio_reset_pin(GPIO_NUM_10);
}
static void cont_tick(uint32_t) {
    bool raw = gpio_get_level(GPIO_NUM_10) == 0;   // pulled low through the wire under test
    c_stable = raw == c_raw_last ? c_stable + 1 : 0;
    c_raw_last = raw;
    if (c_stable >= 2 && raw != c_conn) {   // ~40 ms debounce
        c_conn = raw;
        if (c_conn) { c_hits++; printf("#EVT grove cont connected\n"); power_activity(); }
        else printf("#EVT grove cont open\n");
        if (c_conn && !c_mute) M5.Speaker.tone(2400, UINT32_MAX, 0, true);
        else M5.Speaker.stop(0);
        cont_draw_state();
    }
}
static bool cont_key(Key k) {
    if (k == K_A_TAP) {
        c_mute = !c_mute;
        cfg_set_int("grove_mute", c_mute);
        if (c_mute) M5.Speaker.stop(0); else if (c_conn) M5.Speaker.tone(2400, UINT32_MAX, 0, true);
        ui_title_sub(c_mute ? "MUTE" : "");
        ui_keys(c_mute ? "SOUND" : "MUTE", false, "", false);
        return true;
    }
    return false;
}
static const App GROVE_CONT = {"grove.cont", "CONTINUITY", 8, cont_enter, cont_leave, cont_key, cont_tick, false, 20};

// ======================= info + CLI =======================
static const char* grove_info() {
    static char b[6];
    int n = g_found;
    if (n <= 0) return "--";
    snprintf(b, sizeof b, "%d", n > 99 ? 99 : n);
    return b;
}
static void c_scan(int, char**) {
    const App* a = nav_current();
    if (a && (!strcmp(a->id, "grove.uart") || !strcmp(a->id, "grove.cont") || !strcmp(a->id, "grove.gps"))) { printf("ERR Grove pins in use by %s\n", a->id); return; }
    if (g_task) { g_scanning = true; g_rescan = true; }
    else if (!bus_start(GM_ONCE)) { printf("ERR task\n"); return; }
    printf("scan queued (wait for #EVT grove scan)\n");
}

void grove_gps_register();
void grove_apps_register() {
    g_mx = xSemaphoreCreateMutex();
    modules_add_child(8, &GROVE_SCAN);
    modules_add_child(8, &GROVE_SENS);
    modules_add_child(8, &GROVE_UART);
    grove_gps_register();   // grove_gps.cpp, shares G9/G10 as a UART
    modules_add_child(8, &GROVE_CONT);
    modules_set_info(8, grove_info);
    cli_register("grove.scan", c_scan, "scan the Grove I2C bus (G9/G10)");
}
