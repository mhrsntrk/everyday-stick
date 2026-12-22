// Low-battery guard. Works on millivolts, smoothed over about 40 s, because a nearly empty cell swings by
// +-40 mV and dips further under radio or speaker load. Never acts on USB, nor in the first minute after boot:
// an empty stick put on a charger boots before VBUS is seen and must not switch itself off again.
#include "lowbatt.h"
#include <stdio.h>
#include <time.h>
#include "sys.h"
#include "app.h"
#include "battlog.h"
#include "../apps/ir_core.h"
#include "../ui/ui.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BOOT_GRACE_MS 60000
#define BANNER_MS 8000
#define WARN1_MV 3420   // 15% on the PMIC scale (3300 mV = 0%, 8 mV per percent)
#define WARN2_MV 3340   // 5%
#define OFF_MV 3300     // cfg lowbatt_mv overrides, 0 disables the power-off

static float s_ema = 0;
static int s_fake = 0, s_warned = 0;   // s_warned: 0 none, 1 = 15% shown, 2 = 5% shown; once per discharge
static bool s_off_said = false;
static lv_obj_t* s_banner = nullptr;
static uint32_t s_banner_at = 0;

static void banner_gone(lv_event_t*) { s_banner = nullptr; }   // also when a theme change cleans the layer
static void banner_hide() { if (s_banner) lv_obj_delete(s_banner); }
static lv_obj_t* overlay(int y, int h, lv_color_t c) {
    banner_hide();
    s_banner = ui_rect(lv_layer_top(), 0, y, SCR_W, h, c);
    lv_obj_add_event_cb(s_banner, banner_gone, LV_EVENT_DELETE, nullptr);
    s_banner_at = now_ms();
    power_activity();
    return s_banner;
}
static void note(const char* what) {
    char l[80];
    snprintf(l, sizeof l, "#lowbatt,%lld,%d,%s\n", (long long)time(nullptr), (int)s_ema, what);
    printf("#EVT lowbatt %s mv=%d%s\n", what, (int)s_ema, s_fake ? " fake" : "");
    if (!s_fake) { battlog_note(l); battlog_flush(); }
}
// A banner over whatever is open: it takes no keys and does not interrupt a recording or a call.
static void warn(int level) {
    s_warned = level;
    lv_color_t white = lv_color_hex(0xFBFAF6);
    lv_obj_t* o = overlay(32, 46, P.red);
    ui_text(o, 4, 5, "LOW BATT", S22, white);
    ui_text(o, 4, 30, level == 2 ? "5% \xC2\xB7 CHARGE NOW" : "15% \xC2\xB7 CHARGE SOON", S11, white);
    note(level == 2 ? "warn5" : "warn15");
}
static void power_down() {
    if (s_off_said) return;
    s_off_said = true;
    if (!s_fake) nav_home();   // runs the open app's leave(): a take in progress is saved
    lv_obj_t* o = overlay(0, SCR_H, P.ink);
    ui_text(o, 4, 84, "BATTERY", S22, P.paper);
    ui_text(o, 4, 108, "EMPTY", S22, P.paper);
    ui_text(o, 4, 140, "CHARGE TO START", S11, P.paper);
    note("off");
    if (s_fake) return;
    lv_display_enable_invalidation(lv_display_get_default(), true);
    lv_refr_now(nullptr);
    for (int i = 0; i < 12; i++) {   // 3 s to read it; plugging in cancels
        vTaskDelay(pdMS_TO_TICKS(250));
        if (power_info().usb) { note("cancelled"); s_off_said = false; banner_hide(); return; }
    }
    power_off();
}

int lowbatt_mv() { return (int)s_ema; }
void lowbatt_fake(int mv) {
    s_fake = mv; s_ema = 0; s_warned = 0; s_off_said = false;
    banner_hide();
}

void lowbatt_tick(uint32_t now) {
    static uint32_t last = 0;
    if (s_banner && !s_off_said && now - s_banner_at >= BANNER_MS) banner_hide();
    if (now - last < (s_fake ? 200u : 5000u)) return;
    last = now;
    if (!s_fake) {
        if (now < BOOT_GRACE_MS || g_ir_capture) return;   // PMIC reads put false pulses on the IR receiver
        if (power_usb()) { s_ema = 0; s_warned = 0; s_off_said = false; return; }
    }
    int mv = s_fake ? s_fake : (int)(power_info().volts * 1000 + 0.5f);
    if (mv < 2500) return;   // failed read
    if (s_ema == 0) s_ema = mv + 40;   // start high: one low sample never triggers anything
    s_ema += (mv - s_ema) / 8;
    int off = cfg_get_int("lowbatt_mv", OFF_MV);
    if (off > 0 && s_ema <= off) power_down();
    else if (s_ema <= WARN2_MV && s_warned < 2) warn(2);
    else if (s_ema <= WARN1_MV && s_warned < 1) warn(1);
}
