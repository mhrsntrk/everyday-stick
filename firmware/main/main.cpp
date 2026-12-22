#include "esp_memory_utils.h"
// everyday-stick: pocket multi-tool firmware for M5StickS3.
#include <M5Unified.h>
#include <math.h>
#include "lvgl.h"
#include "ui.h"
#include "app.h"
#include "sys.h"
#include "cli.h"
#include "apps.h"
#include "ir_core.h"
#include "battlog.h"
#include "lowbatt.h"
#include "saver.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static const char* TAG = "main";
uint16_t* g_fb = nullptr;
static lv_display_t* s_disp;
static QueueHandle_t s_keyq;
volatile uint32_t g_loop_count = 0;
int64_t g_flush_us = 0;   // time spent pushing pixels over SPI (lvdbg)

void input_inject(Key k) { if (s_keyq) xQueueSend(s_keyq, &k, 0); }

static uint32_t tick_cb() { return (uint32_t)(esp_timer_get_time() / 1000); }

static void flush_cb(lv_display_t* d, const lv_area_t* a, uint8_t* px) {
    // DIRECT mode: px is the full framebuffer. One address window per area: full-width areas are one
    // contiguous block; narrower ones stream row by row into the same window.
    int w = a->x2 - a->x1 + 1, h = a->y2 - a->y1 + 1;
    int64_t t0 = esp_timer_get_time();
    M5.Display.startWrite();
    if (w == SCR_W) {
        M5.Display.pushImage(0, a->y1, w, h, (const lgfx::rgb565_t*)(g_fb + a->y1 * SCR_W));
    } else {
        M5.Display.setAddrWindow(a->x1, a->y1, w, h);
        for (int y = a->y1; y <= a->y2; y++)
            M5.Display.writePixels((const lgfx::rgb565_t*)(g_fb + y * SCR_W + a->x1), w);
    }
    M5.Display.endWrite();
    g_flush_us += esp_timer_get_time() - t0;
    lv_display_flush_ready(d);
}

int theme_mode() { int m = cfg_get_int("night", 0); return m < 0 || m > 2 ? 0 : m; }
static bool theme_wanted_night() {
    int m = theme_mode();
    if (m != 2) return m == 1;
    time_t t = time(nullptr) + tz_offset_min() * 60;
    struct tm tm; gmtime_r(&t, &tm);
    return tm.tm_hour >= 20 || tm.tm_hour < 7;
}
void ui_rebuild();
void theme_auto_tick() {
    bool want = theme_wanted_night();
    if (want != theme_is_night()) { theme_set_night(want); ui_rebuild(); }
}
void theme_set_mode(int mode) {
    cfg_set_int("night", mode);
    theme_set_night(theme_wanted_night());
    ui_rebuild();
}

void ui_rebuild() {
    lv_obj_set_style_bg_color(lv_screen_active(), P.paper, 0);
    lv_obj_clean(lv_layer_top());
    lv_obj_clean(lv_screen_active());
    ui_init();
    const App* cur = nav_current();
    if (cur) nav_replace(cur);
}

// ---------- buttons ----------
static void poll_buttons() {
    static bool held[2] = {false, false};
    static bool waking[2] = {false, false};   // a press that woke the screen does nothing else
    bool swap = cfg_get_int("swapkeys", 0);
    m5::Button_Class* btn[2] = {&M5.BtnA, &M5.BtnB};
    for (int i = 0; i < 2; i++) {
        m5::Button_Class& b = *btn[i];
        int logical = swap ? 1 - i : i;   // 0 = A, 1 = B
        bool a = logical == 0;
        if (b.wasPressed()) {
            printf("#HW btn%c down -> %c\n", i ? 'B' : 'A', a ? 'A' : 'B');
            battlog_key();
            waking[i] = power_screen_off();
            power_activity();
            held[i] = false;
            if (!waking[i]) input_inject(a ? K_A_DOWN : K_B_DOWN);
        }
        if (waking[i]) { if (b.wasReleased()) waking[i] = false; continue; }
        if (b.wasHold()) { held[i] = true; input_inject(a ? K_A_HOLD : K_B_HOLD); }
        if (b.wasReleased()) {
            input_inject(held[i] ? (a ? K_A_UP : K_B_UP) : (a ? K_A_TAP : K_B_TAP));
            held[i] = false;
        }
    }
}

// ---------- power key ----------
// PM1 defaults: single click resets the ESP, double click powers off, long press enters download mode.
// All three are turned off at boot and the firmware owns the key: a click is BACK (or wakes the screen),
// holding it 2 s powers off. A hung firmware is caught by the main-loop watchdog, which reboots.
// BTN_STATUS: bit0 = pressed now, bit7 = a press happened since the last read (latched), so a short
// click between two polls is not lost.
#define PM1_REG_IRQ_MASK3  0x45
#define PM1_REG_BTN_STATUS 0x48
#define PM1_REG_BTN_CFG1   0x49   // bit7 DL_LOCK, bit0 SINGLE_RST_DIS
#define PM1_REG_BTN_CFG2   0x4A   // bit0 DOUBLE_OFF_DIS
static bool s_pwrkey_ok = false;
static void pwrkey_init() {
    if (M5.getBoard() != m5::board_t::board_M5StickS3) return;
    auto& pm = M5.Power.M5pm1;
    uint8_t c1 = pm.readRegister8(PM1_REG_BTN_CFG1), c2 = pm.readRegister8(PM1_REG_BTN_CFG2);
    pm.writeRegister8(PM1_REG_BTN_CFG1, c1 | 0x81);
    pm.writeRegister8(PM1_REG_BTN_CFG2, c2 | 0x01);
    pm.writeRegister8(PM1_REG_IRQ_MASK3, 0x07);   // button IRQs off: the key is polled
    pm.readRegister8(PM1_REG_BTN_STATUS);         // drop a latched boot press
    uint8_t n1 = pm.readRegister8(PM1_REG_BTN_CFG1), n2 = pm.readRegister8(PM1_REG_BTN_CFG2);
    s_pwrkey_ok = (n1 & 0x81) == 0x81 && (n2 & 0x01);
    printf("#PWRKEY cfg1 0x%02x->0x%02x cfg2 0x%02x->0x%02x ok=%d\n", c1, n1, c2, n2, s_pwrkey_ok);
}
static void power_off_now() {
    printf("#HW pwr long -> power off\n");
    lv_obj_t* o = ui_rect(lv_layer_top(), 0, 0, SCR_W, SCR_H, P.ink);
    ui_text(o, 8, 100, "OFF", S44, P.paper);
    lv_display_enable_invalidation(s_disp, true);
    lv_refr_now(nullptr);
    battlog_flush();
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(700));
    M5.Display.sleep();
    M5.Power.powerOff();
}
static void poll_pwrkey(uint32_t now) {
    static uint32_t last = 0, down_at = 0;
    static bool down = false;
    if (!s_pwrkey_ok || now - last < (power_screen_off() ? 200u : 80u)) return;
    last = now;
    uint8_t st = M5.Power.M5pm1.readRegister8(PM1_REG_BTN_STATUS);
    bool pressed = st & 0x01;
    if (pressed) {
        if (!down) { down = true; down_at = now; }
        if (now - down_at >= 2000) power_off_now();
        return;
    }
    bool click = down || (st & 0x80);   // released after a short press, or a press entirely between polls
    down = false;
    if (!click) return;
    printf("#HW pwr click\n");
    battlog_key();
    bool was_off = power_screen_off();
    power_activity();
    if (was_off) return;   // the first press only wakes, like the other keys
    const App* a = nav_current();
    if (a && !a->modal) input_inject(K_B_HOLD);   // BACK; modal screens (call, pairing) ignore it
}

// ---------- status LED ----------
// The green LED (PM1 LED_EN, on/off only) is off while the screen is on. With the screen off it gives a
// short pulse every 30 s so the stick visibly is alive without a constant light. cfg "led": 0 off, 1 pulse, 2 on.
static bool led_tick(uint32_t now) {   // true while a pulse is lit
    static int8_t lit = -1;
    static uint32_t pulse_at = 0;
    int mode = cfg_get_int("led", 1);
    bool want;
    if (mode == 2) want = true;
    else if (mode == 0 || !power_screen_off()) want = false;
    else {
        if (now - pulse_at >= 30000) pulse_at = now;
        want = now - pulse_at < 30;
    }
    if (want != (lit == 1)) { M5.Power.M5pm1.setLedEnLevel(want); lit = want; }
    return want && mode != 2;
}

extern "C" void app_main() {
    // Framebuffer first: 64.8 KB contiguous internal RAM, before Wi-Fi/BLE/modules fragment the heap.
    const size_t fbsz = SCR_W * SCR_H * 2;
    // PSRAM: a full redraw takes ~25 ms either way (SPI-bound), and keeping 65 KB of internal RAM free
    // is what lets the Wi-Fi driver find contiguous DMA buffers after BLE has run.
    g_fb = (uint16_t*)heap_caps_malloc(fbsz, MALLOC_CAP_SPIRAM);
    if (!g_fb) g_fb = (uint16_t*)heap_caps_malloc(fbsz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    printf("#FB %s free_int=%u\n", g_fb ? (esp_ptr_internal(g_fb) ? "internal" : "psram") : "NONE",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    auto cfg = M5.config();
    cfg.clear_display = true;
    cfg.internal_imu = true;
    cfg.internal_rtc = true;
    cfg.internal_spk = true;
    cfg.internal_mic = true;
    cfg.pmic_button = false;
    cfg.output_power = false;  // the Grove 5 V boost runs only while a Grove app is open (grove_power)   // the PM1 power key is unused; reading it cost an I2C transaction every loop
    M5.begin(cfg);
    // Speaker and mic share the ES8311; keep both off (amp off) until an app needs one. IR RX needs the amp off.
    M5.Speaker.end();
    M5.Mic.end();
    M5.Display.setRotation(0);
    ESP_LOGI(TAG, "board=%d display %dx%d", (int)M5.getBoard(), M5.Display.width(), M5.Display.height());
    M5.BtnA.setHoldThresh(600);
    M5.BtnB.setHoldThresh(600);

    cfg_init();
    power_cpu_policy();
    fs_init();
    time_init();
    M5.Display.setBrightness(cfg_get_int("bright", 110));
    theme_set_night(false);   // corrected by theme_auto_tick() once the clock is loaded

    s_keyq = xQueueCreate(16, sizeof(Key));
    lv_init();
    lv_tick_set_cb(tick_cb);
    s_disp = lv_display_create(SCR_W, SCR_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, g_fb, nullptr, fbsz, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(s_disp, flush_cb);

    ui_init();
    modules_init();
    apps_init();
    cli_start();
    battlog_init();
    pwrkey_init();
    saver_init();
    nav_home();
    power_activity();
    printf("#BOOT everyday-stick %s\n", FW_VERSION);

    uint32_t last_status = 0;
    esp_task_wdt_add(nullptr);   // a stalled UI loop reboots (the power key is firmware-owned)
    for (;;) {
        uint32_t now = now_ms();
        esp_task_wdt_reset();
        // An OTA image boots on probation: if it never runs 30 s (crash loop, watchdog), the bootloader
        // falls back to the previous slot. Surviving 30 s of the main loop confirms it.
        static bool s_app_ok = false;
        if (!s_app_ok && now > 30000) { s_app_ok = true; esp_ota_mark_app_valid_cancel_rollback(); }
        if (g_ir_capture) {
            // IR receive on G42 picks up false pulses from PMIC I2C traffic, and M5.update() polls the
            // PM1 power key every loop. While capturing, feed the two GPIO keys directly instead.
            M5.BtnA.setRawState(now, !gpio_get_level(GPIO_NUM_11));
            M5.BtnB.setRawState(now, !gpio_get_level(GPIO_NUM_12));
        } else {
            M5.update();
        }
        poll_buttons();
        poll_pwrkey(now);
        saver_tick(now);
        bool pulse = led_tick(now);
        Key k;
        while (xQueueReceive(s_keyq, &k, 0) == pdTRUE) {
            bool was_off = power_screen_off();
            power_activity();
            if (was_off && (k == K_A_TAP || k == K_B_TAP)) continue;   // injected keys (CLI) wake too
            nav_dispatch(k);
        }
        cli_poll();
        ui_post_drain();
        static uint32_t last_theme = 0;
        if (now - last_theme > 30000 || !last_theme) { last_theme = now ? now : 1; theme_auto_tick(); }
        if (!g_ir_capture && (g_dirty_status || now - last_status > 10000)) { g_dirty_status = false; last_status = now; ui_status_refresh(); }
        nav_tick(now);
        // Screen off: LVGL timers (alarm, step counter) keep running, but nothing is drawn or pushed.
        bool off = power_screen_off();
        if (off != !lv_display_is_invalidation_enabled(s_disp)) {
            lv_display_enable_invalidation(s_disp, !off);
            lv_timer_t* refr = lv_display_get_refr_timer(s_disp);   // its 20 ms wake has nothing to do while off
            if (off) lv_timer_pause(refr); else lv_timer_resume(refr);
            if (!off) lv_obj_invalidate(lv_screen_active());
        }
        uint32_t next = lv_timer_handler();
        g_loop_count = g_loop_count + 1;
        fflush(stdout);   // #EVT lines from key handlers and ticks reach the host promptly
        power_loop(now);
        battlog_tick(now);
        lowbatt_tick(now);
        notify_keepalive(now);
        // Wait for the next LVGL timer, but poll keys at least every 10 ms (25 ms with the screen off).
        uint32_t wait = off ? 25 : (next < 5 ? 5 : next > 10 ? 10 : next);
        // Standby saver: keys interrupt the wait, so 100 ms is enough (next = LVGL's own timers).
        if (off && saver_on() && saver_keys_armed() && !pulse) wait = next < 25 ? 25 : next > 100 ? 100 : next;
        saver_wait(wait);
    }
}
