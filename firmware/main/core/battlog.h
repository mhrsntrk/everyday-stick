// Battery logger: what the stick did and what it cost, for later power tuning.
// One CSV line per minute on battery (every 10 minutes on USB) in /fs/logs/batt.csv, buffered in RAM and
// written every 10 lines, on USB plug-in, at low battery and before a reboot or power-off.
#pragma once
#include <stdint.h>
void battlog_init();             // after fs_init and time_init: writes the boot line (reset reason)
void battlog_tick(uint32_t now); // every main-loop pass: cheap accounting, samples once a period
void battlog_key();              // a physical key press
void battlog_flush();            // write buffered lines now
void battlog_note(const char* line);   // append an event line ("#..." with newline)
void battlog_split(uint32_t now);      // close the current period early, before a mode changes
