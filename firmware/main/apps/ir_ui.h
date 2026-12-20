// Shared bits for the IR app screens (title TX flash, notes, room line).
#pragma once
#include "lvgl.h"
#include <stdint.h>

void irui_title(lv_obj_t* root, const char* name, const char* sub);   // module 05 title + hidden TX marker
void irui_sub(const char* sub);           // resting sub text (restored after flashes/notes)
void irui_tx_flash();                     // IR icon + "TX" in the title row for 120 ms
void irui_note(const char* txt, uint32_t ms = 900);   // temporary sub text
void irui_tick(uint32_t now);             // call from every IR app tick (tick_ms <= 40)
void irui_room_line(lv_obj_t* body, int y);           // "ROOM: <name>" in soft ink
const char* irui_trunc(const char* s, int maxch);      // fits a string into maxch columns

void ir_learn_register();                 // LEARN, DECODER, TIMING, MACROS (ir_learn.cpp)
