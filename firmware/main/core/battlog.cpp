// Battery logger. The PM1 PMIC has no current sensor, so drain is read from the voltage and percentage
// slope; each line carries what the stick was doing in that period so the slope can be attributed:
// screen on / dim / off seconds, light-sleep seconds, CPU busy share, radio seconds, key presses, app.
#include "battlog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include "sys.h"
#include "app.h"
#include "cli.h"
#include "apps.h"
#include "lowbatt.h"
#include "saver.h"
#include "../apps/ble_core.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LOG_PATH "/fs/logs/batt.csv"
#define OLD_PATH "/fs/logs/batt.1.csv"
#define ROTATE_BYTES (96 * 1024)   // ~26 h of battery minutes per file; one older file is kept
#define BUF_BYTES 2048
#define HEADER "# epoch,up_s,mv,pct,chg,usb,ls,on_s,dim_s,off_s,sleep_s,sleeps,wakes,keys,cpu_pct,wifi_s,ble_s,int_kb,big_kb,app,var,loops,links,itvl_ms,lat,adv\n"

static char* s_buf;
static size_t s_len;
static int s_lines;
static bool s_ready;

static uint32_t s_last, s_period_start;
static uint32_t s_on_ms, s_dim_ms, s_off_ms, s_wifi_ms, s_ble_ms, s_keys;
static uint64_t s_slept0;
static uint32_t s_sleeps0, s_wakes0;
static configRUN_TIME_COUNTER_TYPE s_idle0[2];
static int64_t s_wall0;
static int s_prev_usb = -1;
static uint32_t s_loops0;
extern volatile uint32_t g_loop_count;

static void append(const char* line) {
    if (!s_buf) return;
    size_t n = strlen(line);
    if (s_len + n >= BUF_BYTES) battlog_flush();
    if (n >= BUF_BYTES) return;
    memcpy(s_buf + s_len, line, n);
    s_len += n;
    s_lines++;
}

void battlog_flush() {
    if (!s_ready || !s_len) return;
    struct stat st;
    if (stat(LOG_PATH, &st) == 0 && st.st_size > ROTATE_BYTES) { remove(OLD_PATH); rename(LOG_PATH, OLD_PATH); }
    bool fresh = stat(LOG_PATH, &st) != 0;
    FILE* f = fopen(LOG_PATH, "a");
    if (!f) return;
    if (fresh) fputs(HEADER, f);
    fwrite(s_buf, 1, s_len, f);
    fclose(f);
    s_len = 0;
    s_lines = 0;
}

static void reset_period(uint32_t now) {
    s_period_start = now;
    s_on_ms = s_dim_ms = s_off_ms = s_wifi_ms = s_ble_ms = s_keys = 0;
    power_sleep_stats(&s_slept0, &s_sleeps0);
    s_wakes0 = g_wakes;
    s_idle0[0] = ulTaskGetIdleRunTimeCounterForCore(0);
    s_idle0[1] = ulTaskGetIdleRunTimeCounterForCore(1);
    s_wall0 = esp_timer_get_time();
    s_loops0 = g_loop_count;
}

static const char* reset_name(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON: return "poweron";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT: return "wdt";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_USB: return "usb";
        default: return "other";
    }
}

static void sample(uint32_t now) {
    PowerInfo p = power_info();
    uint64_t slept; uint32_t sleeps;
    power_sleep_stats(&slept, &sleeps);
    int64_t wall = esp_timer_get_time() - s_wall0;
    // Run-time counters are 32-bit microseconds: unsigned deltas survive the wrap at ~71 minutes.
    uint32_t idle = (uint32_t)(ulTaskGetIdleRunTimeCounterForCore(0) - s_idle0[0])
                  + (uint32_t)(ulTaskGetIdleRunTimeCounterForCore(1) - s_idle0[1]);
    int cpu = wall > 0 ? (int)(100 - (int64_t)idle * 100 / (2 * wall)) : 0;
    if (cpu < 0) cpu = 0;
    const App* a = nav_current();
    int itvl = 0, lat = 0;
    blec_link_params(&itvl, &lat);
    char line[240];
    snprintf(line, sizeof line, "%lld,%u,%d,%d,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%d,%u,%u,%u,%u,%s,%d,%u,%d,%d,%d,%d\n",
             (long long)time(nullptr), (unsigned)(now / 1000), (int)(p.volts * 1000 + 0.5f), p.pct, p.charging,
             p.usb, power_light_sleep(), (unsigned)(s_on_ms / 1000), (unsigned)(s_dim_ms / 1000),
             (unsigned)(s_off_ms / 1000), (unsigned)((slept - s_slept0) / 1000000), (unsigned)(sleeps - s_sleeps0),
             (unsigned)(g_wakes - s_wakes0), (unsigned)s_keys, cpu, (unsigned)(s_wifi_ms / 1000),
             (unsigned)(s_ble_ms / 1000), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024), a ? a->id : "-",
             saver_variant(), (unsigned)(g_loop_count - s_loops0), blec_periph_links(), itvl, lat, blec_periph_advertising());
    append(line);
    if (s_lines >= 10 || (!p.usb && p.pct <= 5)) battlog_flush();
    reset_period(now);
}

void battlog_note(const char* line) { if (s_ready) append(line); }
void battlog_split(uint32_t now) { if (s_ready && now - s_period_start >= 1000) sample(now); }
void battlog_key() { s_keys++; }

void battlog_tick(uint32_t now) {
    if (!s_ready) return;
    uint32_t dt = now - s_last;
    s_last = now;
    if (dt > 5000) dt = 5000;   // a long stall is not attributed to one state
    int st = power_screen_state();
    if (st == 2) s_on_ms += dt; else if (st == 1) s_dim_ms += dt; else s_off_ms += dt;
    if (g_radio == R_WIFI) s_wifi_ms += dt;
    if (g_radio == R_BLE) s_ble_ms += dt;

    int usb = power_usb();
    if (usb != s_prev_usb) {
        if (s_prev_usb >= 0) {
            sample(now);   // close the period with the old state
            char ev[64];
            snprintf(ev, sizeof ev, "#usb,%lld,%d\n", (long long)time(nullptr), usb);
            append(ev);
            if (usb) battlog_flush();   // back on power: the battery session is complete
        }
        s_prev_usb = usb;
    }
    if (now - s_period_start >= (usb ? 600000u : 60000u)) sample(now);
}

static void c_batt(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "flush")) { battlog_flush(); printf("ok\n"); return; }
    if (!strcmp(sub, "clear")) { s_len = 0; s_lines = 0; remove(LOG_PATH); remove(OLD_PATH); printf("ok\n"); return; }
    if (!strcmp(sub, "dump")) {
        battlog_flush();
        const char* paths[2] = {OLD_PATH, LOG_PATH};
        for (int i = 0; i < 2; i++) {
            FILE* f = fopen(paths[i], "r");
            if (!f) continue;
            char l[260];
            while (fgets(l, sizeof l, f)) fputs(l, stdout);
            fclose(f);
        }
        return;
    }
    if (!strcmp(sub, "fake")) {   // batt fake <mv>|off: drive the low-battery guard on USB
        lowbatt_fake(argc > 2 ? atoi(argv[2]) : 0); printf("ok\n"); return;
    }
    if (!strcmp(sub, "sample")) { sample(now_ms()); printf("ok\n"); return; }
    struct stat st; long a = stat(LOG_PATH, &st) == 0 ? (long)st.st_size : 0, b = stat(OLD_PATH, &st) == 0 ? (long)st.st_size : 0;
    uint64_t us; uint32_t n; power_sleep_stats(&us, &n);
    printf("log=%ld old=%ld buffered=%u lines usb=%d ls=%d slept_s=%llu sleeps=%u wakes=%u lit_sleeps=%u\n", a, b, (unsigned)s_lines,
           power_usb(), power_light_sleep(), (unsigned long long)(us / 1000000), (unsigned)n, (unsigned)g_wakes, (unsigned)power_lit_sleeps());
}

void battlog_init() {
    s_buf = (char*)heap_caps_malloc(BUF_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_buf) return;
    mkdir("/fs/logs", 0775);
    // A log written with other columns is set aside, so every file matches its header.
    if (FILE* f = fopen(LOG_PATH, "r")) {
        char h[260] = "";
        bool same = fgets(h, sizeof h, f) && !strcmp(h, HEADER);
        fclose(f);
        if (!same) { remove(OLD_PATH); rename(LOG_PATH, OLD_PATH); }
    }
    s_ready = true;
    s_last = now_ms();
    reset_period(s_last);
    char line[120];
    snprintf(line, sizeof line, "#boot,%lld,%s,fw=%s\n", (long long)time(nullptr), reset_name(esp_reset_reason()), FW_VERSION);
    append(line);
    battlog_flush();
    cli_register("batt", c_batt, "batt [dump|flush|clear|sample|fake <mv>]: battery log");
}
