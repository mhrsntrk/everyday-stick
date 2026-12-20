// MEMO: take store, push-to-talk recorder (IMA-ADPCM 16 kHz) and player.
#include "memo.h"
#include "sys.h"
#include "app.h"
#include "xmod.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

RecStatus g_rec;
PlayStatus g_play;

// ---------------- store ----------------
MemoPath memo_path(int num, const char* ext) {
    MemoPath p;
    snprintf(p.s, sizeof p.s, MEMO_DIR "/%03d.%s", num, ext);
    return p;
}

static bool exists(const char* p) { struct stat st; return stat(p, &st) == 0; }

bool memo_info(int num, TakeInfo& ti) {
    memset(&ti, 0, sizeof ti);
    ti.num = num;
    FILE* f = fopen(memo_path(num, "wav"), "rb");
    if (!f) return false;
    uint8_t buf[160];
    size_t n = fread(buf, 1, sizeof buf, f);
    fseek(f, 0, SEEK_END);
    ti.bytes = (uint32_t)ftell(f);
    fclose(f);
    WavInfo wi;
    if (memo_wav_parse(buf, n, wi) && wi.rate) {
        ti.ms = (uint32_t)((uint64_t)wi.samples * 1000 / wi.rate);
        strlcpy(ti.created, wi.created, sizeof ti.created);
    }
    ti.uploaded = exists(memo_path(num, "up"));
    return true;
}

int memo_list(TakeInfo* out, int max) {
    DIR* d = opendir(MEMO_DIR);
    if (!d) return 0;
    int nums[128], n = 0;
    struct dirent* e;
    while ((e = readdir(d)) && n < 128) {
        int num; char ext[8];
        if (sscanf(e->d_name, "%d.%7s", &num, ext) == 2 && !strcmp(ext, "wav")) nums[n++] = num;
    }
    closedir(d);
    for (int i = 1; i < n; i++) { int v = nums[i], j = i - 1; while (j >= 0 && nums[j] > v) { nums[j + 1] = nums[j]; j--; } nums[j + 1] = v; }
    int k = 0;
    for (int i = 0; i < n && k < max; i++) if (memo_info(nums[i], out[k])) k++;
    return k;
}

int memo_pending() {
    DIR* d = opendir(MEMO_DIR);
    if (!d) return 0;
    int cnt = 0;
    struct dirent* e;
    while ((e = readdir(d))) {
        int num; char ext[8];
        if (sscanf(e->d_name, "%d.%7s", &num, ext) == 2 && !strcmp(ext, "wav") && !exists(memo_path(num, "up"))) cnt++;
    }
    closedir(d);
    return cnt;
}

static volatile bool s_free_stale = true;
// Called after every save / delete / upload mark (and by FILES after a delete): also drops the
// cached free space so the next memo_free_mb() walks the filesystem once.
void memo_refresh_queue() { g_memo_queue = memo_pending(); g_dirty_status = true; s_free_stale = true; }

bool memo_delete(int num) {
    bool ok = unlink(memo_path(num, "wav")) == 0;
    unlink(memo_path(num, "up"));
    memo_refresh_queue();
    return ok;
}

void memo_mark_uploaded(int num) {
    FILE* f = fopen(memo_path(num, "up"), "wb");
    if (f) { if (time_valid()) fprintf(f, "%lld\n", (long long)time(nullptr)); fclose(f); }
    memo_refresh_queue();
}

int memo_next_num() {
    int n = cfg_get_int("memo_seq", 1);
    if (n < 1 || n > 999) n = 1;
    while (exists(memo_path(n, "wav")) && n < 999) n++;   // never overwrite an existing take
    return n;
}

// fs_used() is a LittleFS block traversal; cache it and refresh only after memo_refresh_queue()
// (take saved / deleted / uploaded, FILES delete, and MEMO REC / SYNC enter).
float memo_free_mb() {
    static float mb = 0;
    if (s_free_stale) {
        s_free_stale = false;
        size_t t = fs_total(), u = fs_used();
        mb = t > u ? (t - u) / 1048576.0f : 0;
    }
    return mb;
}

// ---------------- recorder ----------------
static TaskHandle_t s_rec_task;
static uint8_t* s_adpcm;          // PSRAM, encoded blocks
static int16_t* s_pcm[3];         // capture ring, one ADPCM block each
static int s_max_blocks_buf;      // capacity of s_adpcm
static volatile bool s_quit, s_stop, s_discard, s_cli_owned;
static volatile uint32_t s_req_max_ms;
static uint32_t s_mic_on_ms;

static int bar_height(int peak) {
    if (peak <= 0) return 1;
    float v = sqrtf(peak / 32767.0f);
    int h = 1 + (int)(v * 27.0f + 0.5f);
    return h > 28 ? 28 : h;
}

static void iso_now(char* out, size_t n) {
    out[0] = 0;
    if (!time_valid()) return;
    time_t t = time(nullptr);
    struct tm tm; gmtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static bool save_take(int nblocks, uint32_t samples) {
    int num = memo_next_num();
    char iso[24]; iso_now(iso, sizeof iso);
    uint8_t hdr[128];
    size_t hl = memo_wav_header(hdr, (uint32_t)nblocks * MEMO_BLOCK, samples, iso);
    MemoPath tmp = memo_path(num, "tmp");
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(hdr, 1, hl, f) == hl;
    size_t total = (size_t)nblocks * MEMO_BLOCK;
    for (size_t off = 0; ok && off < total; off += 8192) {
        size_t c = total - off < 8192 ? total - off : 8192;
        ok = fwrite(s_adpcm + off, 1, c, f) == c;
    }
    ok = (fclose(f) == 0) && ok;
    if (!ok) { unlink(tmp); return false; }
    if (rename(tmp, memo_path(num, "wav")) != 0) { unlink(tmp); return false; }
    cfg_set_int("memo_seq", num + 1);
    g_rec.take = num;
    printf("#EVT memo saved %03d ms=%u bytes=%u\n", num, (unsigned)(samples * 1000ULL / MEMO_RATE), (unsigned)(hl + total));
    return true;
}

static void push_bar(int h) {
    int head = (g_rec.bar_head + 1) % MEMO_BARS;
    g_rec.bars[head] = (uint8_t)h;
    g_rec.bar_head = head;
    g_rec.seq = g_rec.seq + 1;
}

// Idle wait: rec_start / rec_release notify the task; the 1 s timeout is only a safety net.
static void rec_task(void*) {
    while (!s_quit) {
        if (g_rec.st != RS_REC) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); continue; }
        // Space: free filesystem bytes minus a margin, and the PSRAM buffer.
        size_t t = fs_total(), u = fs_used();
        long avail = (long)t - (long)u - 48 * 1024;
        int max_blocks = avail > 0 ? (int)(avail / MEMO_BLOCK) : 0;
        uint32_t cap_ms = s_req_max_ms ? s_req_max_ms : MEMO_MAX_MS;
        if (cap_ms > MEMO_MAX_MS) cap_ms = MEMO_MAX_MS;
        int cap_blocks = (int)((uint64_t)cap_ms * MEMO_RATE / 1000 / MEMO_SPB) + 1;
        if (max_blocks > cap_blocks) max_blocks = cap_blocks;
        if (max_blocks > s_max_blocks_buf) max_blocks = s_max_blocks_buf;
        if (max_blocks < (int)(2 * MEMO_RATE / MEMO_SPB)) {
            g_rec.st = RS_FULL; printf("#EVT memo full\n");
            if (s_cli_owned) s_quit = true;
            continue;
        }

        AdpcmState enc{0, 0};
        int q = 0, done = 0, peak_acc = 0, peak_n = 0;
        bool err = false;
        for (;;) {
            while (done < q - 2) {   // buffers older than the two queued slots are complete
                int16_t* b = s_pcm[done % 3];
                int pk = 0;
                for (int i = 0; i < MEMO_SPB; i++) { int a = b[i] < 0 ? -b[i] : b[i]; if (a > pk) pk = a; }
                adpcm_encode_block(enc, b, s_adpcm + (size_t)done * MEMO_BLOCK);
                done++;
                g_rec.ms = (uint32_t)((uint64_t)done * MEMO_SPB * 1000 / MEMO_RATE);
                if (pk > peak_acc) peak_acc = pk;
                if (++peak_n >= 3) { push_bar(bar_height(peak_acc)); peak_acc = 0; peak_n = 0; }
            }
            if (s_stop || q >= max_blocks) break;
            if (!M5.Mic.record(s_pcm[q % 3], MEMO_SPB, MEMO_RATE)) { err = true; break; }
            q++;
        }
        // drain the two in-flight buffers
        uint32_t t0 = now_ms();
        while (M5.Mic.isRecording() && now_ms() - t0 < 500) vTaskDelay(pdMS_TO_TICKS(5));
        while (done < q) {
            adpcm_encode_block(enc, s_pcm[done % 3], s_adpcm + (size_t)done * MEMO_BLOCK);
            done++;
        }
        uint32_t samples = (uint32_t)done * MEMO_SPB;
        g_rec.ms = (uint32_t)((uint64_t)samples * 1000 / MEMO_RATE);
        if (err && done == 0) { g_rec.st = RS_ERROR; printf("#EVT memo error mic\n"); }
        else if (s_discard || g_rec.ms < MEMO_MIN_MS) { g_rec.st = RS_SHORT; printf("#EVT memo discarded ms=%u\n", (unsigned)g_rec.ms); }
        else {
            g_rec.st = RS_SAVING;
            bool ok = save_take(done, samples);
            memo_refresh_queue();
            g_rec.st = ok ? RS_SAVED : RS_ERROR;
            if (!ok) printf("#EVT memo error write\n");
            if (ok && memo_url_set() && cfg_num("memo_auto", 1)) memo_sync_submit();
        }
        if (s_cli_owned) s_quit = true;   // CLI recording: release everything after one take
    }
    M5.Mic.end();
    for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
    heap_caps_free(s_adpcm); s_adpcm = nullptr;
    g_rec.st = RS_OFF;
    s_rec_task = nullptr;
    vTaskDelete(nullptr);
}

bool rec_prepare() {
    if (s_rec_task) {
        if (s_quit) return false;   // still saving/shutting down from a previous screen; retry from tick
        s_cli_owned = false;
        return true;
    }
    if (g_play.playing) play_stop();
    // Max take: 120 s of ADPCM blocks.
    s_max_blocks_buf = (int)((uint64_t)MEMO_MAX_MS * MEMO_RATE / 1000 / MEMO_SPB) + 2;
    s_adpcm = (uint8_t*)heap_caps_malloc((size_t)s_max_blocks_buf * MEMO_BLOCK, MALLOC_CAP_SPIRAM);
    for (int i = 0; i < 3; i++) s_pcm[i] = (int16_t*)heap_caps_malloc(MEMO_SPB * 2, MALLOC_CAP_8BIT);
    if (!s_adpcm || !s_pcm[0] || !s_pcm[1] || !s_pcm[2]) {
        heap_caps_free(s_adpcm); s_adpcm = nullptr;
        for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
        g_rec.st = RS_ERROR;
        return false;
    }
    M5.Speaker.end();
    if (!M5.Mic.begin()) {
        heap_caps_free(s_adpcm); s_adpcm = nullptr;
        for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
        g_rec.st = RS_ERROR;
        return false;
    }
    s_mic_on_ms = now_ms();
    s_quit = false; s_stop = false; s_discard = false; s_cli_owned = false;
    g_rec.st = RS_IDLE;
    g_rec.ms = 0;
    memset((void*)g_rec.bars, 1, sizeof g_rec.bars);
    g_rec.seq = g_rec.seq + 1;
    xTaskCreatePinnedToCore(rec_task, "memo_rec", 6144, nullptr, 6, &s_rec_task, 1);
    return true;
}

static void rec_wake() { TaskHandle_t t = s_rec_task; if (t) xTaskNotifyGive(t); }

void rec_release() {
    if (!s_rec_task) return;
    if (g_rec.st == RS_REC) { s_discard = false; s_stop = true; }
    s_quit = true;   // the task saves any running take first, then frees the mic and buffers
    rec_wake();
}

bool rec_start(uint32_t max_ms, bool cli) {
    if (cli && !s_rec_task) {
        if (!rec_prepare()) return false;
        s_cli_owned = true;
    }
    if (!s_rec_task || s_quit || g_rec.st == RS_REC || g_rec.st == RS_SAVING) return false;
    if (cli) {   // the ES8311 returns zeros for ~1 s after power-up
        while (now_ms() - s_mic_on_ms < 1000) vTaskDelay(pdMS_TO_TICKS(20));
    }
    s_req_max_ms = max_ms;
    s_stop = false; s_discard = false;
    g_rec.ms = 0;
    g_rec.take = memo_next_num();
    g_rec.st = RS_REC;
    rec_wake();
    return true;
}

void rec_stop(bool discard) {
    if (g_rec.st != RS_REC) return;
    s_discard = discard;
    s_stop = true;
}

bool rec_busy() { return g_rec.st == RS_REC || g_rec.st == RS_SAVING; }

// ---------------- player ----------------
static TaskHandle_t s_play_task;
static volatile bool s_play_stop;

static void play_task(void* arg) {
    int num = (int)(intptr_t)arg;
    FILE* f = fopen(memo_path(num, "wav"), "rb");
    uint8_t* blk = (uint8_t*)malloc(MEMO_BLOCK);
    int16_t* pcm[3] = {(int16_t*)malloc(MEMO_SPB * 2), (int16_t*)malloc(MEMO_SPB * 2), (int16_t*)malloc(MEMO_SPB * 2)};
    WavInfo wi;
    uint8_t hdr[160];
    bool ok = f && blk && pcm[0] && pcm[1] && pcm[2];
    // The recorder powers the codec down when it exits; wait for that before taking the speaker.
    uint32_t w0 = now_ms();
    while (s_rec_task && !s_play_stop && now_ms() - w0 < 15000) vTaskDelay(pdMS_TO_TICKS(20));
    if (s_rec_task) ok = false;
    if (ok) { size_t n = fread(hdr, 1, sizeof hdr, f); ok = memo_wav_parse(hdr, n, wi) && wi.format == 0x11 && wi.block_align == MEMO_BLOCK; }
    if (ok) {
        g_play.len_ms = (uint32_t)((uint64_t)wi.samples * 1000 / MEMO_RATE);
        fseek(f, wi.data_off, SEEK_SET);
        M5.Mic.end();
        M5.Speaker.begin();
        M5.Speaker.setVolume((uint8_t)cfg_num("memo_vol", 200));
        uint32_t left = wi.samples, played = 0;
        int k = 0;
        while (!s_play_stop && left > 0 && fread(blk, 1, MEMO_BLOCK, f) == MEMO_BLOCK) {
            adpcm_decode_block(blk, pcm[k % 3]);
            uint32_t n = left < MEMO_SPB ? left : MEMO_SPB;
            M5.Speaker.playRaw(pcm[k % 3], n, MEMO_RATE, false, 1, 0, false);   // waits for a free slot
            k++; left -= n; played += n;
            g_play.pos_ms = (uint32_t)((uint64_t)played * 1000 / MEMO_RATE);
        }
        if (s_play_stop) M5.Speaker.stop(0);
        uint32_t t0 = now_ms();
        while (M5.Speaker.isPlaying(0) && now_ms() - t0 < 1000) vTaskDelay(pdMS_TO_TICKS(10));
        M5.Speaker.end();
    }
    if (f) fclose(f);
    free(blk); for (auto p : pcm) free(p);
    printf("#EVT memo play end %03d\n", num);
    g_play.playing = false;
    s_play_task = nullptr;
    vTaskDelete(nullptr);
}

bool play_start(int num) {
    if (s_play_task || rec_busy()) return false;
    if (s_rec_task) rec_release();
    s_play_stop = false;
    g_play.num = num; g_play.pos_ms = 0; g_play.len_ms = 0;
    g_play.playing = true;
    if (xTaskCreatePinnedToCore(play_task, "memo_play", 4096, (void*)(intptr_t)num, 6, &s_play_task, 1) != pdPASS) {
        g_play.playing = false;
        return false;
    }
    return true;
}

void play_stop() {
    if (!s_play_task) return;
    s_play_stop = true;
    uint32_t t0 = now_ms();
    while (s_play_task && now_ms() - t0 < 1500) vTaskDelay(pdMS_TO_TICKS(10));
}
