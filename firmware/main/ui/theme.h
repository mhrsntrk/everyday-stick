// everyday-stick visual tokens (see DESIGN.md). 135x240 portrait.
#pragma once
#include "lvgl.h"

extern const lv_font_t font_dm11;
extern const lv_font_t font_dm22;
extern const lv_font_t font_dm44;

#define SCR_W 135
#define SCR_H 240
#define SB_H 13      // status band (incl. 1px rule)
#define TT_H 18      // title row (incl. 1px rule)
#define KS_H 17      // key strip (incl. 1px rule)
#define BODY_Y (SB_H + 1 + TT_H + 1)   // 33? kept as mock: band 13 + rule, title 18 + rule
#define PAD 4

struct Palette {
    lv_color_t paper, console, key, ink, soft, rule, orange, red, redtext, green, onOrange;
};

extern Palette P;          // active palette
void theme_set_night(bool night);
bool theme_is_night();
int theme_mode();              // 0 day, 1 night, 2 auto (night 20:00-07:00 local), stored in cfg "night"
void theme_set_mode(int mode); // saves, applies and rebuilds the UI
void theme_auto_tick();        // call about once a minute: follows the clock in auto mode

static inline lv_color_t hex(uint32_t c) { return lv_color_hex(c); }
