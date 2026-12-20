// App framework: navigation stack + key dispatch.
#pragma once
#include "lvgl.h"
#include <stdint.h>

enum Key : uint8_t {
    K_NONE = 0,
    K_A_TAP, K_A_HOLD, K_A_UP,      // K_*_HOLD fires once at hold threshold; K_*_UP on release after a hold
    K_B_TAP, K_B_HOLD, K_B_UP,
    K_A_DOWN, K_B_DOWN,             // raw press edge (for push-to-talk)
};

struct App {
    const char* id;        // CLI id, e.g. "wifi.scan"
    const char* name;      // title row name
    uint8_t module;        // badge number
    void (*enter)(lv_obj_t* root);
    void (*leave)();
    bool (*key)(Key k);    // return true if handled
    void (*tick)(uint32_t now_ms);
    bool modal;            // no hold-B back
    uint32_t tick_ms;      // tick period (0 = every loop)
};

void nav_push(const App* app);
void nav_replace(const App* app);
void nav_back();
void nav_home();
const App* nav_current();
void nav_dispatch(Key k);
void nav_tick(uint32_t now);

// Registry
void apps_register(const App* app);
const App* apps_find(const char* id);
int apps_count();
const App* apps_at(int i);

// Module submenu helper: a module is an App whose screen is a list of child apps.
struct Module {
    uint8_t num;
    const char* name;     // "WIFI"
    const char* id;       // "wifi"
    const App* children[24];
    int nchildren;
    const char* (*info)();   // live value for launcher right column
};
const Module* modules_get(int i);   // 0..7
int modules_count();
void modules_add_child(int module_num, const App* app);
const App* module_app(int module_num);
void modules_set_info(int module_num, const char* (*info)());
void modules_init();

// Long-running background helpers can post UI work here (runs on the UI loop).
void ui_post(void (*fn)(void*), void* arg);
void ui_post_drain();

extern bool g_dirty_status;
