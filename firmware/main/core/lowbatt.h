// Low-battery guard: warns at 15% and 5%, powers off cleanly before the cell is drained flat.
#pragma once
#include <stdint.h>
void lowbatt_tick(uint32_t now);   // UI loop, every pass
void lowbatt_fake(int mv);         // test hook: pretend the battery reads mv, off USB (0 = real readings).
                                   // The power-off is then only announced (#EVT lowbatt off).
int lowbatt_mv();                  // smoothed reading, 0 before the first sample
