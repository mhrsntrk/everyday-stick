#include "app.h"
#include "ui.h"
#include "sys.h"
#include <string.h>
#include <stdio.h>

bool g_dirty_status = true;

// ---------------- registry ----------------
static const App* s_apps[96];
static int s_napps = 0;
void apps_register(const App* a) { if (s_napps < 96) s_apps[s_napps++] = a; }
int apps_count() { return s_napps; }
const App* apps_at(int i) { return (i >= 0 && i < s_napps) ? s_apps[i] : nullptr; }

// ---------------- modules ----------------
static void module_enter(lv_obj_t* root);
static bool module_key(Key k);

static Module s_mods[8] = {
    {1, "MEMO", "memo"}, {2, "NOTIFY", "notify"}, {3, "WIFI", "wifi"}, {4, "BLE", "ble"},
    {5, "IR", "ir"}, {6, "GLANCE", "glance"}, {7, "UTILS", "utils"}, {8, "GROVE", "grove"},
};
static App s_mod_apps[8];
static Menu s_mod_menu;
static int s_mod_sel[8];

const Module* modules_get(int i) { return (i >= 0 && i < 8) ? &s_mods[i] : nullptr; }
int modules_count() { return 8; }
const App* module_app(int num) { return (num >= 1 && num <= 8) ? &s_mod_apps[num - 1] : nullptr; }
void modules_add_child(int num, const App* app) {
    Module& m = s_mods[num - 1];
    if (m.nchildren < 24) m.children[m.nchildren++] = app;
    apps_register(app);
}
void modules_set_info(int num, const char* (*info)()) { s_mods[num - 1].info = info; }

static int mod_index_of(const App* a) {
    for (int i = 0; i < 8; i++) if (a == &s_mod_apps[i]) return i;
    return -1;
}

static void module_enter(lv_obj_t* root) {
    int mi = mod_index_of(nav_current());
    Module& m = s_mods[mi];
    ui_title(root, m.num, m.name, fmt("%d", m.nchildren));
    lv_obj_t* body = ui_body(root);
    s_mod_menu = Menu();
    menu_build(s_mod_menu, body, 0, 190, 19);
    for (int i = 0; i < m.nchildren; i++) menu_set(s_mod_menu, i, m.children[i]->name, nullptr);
    s_mod_menu.sel = s_mod_sel[mi] < m.nchildren ? s_mod_sel[mi] : 0;
    menu_render(s_mod_menu);
    if (m.nchildren == 0) ui_text(body, 4, 8, "NOTHING HERE YET", S11, P.soft);
    ui_keys("OPEN", false, "NEXT", false);
}
static bool module_key(Key k) {
    int mi = mod_index_of(nav_current());
    Module& m = s_mods[mi];
    if (k == K_B_TAP) { menu_next(s_mod_menu); s_mod_sel[mi] = s_mod_menu.sel; return true; }
    if (k == K_A_TAP && m.nchildren) { nav_push(m.children[s_mod_menu.sel]); return true; }
    return false;
}

// ---------------- launcher ----------------
static int s_home_sel = 2;
static lv_obj_t* s_home_rows;

static void home_render() {
    lv_obj_clean(s_home_rows);
    for (int i = 0; i < 8; i++) {
        bool sel = i == s_home_sel;
        lv_obj_t* r = ui_rect(s_home_rows, 0, i * 26, SCR_W, 26, sel ? P.orange : P.paper);
        if (i < 7 && !sel) ui_hline(r, 0, 25, SCR_W, P.rule);
        lv_obj_t* sq = sel ? ui_rect(r, 4, 5, 15, 15, hex(0x1B1B1B)) : ui_box(r, 4, 5, 15, 15, P.ink);
        char d[4]; snprintf(d, sizeof d, "%02d", s_mods[i].num);
        ui_pnum(sq, 4, 5, d, sel ? P.orange : P.ink);
        ui_text(r, 25, 2, s_mods[i].name, S22, sel ? P.onOrange : P.ink);
        const char* info = s_mods[i].info ? s_mods[i].info() : (s_mods[i].nchildren ? "" : "--");
        ui_text_r(r, SCR_W - 5, 8, info, S11, sel ? P.onOrange : P.soft);
    }
}
static void home_enter(lv_obj_t* root) {
    s_home_rows = lv_obj_create(root);
    lv_obj_remove_style_all(s_home_rows);
    lv_obj_clear_flag(s_home_rows, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_home_rows, 0, 1); lv_obj_set_size(s_home_rows, SCR_W, 208);
    home_render();
    ui_keys("OPEN", false, "NEXT", false);
}
static bool home_key(Key k) {
    if (k == K_B_TAP) { s_home_sel = (s_home_sel + 1) % 8; home_render(); return true; }
    if (k == K_A_TAP) {
        Module& m = s_mods[s_home_sel];
        if (m.nchildren == 1) nav_push(m.children[0]);
        else nav_push(&s_mod_apps[s_home_sel]);
        return true;
    }
    if (k == K_B_HOLD) return true;   // already home
    return false;
}
static void home_tick(uint32_t) {
    static char last[8][24];
    bool changed = false;
    for (int i = 0; i < 8; i++) {
        const char* info = s_mods[i].info ? s_mods[i].info() : (s_mods[i].nchildren ? "" : "--");
        if (strncmp(last[i], info, sizeof last[i] - 1)) { strlcpy(last[i], info, sizeof last[i]); changed = true; }
    }
    if (changed) home_render();
}
static const App APP_HOME = {"home", "HOME", 0, home_enter, nullptr, home_key, home_tick, true, 5000};

// ---------------- navigation ----------------
static const App* s_stack[12];
static int s_depth = 0;

static void enter_top() {
    ui_clear_app();
    const App* a = s_stack[s_depth - 1];
    if (a->enter) a->enter(ui_app_root());
}
void nav_push(const App* a) {
    if (!a) return;
    if (s_depth && s_stack[s_depth - 1]->leave) s_stack[s_depth - 1]->leave();
    if (s_depth == 12) {  // full: drop the oldest entry above home, never ignore the push
        memmove(&s_stack[1], &s_stack[2], sizeof(s_stack[0]) * 10);
        s_depth = 11;
    }
    s_stack[s_depth++] = a;
    enter_top();
    printf("#NAV %s\n", a->id);
}
void nav_replace(const App* a) {
    if (s_depth && s_stack[s_depth - 1]->leave) s_stack[s_depth - 1]->leave();
    if (s_depth) s_stack[s_depth - 1] = a; else s_stack[s_depth++] = a;
    enter_top();
}
void nav_back() {
    if (s_depth <= 1) return;
    if (s_stack[s_depth - 1]->leave) s_stack[s_depth - 1]->leave();
    s_depth--;
    enter_top();
    printf("#NAV %s\n", s_stack[s_depth - 1]->id);
}
void nav_home() {
    while (s_depth > 1) { if (s_stack[s_depth - 1]->leave) s_stack[s_depth - 1]->leave(); s_depth--; }
    if (!s_depth) s_stack[s_depth++] = &APP_HOME;
    enter_top();
}
const App* nav_current() { return s_depth ? s_stack[s_depth - 1] : nullptr; }
void nav_dispatch(Key k) {
    const App* a = nav_current();
    if (!a) return;
    if (a->key && a->key(k)) return;
    if (k == K_B_HOLD && !a->modal) nav_back();
}
void nav_tick(uint32_t now) {
    static uint32_t last = 0;
    const App* a = nav_current();
    if (!a || !a->tick) return;
    if (a->tick_ms == 0 || now - last >= a->tick_ms) { last = now; a->tick(now); }
}

const App* apps_find(const char* id) {
    if (!strcmp(id, "home")) return &APP_HOME;
    for (int i = 0; i < 8; i++) if (!strcmp(id, s_mods[i].id)) return &s_mod_apps[i];
    for (int i = 0; i < s_napps; i++) if (!strcmp(id, s_apps[i]->id)) return s_apps[i];
    return nullptr;
}

void modules_init() {
    for (int i = 0; i < 8; i++)
        s_mod_apps[i] = {s_mods[i].id, s_mods[i].name, s_mods[i].num, module_enter, nullptr, module_key, nullptr, false, 0};
    s_stack[0] = &APP_HOME; s_depth = 1;
}

// ---------------- UI post queue ----------------
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
struct Post { void (*fn)(void*); void* arg; };
static QueueHandle_t s_postq;
void ui_post(void (*fn)(void*), void* arg) {
    if (!s_postq) s_postq = xQueueCreate(32, sizeof(Post));
    Post p{fn, arg};
    xQueueSend(s_postq, &p, 0);
}
void ui_post_drain() {
    if (!s_postq) return;
    Post p;
    while (xQueueReceive(s_postq, &p, 0) == pdTRUE) p.fn(p.arg);
}
