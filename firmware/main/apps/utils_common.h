// 07 UTILS: shared helpers for the utils apps (utils_*.cpp).
#pragma once
#include "app.h"
#include "ui.h"
#include "sys.h"
#include <stdint.h>
#include <time.h>

#define U_MOD 7
#define U_DEG "\xC2\xB0"      // degree sign (font has U+00B0)
#define U_DOT "\xC2\xB7"      // middle dot  (font has U+00B7)
#define U_R   (SCR_W - 4)     // right inset x for ui_text_r

// ---- module clock (skewable by `utils.ff <sec>` for tests) ----
uint32_t u_ms();                 // now_ms() + skew
time_t   u_epoch();              // time(nullptr) + skew (UTC)
bool     u_local(struct tm* out, int extra_offset_min = 0, bool home = true);  // local tm; false if time invalid
int      u_tz();                 // tz_offset_min(), cached (NVS read at most every 5 s)
void     u_tz_reload();          // drop the cache (call from enter())
void     u_ff(int32_t sec);      // add skew

// ---- IMU (fakeable by `utils.imu x y z`) ----
bool u_accel(float* x, float* y, float* z);
void u_fake_accel(bool on, float x = 0, float y = 0, float z = 1);

// ---- sound (speaker on demand; never with the mic) ----
void u_snd_begin();              // ends mic, begins speaker, moderate volume
void u_beep(float hz, uint32_t ms, int channel = 0);
void u_snd_end();                // stop + end speaker
bool u_snd_on();

// ---- drawing ----
// 25-cell grid (5x5): filled = ink, current = orange, rest outlined. Returns the container.
struct Cells { lv_obj_t* cont = nullptr; lv_obj_t* c[25]; int shown = -1, cur = -2; };
void u_cells_build(Cells& g, lv_obj_t* parent, int x, int y, int w, int cell_h = 10, int gap = 3);
void u_cells_set(Cells& g, int filled, bool live);
// 1px outlined stamp sized for UTF-8 text (counts code points, not bytes).
lv_obj_t* u_stamp(lv_obj_t* parent, int x, int y, const char* txt, lv_color_t c, bool right = false);
int u_chars(const char* s);      // UTF-8 code points
// Big number pair, e.g. "18" at 44px + ":42" at 22px, bottom-aligned like the timer mock.
// u_bigpair_set skips the update when both strings are unchanged (cache reset by u_bigpair_build).
struct BigPair { lv_obj_t* big = nullptr; lv_obj_t* small = nullptr; int x = 4, y = 0; char sb[12] = "", ss[16] = ""; };
void u_bigpair_build(BigPair& b, lv_obj_t* parent, int x, int y);
void u_bigpair_set(BigPair& b, const char* big, const char* small);
// Offset minutes -> "+3", "-5", "+5:30".
const char* u_off_str(int min);

// ---- background (global lv_timer in utils_apps.cpp) ----
void utils_steps_fifo(bool on);  // standby step counting from the IMU FIFO
void utils_imu_low(bool on);     // the same plus the matching sample timer
void utils_alarm_poll();         // 1 Hz: alarm / timer / pomodoro end; pushes the app (not over a modal)
void utils_steps_sample();       // 25 Hz step detector (background)
void utils_steps_save();

// ---- apps ----
extern const App UAPP_CLOCK, UAPP_STOPWATCH, UAPP_TIMER, UAPP_POMO, UAPP_ALARM, UAPP_METRO, UAPP_LEVEL,
    UAPP_INCLINE, UAPP_STEPS, UAPP_DB, UAPP_TUNER, UAPP_TONE, UAPP_VIBE, UAPP_TORCH, UAPP_TALLY, UAPP_MORSE,
    UAPP_SCREEN, UAPP_COIN, UAPP_DICE, UAPP_RANDOM;

// Per-app state printers for `utils.state` (print one "#EVT utils.<x> k=v ..." line).
void st_clock(); void st_stopwatch(); void st_timer(); void st_pomo(); void st_alarm(); void st_metro();
void st_level(); void st_incline(); void st_steps(); void st_db(); void st_tuner(); void st_tone();
void st_vibe(); void st_torch(); void st_tally(); void st_morse(); void st_screen(); void st_coin();
void st_dice(); void st_random();

// Background checks implemented in utils_time.cpp
bool utils_time_bg_due(const App** which);   // true + which app to push when timer/pomo/alarm fires
