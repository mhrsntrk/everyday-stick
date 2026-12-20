// IR hardware layer (RMT TX on G46, RX on G42), capture store, rooms, code files, brand tables.
#pragma once
#include "ir_proto.h"

// True while the IR receiver is armed. The core should skip PMIC reads (status band power_info,
// power_loop, M5.update's PM1 power-key poll) while this is set: they put false pulses on G42.
extern volatile bool g_ir_capture;

// ---------------- TX ----------------
void ir_tx_hold(bool hold);              // keep the TX channel allocated while an app is open
bool ir_send_frame(const IrFrame& f);    // waits for the previous frame, then starts this one
bool ir_send_code(const IrCode& c);
void ir_tx_flush();                      // wait until the current frame is out

// ---------------- RX ----------------
enum { IR_OWN_APP = 1, IR_OWN_CLI = 2 };
bool ir_rx_start(int owner);             // M5.Speaker.end() first; returns false if RMT setup failed
void ir_rx_stop(int owner);
bool ir_rx_active();
void ir_rx_cli_for(uint32_t ms, bool raw);   // CLI: print #EVT IR lines for ms, then stop

struct IrCapture {
    uint32_t seq = 0;       // 0 = nothing captured yet
    uint32_t t_ms = 0;      // now_ms() when it arrived
    uint16_t n = 0;
    bool ok = false;        // decoded to a known protocol
    IrDecoded dec;
    int32_t d[IR_MAX_DUR];
};
uint32_t ir_rx_seq();                    // sequence number of the newest capture
bool ir_rx_copy(IrCapture& out);         // copy the newest capture (false if none)
IrCapture* ir_capture_alloc();           // PSRAM-backed scratch capture for apps (never freed)
const char* ir_dec_text(const IrDecoded& d, int n);   // one-line summary for #EVT

// ---------------- rooms ----------------
#define IR_MAX_ROOMS 8
#define IR_ROOM_LEN 13       // 12 chars + NUL
int  ir_rooms(char names[][IR_ROOM_LEN]);
int  ir_room_active();
void ir_room_set_active(int i);
const char* ir_room_name();              // active room name
bool ir_room_add(const char* name);      // sanitised; false if full or duplicate
bool ir_room_remove(int i);
void ir_room_sanitize(const char* in, char* out);   // uppercase, A-Z 0-9 space - +, max 12
int  ir_room_cfg(const char* kind, int def);        // per-room int setting ("tv", "pj", "ac")
void ir_room_cfg_set(const char* kind, int v);

// ---------------- saved codes (/fs/ir/<room>/<name>.ir) ----------------
#define IR_NAME_LEN 16
int  ir_code_list(char names[][IR_NAME_LEN], int max);   // active room, sorted
bool ir_code_save(const char* name, const IrCode& c, const int32_t* raw, int n, int khz);
bool ir_code_load(const char* name, IrFrame& f, IrCode* c);   // c->proto == IRP_RAW for raw files
bool ir_code_remove(const char* name);
const char* ir_code_proto(const char* name);          // short proto label for list values
extern const char* const IR_PRESET_NAMES[];
extern const int IR_PRESET_COUNT;

// ---------------- brand tables ----------------
enum TvKey { TK_POWER, TK_MUTE, TK_VOLUP, TK_CHUP, TK_INPUT, TK_VOLDN, TK_CHDN, TK_MENU, TK_OK, TK_COUNT };
enum PjKey { PK_POWER, PK_OFF, PK_INPUT, PK_BLANK, PK_FREEZE, PK_COUNT };
struct KeyCode { uint8_t proto; uint16_t addr; uint16_t cmd; };   // proto IRP_RAW = no code
struct Brand { const char* name; const char* sh; const KeyCode* keys; };
extern const char* const TV_KEY_NAMES[TK_COUNT];
extern const char* const PJ_KEY_NAMES[PK_COUNT];
int ir_tv_count();
const Brand& ir_tv(int i);
int ir_pj_count();
const Brand& ir_pj(int i);
int ir_tv_key(const char* name);         // "POWER", "VOL+", ... -> TvKey or -1
int ir_pj_key(const char* name);
bool ir_key_code(const KeyCode& k, IrCode& out);

// ---------------- macros (/fs/ir/macros.txt, "NAME: step; step; ...") ----------------
#define IR_MAX_MACROS 16
#define IR_MACRO_LEN 200
int  ir_macro_list(char names[][IR_NAME_LEN], char bodies[][IR_MACRO_LEN], int max);
bool ir_macro_add(const char* name, const char* body);   // replaces a macro with the same name
bool ir_macro_remove(const char* name);
// Parse one step ("tv VOL- x3", "wait 3000", "code POWER", "pj BLANK"). Returns false on syntax error.
struct MacroStep { char kind; char arg[IR_NAME_LEN]; int count; int wait_ms; };  // kind: t p c w
bool ir_macro_parse_step(const char* s, MacroStep& out);
int  ir_macro_steps(const char* body, MacroStep* out, int max);
bool ir_macro_send(const MacroStep& s, char* err, int errlen);   // sends one repetition of t/p/c
