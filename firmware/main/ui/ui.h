// UI helpers: chrome (status band, title row, key strip), text, pixel art.
#pragma once
#include "theme.h"
#include <stdint.h>

// Screen layers. The status band and key strip are persistent; apps own the
// title row + body region via ui_app_root().
void ui_init();
lv_obj_t* ui_app_root();            // area between status band and key strip (y 14..222)
void ui_clear_app();                // delete all children of the app root
void ui_status_refresh();           // redraw status band (time, radios, battery)
void ui_keys(const char* a, bool a_hold, const char* b, bool b_hold);  // key strip
void ui_keys_hidden(bool hidden);
void ui_status_hidden(bool hidden);   // full-screen apps (torch, screen test)

// Title row inside app root: back chevron (unless modal), orange badge, name, sub text.
lv_obj_t* ui_title(lv_obj_t* root, int module, const char* name, const char* sub, bool modal = false);
void ui_title_sub(const char* sub);           // update the sub text of the current title
lv_obj_t* ui_body(lv_obj_t* root);            // body container under the title row

// Text
enum Size { S11, S22, S44 };
lv_obj_t* ui_text(lv_obj_t* parent, int x, int y, const char* txt, Size s = S11, lv_color_t c = lv_color_hex(0x1B1B1B));
lv_obj_t* ui_text_r(lv_obj_t* parent, int right_x, int y, const char* txt, Size s = S11, lv_color_t c = lv_color_hex(0x1B1B1B)); // right aligned
void ui_set_text(lv_obj_t* label, const char* txt);
void ui_set_textf(lv_obj_t* label, const char* fmt, ...);
lv_obj_t* ui_stamp(lv_obj_t* parent, int x, int y, const char* txt, lv_color_t c, bool right = false);

// Shapes
lv_obj_t* ui_rect(lv_obj_t* parent, int x, int y, int w, int h, lv_color_t fill);
lv_obj_t* ui_box(lv_obj_t* parent, int x, int y, int w, int h, lv_color_t border, int radius = 0); // 1px outline
lv_obj_t* ui_hline(lv_obj_t* parent, int x, int y, int w, lv_color_t c);
lv_obj_t* ui_dash(lv_obj_t* parent, int x, int y, int w);   // dotted rule

// Pixel art: rows of '0'/'1'. Returns a canvas (transparent where '0').
lv_obj_t* ui_bits(lv_obj_t* parent, int x, int y, const char* const* rows, int nrows, lv_color_t c, int scale = 1);
lv_obj_t* ui_pnum(lv_obj_t* parent, int x, int y, const char* digits, lv_color_t c, int scale = 1); // 3x5 numerals
int ui_pnum_w(const char* digits, int scale = 1);

// Icons (7x7 unless noted)
enum Icon { IC_WIFI, IC_BLE, IC_MIC, IC_BELL, IC_IR, IC_PLANE, IC_CLOCK, IC_PLUG, IC_LOCK, IC_BACK, IC_PLAY, IC_STOP };
lv_obj_t* ui_icon(lv_obj_t* parent, int x, int y, Icon ic, lv_color_t c);

// Generic list menu (submenus / pickers). Rows 18px, 11px text, selected row orange.
struct MenuItem { const char* label; const char* value; };
struct Menu {
    lv_obj_t* cont = nullptr;
    int count = 0, sel = 0, top = 0, rows_visible = 0, row_h = 18, y0 = 0;
    MenuItem items[48];
    lv_obj_t* rows[16];
};
void menu_build(Menu& m, lv_obj_t* parent, int y, int h, int row_h = 18);
void menu_set(Menu& m, int idx, const char* label, const char* value);
void menu_render(Menu& m);
void menu_next(Menu& m);
void menu_prev(Menu& m);

// Utility
const char* fmt(const char* f, ...);   // rotating static buffer printf
