// Standby saver: with the screen off on battery and nothing timing-critical open, the UI loop runs at 10 Hz
// (keys wake it by interrupt) and the IMU buffers step samples itself at low power.
#pragma once
#include <stdint.h>
void saver_init();
void saver_tick(uint32_t now);   // UI loop: decides the mode before keys and app ticks run
bool saver_on();
int  saver_variant();            // 0 off, 1 on, 2 on with BLE down (A/B runs only)
void saver_wait(uint32_t ms);    // sleep until the next pass or a key press
bool saver_keys_armed();
