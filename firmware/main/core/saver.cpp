#include "saver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <initializer_list>
#include "sys.h"
#include "app.h"
#include "cli.h"
#include "apps.h"
#include "battlog.h"
#include "../apps/ir_core.h"
#include "../apps/utils_common.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define KEY_A GPIO_NUM_11
#define KEY_B GPIO_NUM_12
#define AB_BLOCK_MS (20 * 60 * 1000)

static DRAM_ATTR TaskHandle_t s_task = nullptr;
static bool s_on = false, s_armed = false, s_force = false;
static uint32_t s_key_at = 0;
static int s_variant = 1;

// Level interrupts (the only kind that wakes light sleep) keep firing while the key is down: switch them off
// here, and let the loop re-arm once both keys are up.
static void IRAM_ATTR key_isr(void*) {
    gpio_intr_disable(KEY_A);
    gpio_intr_disable(KEY_B);
    BaseType_t w = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &w);
    portYIELD_FROM_ISR(w);
}
static void arm() {
    if (!gpio_get_level(KEY_A) || !gpio_get_level(KEY_B)) return;
    for (gpio_num_t k : {KEY_A, KEY_B}) { gpio_wakeup_enable(k, GPIO_INTR_LOW_LEVEL); gpio_intr_enable(k); }
    s_armed = true;
}
static void disarm() {
    for (gpio_num_t k : {KEY_A, KEY_B}) { gpio_intr_disable(k); gpio_wakeup_disable(k); }
    s_armed = false;
}

// Apps that need nothing faster than 10 Hz while the screen is off.
static bool quiet_app() {
    const App* a = nav_current();
    if (!a) return false;
    for (const char* id : {"home", "notify.list", "utils.clock", "utils.steps"}) if (!strcmp(a->id, id)) return true;
    return false;
}

bool saver_on() { return s_on; }
int saver_variant() { return s_variant; }
bool saver_keys_armed() { return s_armed; }

void saver_tick(uint32_t now) {
    // A/B run: alternate variants in 20-minute blocks so the discharge curve cancels out of the comparison.
    int ab = cfg_get_int("pwr_ab", 0);
    int v = cfg_get_int("pwr_save", 1) ? 1 : 0;
    if (ab >= 2 && !power_usb()) v = (int)(now / AB_BLOCK_MS) % (ab > 3 ? 3 : ab);
    if (v != s_variant) {
        battlog_split(now);   // close the log period with the old variant
        s_variant = v;
        notify_pause(v == 2);
        char l[48]; snprintf(l, sizeof l, "#var,%lld,%d\n", (long long)time(nullptr), v);
        battlog_note(l);
    }
    bool want = v > 0 && power_screen_off() && (power_light_sleep() || s_force) && !g_ir_capture && quiet_app();
    if (want != s_on) {
        s_on = want;
        utils_imu_low(want);
        if (!want && s_armed) disarm();
        s_key_at = now - 1000;
    }
    if (s_on && !s_armed && now - s_key_at > 300) arm();
}

void saver_wait(uint32_t ms) {
    if (!s_on || !s_armed) { vTaskDelay(pdMS_TO_TICKS(ms)); return; }
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms))) { s_armed = false; s_key_at = now_ms(); }
}

static void c_saver(int argc, char** argv) {
    if (argc > 1) {
        if (!strcmp(argv[1], "force")) s_force = true;          // dev: also on USB, without light sleep
        else if (!strcmp(argv[1], "unforce")) s_force = false;
        else cfg_set_int("pwr_save", strcmp(argv[1], "off") != 0);
    }
    printf("saver cfg=%d on=%d variant=%d keys_armed=%d force=%d\n", cfg_get_int("pwr_save", 1), s_on, s_variant, s_armed, s_force);
}
static void c_abtest(int argc, char** argv) {
    if (argc > 1) cfg_set_int("pwr_ab", !strcmp(argv[1], "off") ? 0 : !strcmp(argv[1], "ble") ? 3 : 2);
    printf("abtest=%d (0 off, 2 saver off/on, 3 also BLE down), 20 min blocks on battery\n", cfg_get_int("pwr_ab", 0));
}

void saver_init() {
    s_task = xTaskGetCurrentTaskHandle();
    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) printf("#SAVER isr service: %s\n", esp_err_to_name(e));
    for (gpio_num_t k : {KEY_A, KEY_B}) { gpio_intr_disable(k); gpio_isr_handler_add(k, key_isr, nullptr); gpio_intr_disable(k); }
    esp_sleep_enable_gpio_wakeup();
    cli_register("saver", c_saver, "saver [on|off|force|unforce]: standby saver");
    cli_register("abtest", c_abtest, "abtest [on|ble|off]: alternate power variants on battery");
}
