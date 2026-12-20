#include "esp_pm.h"
#include "battlog.h"
#include "esp_rom_sys.h"
#include "cli.h"
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "esp_timer.h"
#include "../apps/ir_core.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "mbedtls/base64.h"
#include "ui/ui.h"
#include "src/display/lv_display_private.h"

extern uint16_t* g_fb;          // full framebuffer (main.cpp)
extern void input_inject(Key k);

struct Cmd { const char* name; cli_fn fn; const char* help; };
static Cmd s_cmds[96];
static int s_ncmds = 0;
static QueueHandle_t s_q;

void cli_register(const char* name, cli_fn fn, const char* help) {
    if (s_ncmds < 96) s_cmds[s_ncmds++] = {name, fn, help};
}

static void cli_task(void*) {
    static char line[640];
    int n = 0;
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (c == '\r') continue;
        if (c == '\n') {
            line[n] = 0;
            if (n) { char* copy = strdup(line); if (xQueueSend(s_q, &copy, pdMS_TO_TICKS(100)) != pdTRUE) free(copy); }
            n = 0;
        } else if (n < (int)sizeof(line) - 1) line[n++] = (char)c;
    }
}

static void dump_shot() {
    // Framebuffer is RGB565 little-endian, 135x240. Print as base64 lines of 540 bytes (2 rows).
    printf("#SHOT %d %d RGB565LE\n", SCR_W, SCR_H);
    static unsigned char out[800];
    const unsigned char* src = (const unsigned char*)g_fb;
    size_t total = SCR_W * SCR_H * 2;
    for (size_t off = 0; off < total; off += 540) {
        size_t chunk = total - off < 540 ? total - off : 540, olen = 0;
        mbedtls_base64_encode(out, sizeof out, &olen, src + off, chunk);
        out[olen] = 0;
        printf("%s\n", out);
    }
    fflush(stdout);
}
static bool s_shot_pending = false;
void cli_request_shot() { s_shot_pending = true; }

static void exec(char* line) {
    char* argv[12]; int argc = 0;
    for (char* t = strtok(line, " "); t && argc < 12; t = strtok(nullptr, " ")) argv[argc++] = t;
    if (!argc) return;
    for (int i = 0; i < s_ncmds; i++) if (!strcmp(argv[0], s_cmds[i].name)) { s_cmds[i].fn(argc, argv); return; }
    printf("ERR unknown command '%s' (try help)\n", argv[0]);
}

void cli_poll() {
    char* line;
    while (s_q && xQueueReceive(s_q, &line, 0) == pdTRUE) {
        exec(line);
        free(line);
        if (s_shot_pending) { s_shot_pending = false; lv_refr_now(nullptr); dump_shot(); }
        printf("#END\n");
        fflush(stdout);
    }
}

// ---------------- built-in commands ----------------
static void c_help(int, char**) { for (int i = 0; i < s_ncmds; i++) printf("%-10s %s\n", s_cmds[i].name, s_cmds[i].help); }
static void c_shot(int, char**) { cli_request_shot(); }
static Key parse_key(const char* k, const char* act) {
    bool a = (k[0] == 'a' || k[0] == 'A');
    if (!strcmp(act, "tap")) return a ? K_A_TAP : K_B_TAP;
    if (!strcmp(act, "down")) return a ? K_A_DOWN : K_B_DOWN;
    if (!strcmp(act, "hold")) return a ? K_A_HOLD : K_B_HOLD;
    if (!strcmp(act, "up")) return a ? K_A_UP : K_B_UP;
    return K_NONE;
}
static void c_key(int argc, char** argv) {
    if (argc < 2) { printf("usage: key a|b [tap|hold|down|up|press]\n"); return; }
    power_activity();
    const char* act = argc > 2 ? argv[2] : "tap";
    if (!strcmp(act, "press")) {   // full hold gesture: down, hold, up
        bool a = argv[1][0] == 'a';
        input_inject(a ? K_A_DOWN : K_B_DOWN); input_inject(a ? K_A_HOLD : K_B_HOLD); input_inject(a ? K_A_UP : K_B_UP);
        return;
    }
    Key k = parse_key(argv[1], act);
    if (k == K_NONE) { printf("ERR bad key\n"); return; }
    input_inject(k);
}
static void c_open(int argc, char** argv) {
    if (argc < 2) { printf("usage: open <id>\n"); return; }
    const App* a = apps_find(argv[1]);
    if (!a) { printf("ERR no app '%s'\n", argv[1]); return; }
    power_activity();
    // Scripted opens start from home so the stack stays shallow and BACK leads somewhere sane.
    nav_home();
    if (strcmp(argv[1], "home")) nav_push(a);
}
static void c_back(int, char**) { nav_back(); }
static void c_home(int, char**) { nav_home(); }
static void c_apps(int, char**) {
    for (int i = 0; i < modules_count(); i++) {
        const Module* m = modules_get(i);
        printf("%s:", m->id);
        for (int j = 0; j < m->nchildren; j++) printf(" %s", m->children[j]->id);
        printf("\n");
    }
}
static void c_stat(int, char**) {
    if (g_ir_capture) { printf("busy: IR capture running (PMIC reads paused)\n"); return; }
    PowerInfo p = power_info();
    const esp_partition_t* run = esp_ota_get_running_partition();
    printf("app=%s heap=%u big=%u psram=%u minheap=%u batt=%d%% %.2fV chg=%d usb=%d fs=%u/%u radio=%d up=%lus part=%s\n",
           nav_current() ? nav_current()->id : "-", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           p.pct, p.volts, p.charging, p.usb, (unsigned)fs_used(), (unsigned)fs_total(), (int)g_radio,
           (unsigned long)(now_ms() / 1000), run ? run->label : "?");
}
static void c_time(int argc, char** argv) {
    if (argc > 1) time_set_epoch(atoll(argv[1]));
    printf("epoch=%lld valid=%d tz=%d\n", (long long)time(nullptr), time_valid(), tz_offset_min());
    g_dirty_status = true;
}
static void c_tz(int argc, char** argv) { if (argc > 1) cfg_set_int("tz", atoi(argv[1])); printf("tz=%d\n", tz_offset_min()); g_dirty_status = true; }
static void c_cfg(int argc, char** argv) {
    if (argc >= 3 && !strcmp(argv[1], "get")) { char b[600]; if (cfg_get(argv[2], b, sizeof b)) printf("%s\n", b); else printf("int=%d\n", cfg_get_int(argv[2], -99999)); return; }
    if (argc >= 4 && !strcmp(argv[1], "set")) {
        // join remaining args with spaces
        char b[600] = ""; for (int i = 3; i < argc; i++) { if (i > 3) strlcat(b, " ", sizeof b); strlcat(b, argv[i], sizeof b); }
        cfg_set(argv[2], b); printf("ok\n"); return;
    }
    if (argc >= 4 && !strcmp(argv[1], "seti")) { cfg_set_int(argv[2], atoi(argv[3])); printf("ok\n"); return; }
    if (argc >= 3 && !strcmp(argv[1], "del")) { cfg_erase(argv[2]); printf("ok\n"); return; }
    printf("usage: cfg get|set|seti|del <key> [value]\n");
}
static void c_wifi(int argc, char** argv) {
    if (argc >= 4 && !strcmp(argv[1], "add")) { wifi_add(argv[2], argv[3]); printf("saved %s\n", argv[2]); return; }
    if (argc >= 3 && !strcmp(argv[1], "forget")) { wifi_forget(argv[2]); printf("ok\n"); return; }
    if (argc >= 2 && !strcmp(argv[1], "list")) { char s[8][33]; int n = wifi_saved(s, 8); for (int i = 0; i < n; i++) printf("%s\n", s[i]); return; }
    if (argc >= 2 && !strcmp(argv[1], "connect")) { bool ok = wifi_connect_known(8000); printf("connected=%d\n", ok); return; }
    if (argc >= 2 && !strcmp(argv[1], "down")) { wifi_down(); printf("ok\n"); return; }
    printf("usage: wifi add <ssid> <pass> | forget <ssid> | list | connect | down\n");
}
static void c_night(int argc, char** argv) {
    if (argc < 2) { printf("theme=%s night=%d\n", theme_mode() == 2 ? "auto" : theme_mode() ? "night" : "day", theme_is_night()); return; }
    const char* a = argv[1];
    int m = !strcmp(a, "auto") ? 2 : (!strcmp(a, "on") || !strcmp(a, "1")) ? 1 : 0;
    theme_set_mode(m);
    printf("theme=%s night=%d\n", m == 2 ? "auto" : m ? "night" : "day", theme_is_night());
}
// perf: snapshot now, report from an esp_timer callback after the window, so the UI loop keeps running.
static TaskStatus_t* s_pa; static UBaseType_t s_pna; static configRUN_TIME_COUNTER_TYPE s_pta;
static uint32_t s_pl0; static int s_pms; static esp_timer_handle_t s_ptimer;
extern volatile uint32_t g_loop_count;
static void perf_report(void*) {
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t* b = (TaskStatus_t*)heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (!b) { free(s_pa); s_pa = nullptr; return; }
    configRUN_TIME_COUNTER_TYPE tb; UBaseType_t nb = uxTaskGetSystemState(b, n, &tb); uint32_t l1 = g_loop_count;
    double total = (double)(tb - s_pta) * portNUM_PROCESSORS;
    printf("#PERF window_ms=%d loop_hz=%.0f cpu_mhz=%u screen=%s\n", s_pms, (l1 - s_pl0) * 1000.0 / s_pms,
           (unsigned)esp_rom_get_cpu_ticks_per_us(), power_screen_off() ? "off" : "on");
    for (UBaseType_t i = 0; i < nb; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (UBaseType_t j = 0; j < s_pna; j++) if (s_pa[j].xHandle == b[i].xHandle) prev = s_pa[j].ulRunTimeCounter;
        double pct = total > 0 ? 100.0 * (b[i].ulRunTimeCounter - prev) / total : 0;
        if (pct >= 0.1 || !strcmp(b[i].pcTaskName, "main"))
            printf("#PERF task %-14s cpu=%5.1f%% core=%d prio=%u stack_free=%u\n", b[i].pcTaskName, pct,
                   b[i].xCoreID > 1 ? -1 : (int)b[i].xCoreID, (unsigned)b[i].uxCurrentPriority, (unsigned)b[i].usStackHighWaterMark);
    }
    printf("#PERF end\n"); fflush(stdout);
    free(b); free(s_pa); s_pa = nullptr;
}
static void c_perf(int argc, char** argv) {
    if (s_pa) { printf("busy\n"); return; }
    s_pms = argc > 1 ? atoi(argv[1]) : 2000; if (s_pms < 200 || s_pms > 10000) s_pms = 2000;
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    s_pa = (TaskStatus_t*)heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (!s_pa) { printf("ERR no mem\n"); return; }
    s_pna = uxTaskGetSystemState(s_pa, n, &s_pta); s_pl0 = g_loop_count;
    if (!s_ptimer) { esp_timer_create_args_t ta = {}; ta.callback = perf_report; ta.name = "perf"; esp_timer_create(&ta, &s_ptimer); }
    esp_timer_start_once(s_ptimer, (uint64_t)s_pms * 1000);
    printf("sampling %d ms (wait for #PERF end)\n", s_pms);
}
static void c_lvdbg(int, char**) {
    extern int64_t g_flush_us;
    g_flush_us = 0;
    int64_t t0 = esp_timer_get_time();
    lv_obj_invalidate(lv_screen_active()); lv_obj_invalidate(lv_layer_top());
    lv_refr_now(nullptr);
    int64_t total = esp_timer_get_time() - t0;
    printf("full_redraw_us=%lld flush_us=%lld render_us=%lld cpu_mhz=%u\n", (long long)total, (long long)g_flush_us,
           (long long)(total - g_flush_us), (unsigned)esp_rom_get_cpu_ticks_per_us());
    lv_mem_monitor_t m; lv_mem_monitor(&m);
    lv_display_t* d = lv_display_get_default();
    printf("objs screen=%u root=%u top=%u sys=%u\n", (unsigned)lv_obj_get_child_count(lv_screen_active()),
           (unsigned)lv_obj_get_child_count(ui_app_root()), (unsigned)lv_obj_get_child_count(lv_layer_top()),
           (unsigned)lv_obj_get_child_count(lv_layer_sys()));
    printf("lvmem total=%u free=%u biggest=%u used=%d%% frag=%d%% rendering=%d inv_p=%d\n", (unsigned)m.total_size, (unsigned)m.free_size,
           (unsigned)m.free_biggest_size, (int)m.used_pct, (int)m.frag_pct, (int)d->rendering_in_progress, (int)d->inv_p);
}
static void c_reboot(int, char**) { battlog_flush(); printf("rebooting\n#END\n"); fflush(stdout); vTaskDelay(100); esp_restart(); }
static void c_bright(int argc, char** argv) { if (argc > 1) { cfg_set_int("bright", atoi(argv[1])); M5.Display.setBrightness(atoi(argv[1])); } printf("bright=%d\n", cfg_get_int("bright", 110)); }

void cli_start() {
    usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    c.rx_buffer_size = 1024; c.tx_buffer_size = 4096;
    usb_serial_jtag_driver_install(&c);
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdin, nullptr, _IONBF, 0);
    s_q = xQueueCreate(8, sizeof(char*));
    cli_register("help", c_help, "list commands");
    cli_register("shot", c_shot, "dump framebuffer (RGB565 base64)");
    cli_register("key", c_key, "key a|b tap|hold|down|up|press");
    cli_register("open", c_open, "open <app id>");
    cli_register("back", c_back, "go back");
    cli_register("home", c_home, "go to launcher");
    cli_register("apps", c_apps, "list modules and app ids");
    cli_register("stat", c_stat, "system status");
    cli_register("time", c_time, "time [epoch]");
    cli_register("tz", c_tz, "tz [minutes from UTC]");
    cli_register("cfg", c_cfg, "cfg get|set|seti|del");
    cli_register("wifi", c_wifi, "wifi add|forget|list|connect|down");
    cli_register("night", c_night, "night [on|off|auto]");
    cli_register("bright", c_bright, "bright [0-255]");
    cli_register("pm", [](int, char**) {
        esp_pm_config_t c = {}; esp_pm_get_configuration(&c);
        printf("max=%d min=%d ls=%d cpu_mhz=%u\n", c.max_freq_mhz, c.min_freq_mhz, c.light_sleep_enable, (unsigned)esp_rom_get_cpu_ticks_per_us());
        esp_pm_dump_locks(stdout);
    }, "pm: DFS config and locks");
    cli_register("sleeptest", [](int argc, char** argv) {
        int s = argc > 1 ? atoi(argv[1]) : 20; if (s < 5 || s > 120) s = 20;
        printf("screen off, light sleep for %d s even on USB: the console drops until it ends\n#END\n", s); fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(50));
        power_sleep_test(s);
    }, "sleeptest [s]: dev check of automatic light sleep");
    cli_register("led", [](int argc, char** argv) {
        if (argc > 1) cfg_set_int("led", !strcmp(argv[1], "on") ? 2 : !strcmp(argv[1], "off") ? 0 : 1);
        printf("led=%d (0 off, 1 pulse when the screen is off, 2 on)\n", cfg_get_int("led", 1));
    }, "led [on|off|pulse]: status LED");
    cli_register("nosleep", [](int argc, char** argv) {   // dev: on USB the screen stays on unless this is off
        if (argc > 1) g_dev_no_sleep = strcmp(argv[1], "off") != 0;
        printf("nosleep=%d\n", g_dev_no_sleep);
    }, "nosleep [on|off]: keep the screen on while on USB");
    cli_register("reboot", c_reboot, "restart");
    cli_register("perf", c_perf, "perf [ms]: CPU per task, stacks, loop rate");
    cli_register("lvdbg", c_lvdbg, "LVGL memory/render state");
    xTaskCreatePinnedToCore(cli_task, "cli", 4096, nullptr, 3, nullptr, 0);
}
