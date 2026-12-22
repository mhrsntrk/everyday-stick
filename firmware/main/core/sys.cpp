#include "esp_attr.h"
#include "battlog.h"
#include "sys.h"
#include "../apps/ir_core.h"
#include "app.h"
#include <M5Unified.h>
#include <string.h>
#include <stdio.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_littlefs.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_pm.h"
#include "esp_sntp.h"
#include "app.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"

static const char* TAG = "sys";
volatile Radio g_radio = R_NONE;
volatile int g_memo_queue = 0;
bool g_dev_no_sleep = false;   // dev: `nosleep on` keeps the screen on while on USB

uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

// ---------------- settings ----------------
static nvs_handle_t s_cfg;
void cfg_init() {
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); nvs_flash_init(); }
    nvs_open("cfg", NVS_READWRITE, &s_cfg);
}
bool cfg_get(const char* k, char* out, size_t len) { size_t l = len; return nvs_get_str(s_cfg, k, out, &l) == ESP_OK; }
void cfg_set(const char* k, const char* v) { nvs_set_str(s_cfg, k, v); nvs_commit(s_cfg); }
// Integer settings are read from hot paths (main loop, ticks, timer and NimBLE callbacks). An NVS read goes
// to flash and stalls the cache on both cores, so ints are served from a small RAM cache. Every write to the
// "cfg" namespace goes through cfg_set_int / cfg_erase, which keep the cache in step.
struct CfgSlot { char k[16]; int32_t v; bool present; bool used; };
static CfgSlot s_cache[48];
static int s_cache_next = 0;
static portMUX_TYPE s_cache_mux = portMUX_INITIALIZER_UNLOCKED;
static int cache_find(const char* k) {
    for (int i = 0; i < 48; i++) if (s_cache[i].used && !strncmp(s_cache[i].k, k, 15)) return i;
    return -1;
}
static void cache_put(const char* k, int32_t v, bool present) {
    taskENTER_CRITICAL(&s_cache_mux);
    int i = cache_find(k);
    if (i < 0) { i = s_cache_next; s_cache_next = (s_cache_next + 1) % 48; }
    strlcpy(s_cache[i].k, k, sizeof s_cache[i].k);
    s_cache[i].v = v; s_cache[i].present = present; s_cache[i].used = true;
    taskEXIT_CRITICAL(&s_cache_mux);
}
int cfg_get_int(const char* k, int def) {
    taskENTER_CRITICAL(&s_cache_mux);
    int i = cache_find(k);
    bool hit = i >= 0, present = hit && s_cache[i].present; int32_t v = hit ? s_cache[i].v : 0;
    taskEXIT_CRITICAL(&s_cache_mux);
    if (hit) return present ? v : def;
    present = nvs_get_i32(s_cfg, k, &v) == ESP_OK;
    cache_put(k, v, present);
    return present ? v : def;
}
void cfg_set_int(const char* k, int v) {
    taskENTER_CRITICAL(&s_cache_mux);
    int i = cache_find(k);
    bool same = i >= 0 && s_cache[i].present && s_cache[i].v == v;
    taskEXIT_CRITICAL(&s_cache_mux);
    if (same) return;   // no flash write for an unchanged value
    nvs_set_i32(s_cfg, k, v); nvs_commit(s_cfg);
    cache_put(k, v, true);
}
void cfg_erase(const char* k) {
    nvs_erase_key(s_cfg, k); nvs_commit(s_cfg);
    taskENTER_CRITICAL(&s_cache_mux);
    int i = cache_find(k); if (i >= 0) s_cache[i].used = false;
    taskEXIT_CRITICAL(&s_cache_mux);
}

// ---------------- filesystem ----------------
void fs_init() {
    esp_vfs_littlefs_conf_t c = {};
    c.base_path = "/fs"; c.partition_label = "storage"; c.format_if_mount_failed = true;
    esp_err_t e = esp_vfs_littlefs_register(&c);
    if (e != ESP_OK) ESP_LOGE(TAG, "littlefs %s", esp_err_to_name(e));
    mkdir("/fs/memo", 0775); mkdir("/fs/ir", 0775); mkdir("/fs/pcap", 0775); mkdir("/fs/logs", 0775);
}
size_t fs_total() { size_t t = 0, u = 0; esp_littlefs_info("storage", &t, &u); return t; }
size_t fs_used() { size_t t = 0, u = 0; esp_littlefs_info("storage", &t, &u); return u; }
size_t fs_dir_bytes(const char* dir) {
    DIR* d = opendir(dir); if (!d) return 0;
    size_t sum = 0; struct dirent* e; char p[300];
    while ((e = readdir(d))) { snprintf(p, sizeof p, "%s/%s", dir, e->d_name); struct stat st; if (!stat(p, &st)) sum += st.st_size; }
    closedir(d); return sum;
}

// ---------------- power ----------------
PowerInfo power_info() {
    PowerInfo p;
    p.pct = M5.Power.getBatteryLevel();
    p.volts = M5.Power.getBatteryVoltage() / 1000.0f;
    p.charging = M5.Power.isCharging() == m5::Power_Class::is_charging_t::is_charging;
    int vbus = M5.Power.getVBUSVoltage();
    p.usb = vbus > 4000 || p.charging;
    if (p.pct < 0) p.pct = 0;
    if (p.pct > 100) p.pct = 100;
    return p;
}
static uint32_t s_last_act = 0;
static int s_bright_state = 2;  // 2 on, 1 dim, 0 off
static DRAM_ATTR volatile bool s_lit = true;   // s_bright_state != 0, readable from the sleep path
volatile uint32_t g_wakes = 0;
static bool s_usb = true;       // assume USB until the first read: no light sleep before we know
static uint32_t s_sleep_test_until = 0;
int power_screen_state() { return s_bright_state; }
bool power_usb() { return s_usb; }
static void pm_apply(bool light_sleep);
void power_activity() {
    s_last_act = now_ms();
    if (s_bright_state != 2) {
        if (s_bright_state == 0) {
            // Light sleep stops the backlight PWM: end it before the screen lights, not at the next
            // power_loop() pass up to 500 ms later, or the screen flickers on wake.
            if (power_light_sleep()) pm_apply(false);
            M5.Display.wakeup(); g_wakes = g_wakes + 1;
        }
        M5.Display.setBrightness(cfg_get_int("bright", 110));
        s_bright_state = 2; s_lit = true;
    }
}
bool power_screen_off() { return s_bright_state == 0; }
static void sleep_policy(uint32_t now);
void power_loop(uint32_t now) {
    static uint32_t last = 0, last_usb = 0;
    if (now - last < 500) return;
    last = now;
    if (!last_usb || now - last_usb >= 2000) { last_usb = now; s_usb = power_info().usb; }
    int dim_s = cfg_get_int("dim_s", 20), off_s = cfg_get_int("off_s", 45);
    // `now` is from the start of the loop pass, so activity in this pass is newer: without the clamp the
    // difference wraps and the screen goes dark right after the key that lit it.
    int32_t since = (int32_t)(now - s_last_act);
    uint32_t idle = since > 0 ? (uint32_t)since / 1000 : 0;
    if (s_bright_state == 2 && idle >= (uint32_t)dim_s) { M5.Display.setBrightness(20); s_bright_state = 1; }
    if (s_bright_state == 1 && idle >= (uint32_t)off_s) {
        if (!(g_dev_no_sleep && (g_ir_capture || s_usb))) { M5.Display.sleep(); s_bright_state = 0; s_lit = false; }
    }
    sleep_policy(now);
}
void grove_power(bool on) {
    static int refs = 0;
    refs += on ? 1 : -1;
    if (refs < 0) refs = 0;
    bool want = refs > 0;
    static bool cur = false;
    if (want == cur) return;
    M5.Power.setExtOutput(want);
    cur = want;
    printf("#EVT grove power %d\n", want);
}
void power_off() { battlog_flush(); M5.Display.sleep(); M5.Power.powerOff(); }

// Dynamic frequency scaling. FreeRTOS holds a per-core max-frequency lock while a core runs a task and
// drops it in idle, so the CPU renders at 240 MHz and idles at 80 MHz with no lock of our own. APB stays at
// 80 MHz at both speeds on the S3, so SPI, I2C and RMT timings do not move.
//
// Automatic light sleep is switched on only while the screen is off and the stick is on battery, with no
// Wi-Fi, IR capture or audio running (the drivers' own PM locks also block it). BLE is fine: with modem sleep
// the controller keeps its timing on the main crystal while the CPU sleeps. In light sleep the CPU stops
// between main-loop wakes (every 25 ms, fast enough to catch a tap); RAM, PSRAM and peripherals keep their
// state. Never on USB: the USB-Serial/JTAG console stops while the chip sleeps. The backlight PWM stops too,
// which is why it waits for the screen to be off.
static DRAM_ATTR volatile uint64_t s_slept_us = 0;   // touched from the sleep path: internal RAM, not PSRAM
static DRAM_ATTR volatile uint32_t s_sleeps = 0;
static DRAM_ATTR volatile uint32_t s_lit_sleeps = 0; // sleeps with the screen lit: must stay 0
static bool s_ls_on = false;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
static IRAM_ATTR esp_err_t on_sleep_exit(int64_t slept_us, void*) {
    s_slept_us = s_slept_us + (uint64_t)slept_us;
    s_sleeps = s_sleeps + 1;
    if (s_lit) s_lit_sleeps = s_lit_sleeps + 1;
    return ESP_OK;
}
#endif
static void pm_apply(bool light_sleep) {
#if CONFIG_PM_ENABLE
    esp_pm_config_t c = {};
    c.max_freq_mhz = 240; c.min_freq_mhz = 80; c.light_sleep_enable = light_sleep;
    esp_err_t e = esp_pm_configure(&c);
    if (e != ESP_OK) { printf("#PM configure(ls=%d) failed: %s\n", light_sleep, esp_err_to_name(e)); return; }
    s_ls_on = light_sleep;
#endif
}
void power_cpu_policy() {
    static bool done = false;
    if (done) return;
    done = true;
    pm_apply(false);
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
    esp_pm_sleep_cbs_register_config_t cb = {};
    cb.exit_cb = on_sleep_exit;
    esp_pm_light_sleep_register_cbs(&cb);
#endif
}
bool power_light_sleep() { return s_ls_on; }
uint32_t power_lit_sleeps() { return s_lit_sleeps; }
void power_sleep_stats(uint64_t* us, uint32_t* n) { if (us) *us = s_slept_us; if (n) *n = s_sleeps; }
void power_sleep_test(int seconds) {
    s_sleep_test_until = now_ms() + (uint32_t)seconds * 1000;
    if (s_bright_state != 0) { M5.Display.sleep(); s_bright_state = 0; s_lit = false; }
}
static void sleep_policy(uint32_t now) {
    bool testing = s_sleep_test_until && (int32_t)(s_sleep_test_until - now) > 0;
    if (s_sleep_test_until && !testing) {
        s_sleep_test_until = 0;
        uint64_t us; uint32_t n; power_sleep_stats(&us, &n);
        printf("#EVT sleeptest done slept_ms=%llu sleeps=%u\n", (unsigned long long)(us / 1000), (unsigned)n);
    }
    bool want = s_bright_state == 0 && g_radio != R_WIFI && !g_ir_capture && cfg_get_int("lsleep", 1)
                && (!s_usb || testing);
    if (want != s_ls_on) pm_apply(want);
}

// ---------------- time ----------------
int tz_offset_min() { return cfg_get_int("tz", 60); }
bool time_valid() { return time(nullptr) > 1735689600; }  // 2025-01-01
void time_set_epoch(int64_t epoch) {
    struct timeval tv = {(time_t)epoch, 0};
    settimeofday(&tv, nullptr);
    if (M5.Rtc.isEnabled()) {
        struct tm tm; time_t t = epoch; gmtime_r(&t, &tm);
        M5.Rtc.setDateTime(&tm);
    }
}
struct TimeSync { int64_t epoch; int tz; const char* src; uint32_t at; };
static void time_sync_ui(void* p) {
    TimeSync* t = (TimeSync*)p;
    int64_t e = t->epoch + (int64_t)(now_ms() - t->at) / 1000;   // time spent in the queue
    int64_t drift = e - (int64_t)time(nullptr);
    time_set_epoch(e);
    if (t->tz > -900) cfg_set_int("tz", t->tz);
    printf("#EVT time %s epoch=%lld drift_s=%lld tz=%d\n", t->src, (long long)e, (long long)drift, tz_offset_min());
    g_dirty_status = true;
    free(t);
}
void time_sync(int64_t epoch, int tz_min, const char* src) {
    TimeSync* t = (TimeSync*)malloc(sizeof *t);
    if (!t) return;
    *t = {epoch, tz_min, src, now_ms()};
    ui_post(time_sync_ui, t);
}
static void sntp_cb(struct timeval* tv) { time_sync(tv->tv_sec, -1000, "ntp"); }
static void sntp_start_once() {
    if (esp_sntp_enabled()) return;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(sntp_cb);
    esp_sntp_init();
}

void time_init() {
    if (!M5.Rtc.isEnabled()) return;
    auto dt = M5.Rtc.getDateTime();
    if (dt.date.year < 2025) return;
    struct tm tm = {};
    tm.tm_year = dt.date.year - 1900; tm.tm_mon = dt.date.month - 1; tm.tm_mday = dt.date.date;
    tm.tm_hour = dt.time.hours; tm.tm_min = dt.time.minutes; tm.tm_sec = dt.time.seconds;
    setenv("TZ", "UTC0", 1); tzset();
    time_t t = mktime(&tm);
    struct timeval tv = {t, 0}; settimeofday(&tv, nullptr);
}

// ---------------- Wi-Fi ----------------
static bool s_wifi_init = false, s_wifi_started = false;
static EventGroupHandle_t s_wifi_ev;
static esp_netif_t* s_sta;
#define WIFI_GOT_IP BIT0
#define WIFI_FAIL BIT1

static void wifi_evt(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { xEventGroupClearBits(s_wifi_ev, WIFI_GOT_IP); xEventGroupSetBits(s_wifi_ev, WIFI_FAIL); }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { xEventGroupSetBits(s_wifi_ev, WIFI_GOT_IP); sntp_start_once(); }
}
static bool s_wifi_base = false;
bool wifi_up() {
    if (!s_wifi_base) {   // netif, event loop and handlers live for the whole run
        esp_netif_init();
        esp_event_loop_create_default();
        s_sta = esp_netif_create_default_wifi_sta();
        s_wifi_ev = xEventGroupCreate();
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_evt, nullptr);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_evt, nullptr);
        s_wifi_base = true;
    }
    if (!s_wifi_init) {   // the driver is torn down in wifi_down() to hand its RAM back
        if (g_radio == R_BLE) ble_down();
        wifi_init_config_t c = WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&c) != ESP_OK) return false;
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
        s_wifi_init = true;
    }
    if (!s_wifi_started) {
        if (g_radio == R_BLE) ble_down();
        esp_wifi_set_mode(WIFI_MODE_STA);
        if (esp_wifi_start() != ESP_OK) return false;
        s_wifi_started = true;
    }
    g_radio = R_WIFI; g_dirty_status = true;
    return true;
}
void wifi_down() {
    if (!s_wifi_init) return;   // init can succeed and start fail: the driver's buffers still need freeing
    if (s_wifi_started) {
        esp_wifi_set_promiscuous(false);
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
    esp_wifi_deinit();
    s_wifi_init = false;
    s_wifi_started = false;
    xEventGroupClearBits(s_wifi_ev, WIFI_GOT_IP);
    if (g_radio == R_WIFI) g_radio = R_NONE;
    g_dirty_status = true;
}
bool wifi_connected() { return s_wifi_ev && (xEventGroupGetBits(s_wifi_ev) & WIFI_GOT_IP); }

static nvs_handle_t wifi_nvs() { static nvs_handle_t h = 0; if (!h) nvs_open("wifi", NVS_READWRITE, &h); return h; }
int wifi_saved(char ssids[][33], int max) {
    int n = 0; char key[4]; char val[100];
    for (int i = 0; i < 8 && n < max; i++) {
        snprintf(key, sizeof key, "n%d", i); size_t l = sizeof val;
        if (nvs_get_str(wifi_nvs(), key, val, &l) == ESP_OK) { char* nl = strchr(val, '\n'); if (nl) *nl = 0; strncpy(ssids[n], val, 32); ssids[n][32] = 0; n++; }
    }
    return n;
}
static bool wifi_lookup(const char* ssid, char* pass) {
    char key[4]; char val[100];
    for (int i = 0; i < 8; i++) {
        snprintf(key, sizeof key, "n%d", i); size_t l = sizeof val;
        if (nvs_get_str(wifi_nvs(), key, val, &l) == ESP_OK) {
            char* nl = strchr(val, '\n'); if (!nl) continue; *nl = 0;
            if (!strcmp(val, ssid)) { strcpy(pass, nl + 1); return true; }
        }
    }
    return false;
}
void wifi_add(const char* ssid, const char* pass) {
    wifi_forget(ssid);
    char key[4]; char val[100]; snprintf(val, sizeof val, "%s\n%s", ssid, pass);
    for (int i = 0; i < 8; i++) {
        snprintf(key, sizeof key, "n%d", i); size_t l = 0;
        if (nvs_get_str(wifi_nvs(), key, nullptr, &l) != ESP_OK) { nvs_set_str(wifi_nvs(), key, val); nvs_commit(wifi_nvs()); return; }
    }
    nvs_set_str(wifi_nvs(), "n7", val); nvs_commit(wifi_nvs());
}
void wifi_forget(const char* ssid) {
    char key[4]; char val[100];
    for (int i = 0; i < 8; i++) {
        snprintf(key, sizeof key, "n%d", i); size_t l = sizeof val;
        if (nvs_get_str(wifi_nvs(), key, val, &l) == ESP_OK) { char* nl = strchr(val, '\n'); if (nl) *nl = 0; if (!strcmp(val, ssid)) nvs_erase_key(wifi_nvs(), key); }
    }
    nvs_commit(wifi_nvs());
}
bool wifi_connect_known(int timeout_ms) {
    if (wifi_connected()) return true;
    if (!wifi_up()) return false;
    wifi_scan_config_t sc = {}; sc.show_hidden = false;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return false;
    uint16_t n = 30; EXT_RAM_BSS_ATTR static wifi_ap_record_t recs[30];
    esp_wifi_scan_get_ap_records(&n, recs);
    char pass[70];
    for (int i = 0; i < n; i++) {   // records are sorted by RSSI
        if (!wifi_lookup((const char*)recs[i].ssid, pass)) continue;
        wifi_config_t wc = {};
        strncpy((char*)wc.sta.ssid, (const char*)recs[i].ssid, 32);
        strncpy((char*)wc.sta.password, pass, 64);
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        xEventGroupClearBits(s_wifi_ev, WIFI_GOT_IP | WIFI_FAIL);
        esp_wifi_connect();
        EventBits_t b = xEventGroupWaitBits(s_wifi_ev, WIFI_GOT_IP | WIFI_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
        if (b & WIFI_GOT_IP) return true;
        esp_wifi_disconnect();
    }
    return false;
}

// ---------------- BLE host ----------------
static bool s_ble_on = false;
static SemaphoreHandle_t s_ble_sync;
static void ble_host_task(void*) { nimble_port_run(); nimble_port_freertos_deinit(); }
static void ble_on_sync() { if (s_ble_sync) xSemaphoreGive(s_ble_sync); }
bool ble_up() {
    if (s_ble_on) return true;
    if (g_radio == R_WIFI) wifi_down();
    if (!s_ble_sync) s_ble_sync = xSemaphoreCreateBinary();
    if (nimble_port_init() != ESP_OK) return false;
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_svc_gap_init();
    ble_svc_gap_device_name_set("everyday-stick");
    nimble_port_freertos_init(ble_host_task);
    xSemaphoreTake(s_ble_sync, pdMS_TO_TICKS(3000));
    s_ble_on = true; g_radio = R_BLE; g_dirty_status = true;
    return true;
}
void ble_down() {
    if (!s_ble_on) return;
    ble_gap_disc_cancel();
    nimble_port_stop();
    nimble_port_deinit();
    s_ble_on = false;
    if (g_radio == R_BLE) g_radio = R_NONE;
    g_dirty_status = true;
}
