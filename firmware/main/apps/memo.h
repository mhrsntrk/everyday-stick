// MEMO module internals shared by memo_apps.cpp, memo_rec.cpp, memo_net.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "memo_adpcm.h"

#define MEMO_DIR "/fs/memo"
#define MEMO_MAX_MS 120000
#define MEMO_MIN_MS 400
#define MEMO_BARS 42

// ---- store ----
struct TakeInfo { int num; uint32_t ms; uint32_t bytes; char created[24]; bool uploaded; };
int  memo_list(TakeInfo* out, int max);        // ascending by take number
bool memo_info(int num, TakeInfo& ti);
int  memo_pending();
void memo_refresh_queue();                     // updates g_memo_queue + status band
bool memo_delete(int num);
void memo_mark_uploaded(int num);
// Path of a take file, held by value (no shared static buffer: several tasks build paths).
struct MemoPath { char s[32]; operator const char*() const { return s; } };
MemoPath memo_path(int num, const char* ext);
int  memo_next_num();                          // number the next take will get
float memo_free_mb();

// ---- recorder ----
enum RecState : uint8_t { RS_OFF, RS_IDLE, RS_REC, RS_SAVING, RS_SAVED, RS_SHORT, RS_FULL, RS_ERROR };
struct RecStatus {
    volatile RecState st;
    volatile uint32_t ms;          // elapsed recorded audio
    volatile int take;             // take number being recorded / last saved
    volatile uint8_t bars[MEMO_BARS];   // ring of peak heights 0..28
    volatile int bar_head;         // index of the newest bar
    volatile uint32_t seq;         // bumps whenever bars change
};
extern RecStatus g_rec;
bool rec_prepare();                // mic on + buffers (UI enter); idempotent
void rec_release();                // stop (saves a running take), mic off when done
bool rec_start(uint32_t max_ms, bool cli);   // max_ms 0 = default cap
void rec_stop(bool discard);
bool rec_busy();                   // recording or saving

// ---- player ----
struct PlayStatus { volatile bool playing; volatile int num; volatile uint32_t pos_ms, len_ms; };
extern PlayStatus g_play;
bool play_start(int num);
void play_stop();

// ---- upload ----
enum SyncState : uint8_t { SY_IDLE, SY_NOURL, SY_CONNECT, SY_SEND, SY_DONE, SY_NOWIFI, SY_FAIL };
struct SyncStatus { volatile SyncState st; volatile int done, total, http, ok, fail; };
extern SyncStatus g_sync;
bool memo_url_set();
void memo_sync_submit();          // queue an upload pass (no-op if one is queued)
bool memo_sync_active();
