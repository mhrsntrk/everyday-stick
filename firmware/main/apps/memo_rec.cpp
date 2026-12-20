// MEMO: take store, push-to-talk recorder (Opus 16 kHz in Ogg) and player.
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
#include "decoder/impl/esp_opus_dec.h"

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
    FILE* f = fopen(memo_path(num, "opus"), "rb");
    if (!f) return false;
    opus_file_info(f, ti.ms, ti.created, sizeof ti.created);
    fseek(f, 0, SEEK_END);
    ti.bytes = (uint32_t)ftell(f);
    fclose(f);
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
        if (sscanf(e->d_name, "%d.%7s", &num, ext) == 2 && !strcmp(ext, "opus")) nums[n++] = num;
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
        if (sscanf(e->d_name, "%d.%7s", &num, ext) == 2 && !strcmp(ext, "opus") && !exists(memo_path(num, "up"))) cnt++;
    }
    closedir(d);
    return cnt;
}

static volatile bool s_free_stale = true;
// Called after every save / delete / upload mark (and by FILES after a delete): also drops the
// cached free space so the next memo_free_mb() walks the filesystem once.
void memo_refresh_queue() { g_memo_queue = memo_pending(); g_dirty_status = true; s_free_stale = true; }

bool memo_delete(int num) {
    if (g_play.playing && g_play.num == num) play_stop();   // LittleFS refuses to unlink an open file
    bool ok = unlink(memo_path(num, "opus")) == 0;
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
    while (exists(memo_path(n, "opus")) && n < 999) n++;   // never overwrite an existing take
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
// Capture ring of three 64 ms buffers (DMA keeps two in flight); the Opus encoder takes 20 ms frames.
#define CAP_SAMPLES 1024
static int16_t* s_pcm[3];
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

static bool save_take(uint32_t samples) {
    int num = memo_next_num();
    char iso[24]; iso_now(iso, sizeof iso);
    MemoPath tmp = memo_path(num, "tmp");
    if (!opus_rec_write(tmp, iso)) { unlink(tmp); return false; }
    if (rename(tmp, memo_path(num, "opus")) != 0) { unlink(tmp); return false; }
    cfg_set_int("memo_seq", num + 1);
    g_rec.take = num;
    struct stat st; long bytes = stat(memo_path(num, "opus"), &st) == 0 ? (long)st.st_size : -1;
    uint32_t ms = (uint32_t)(samples * 1000ULL / MEMO_RATE);
    printf("#EVT memo saved %03d ms=%u bytes=%ld enc_load=%u%%\n", num, (unsigned)ms, bytes,
           ms ? (unsigned)(opus_rec_enc_us() / 10 / ms) : 0);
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
        uint32_t room_ms = avail > 0 ? (uint32_t)((uint64_t)avail * 1000 / MEMO_BYTES_PER_S) : 0;
        uint32_t cap_ms = s_req_max_ms ? s_req_max_ms : MEMO_MAX_MS;
        if (cap_ms > MEMO_MAX_MS) cap_ms = MEMO_MAX_MS;
        if (cap_ms > room_ms) cap_ms = room_ms;
        int max_blocks = (int)((uint64_t)cap_ms * MEMO_RATE / 1000 / CAP_SAMPLES) + 1;
        if (cap_ms < 2000) {
            g_rec.st = RS_FULL; printf("#EVT memo full\n");
            if (s_cli_owned) s_quit = true;
            continue;
        }

        opus_rec_reset();
        int q = 0, done = 0, peak_acc = 0, peak_n = 0;
        bool err = false, full = false;
        for (;;) {
            while (done < q - 2) {   // buffers older than the two queued slots are complete
                int16_t* b = s_pcm[done % 3];
                int pk = 0;
                for (int i = 0; i < CAP_SAMPLES; i++) { int a = b[i] < 0 ? -b[i] : b[i]; if (a > pk) pk = a; }
                if (!opus_rec_feed(b, CAP_SAMPLES)) full = true;
                done++;
                g_rec.ms = (uint32_t)((uint64_t)done * CAP_SAMPLES * 1000 / MEMO_RATE);
                if (pk > peak_acc) peak_acc = pk;
                if (++peak_n >= 3) { push_bar(bar_height(peak_acc)); peak_acc = 0; peak_n = 0; }
            }
            if (s_stop || full || q >= max_blocks) break;
            if (!M5.Mic.record(s_pcm[q % 3], CAP_SAMPLES, MEMO_RATE)) { err = true; break; }
            q++;
        }
        // drain the two in-flight buffers
        uint32_t t0 = now_ms();
        while (M5.Mic.isRecording() && now_ms() - t0 < 500) vTaskDelay(pdMS_TO_TICKS(5));
        while (done < q && !full) {
            if (!opus_rec_feed(s_pcm[done % 3], CAP_SAMPLES)) full = true;
            done++;
        }
        opus_rec_flush();
        uint32_t samples = opus_rec_samples();
        g_rec.ms = (uint32_t)((uint64_t)samples * 1000 / MEMO_RATE);
        if (err && done == 0) { g_rec.st = RS_ERROR; printf("#EVT memo error mic\n"); }
        else if (s_discard || g_rec.ms < MEMO_MIN_MS) { g_rec.st = RS_SHORT; printf("#EVT memo discarded ms=%u\n", (unsigned)g_rec.ms); }
        else {
            g_rec.st = RS_SAVING;
            bool ok = save_take(samples);
            memo_refresh_queue();
            g_rec.st = ok ? RS_SAVED : RS_ERROR;
            if (!ok) printf("#EVT memo error write\n");
            if (ok && memo_url_set() && cfg_num("memo_auto", 1)) memo_sync_submit();
        }
        if (s_cli_owned) s_quit = true;   // CLI recording: release everything after one take
    }
    M5.Mic.end();
    for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
    opus_rec_close();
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
    bool enc_ok = opus_rec_open(MEMO_MAX_MS);
    for (int i = 0; i < 3; i++) s_pcm[i] = (int16_t*)heap_caps_malloc(CAP_SAMPLES * 2, MALLOC_CAP_8BIT);
    if (!enc_ok || !s_pcm[0] || !s_pcm[1] || !s_pcm[2]) {
        opus_rec_close();
        for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
        g_rec.st = RS_ERROR;
        return false;
    }
    M5.Speaker.end();
    if (!M5.Mic.begin()) {
        opus_rec_close();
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
    // The Opus encoder needs a deep stack (its analysis runs on it); internal RAM because the task also
    // writes the take to flash. Freed when the recorder screen closes.
    if (xTaskCreatePinnedToCore(rec_task, "memo_rec", 32 * 1024, nullptr, 6, &s_rec_task, 1) != pdPASS) {
        M5.Mic.end();
        opus_rec_close();
        for (int i = 0; i < 3; i++) { heap_caps_free(s_pcm[i]); s_pcm[i] = nullptr; }
        g_rec.st = RS_ERROR;
        return false;
    }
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
    FILE* f = fopen(memo_path(num, "opus"), "rb");
    // 3 x 60 ms output buffers (three decoded frames each) keep the speaker queue fed.
    static const int PF = 3;
    uint8_t* pkt = (uint8_t*)malloc(1500);
    int16_t* pcm[3] = {(int16_t*)malloc(MEMO_FRAME * PF * 2), (int16_t*)malloc(MEMO_FRAME * PF * 2), (int16_t*)malloc(MEMO_FRAME * PF * 2)};
    void* dec = nullptr;
    bool ok = f && pkt && pcm[0] && pcm[1] && pcm[2];
    uint32_t w0 = now_ms();   // the recorder powers the codec down when it exits; wait for that first
    while (s_rec_task && !s_play_stop && now_ms() - w0 < 15000) vTaskDelay(pdMS_TO_TICKS(20));
    if (s_rec_task) ok = false;
    char created[24];
    uint32_t len_ms = 0;
    if (ok) ok = opus_file_info(f, len_ms, created, sizeof created);
    if (ok) {
        esp_opus_dec_cfg_t dc = ESP_OPUS_DEC_CONFIG_DEFAULT();
        dc.sample_rate = MEMO_RATE; dc.channel = 1;
        dc.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS;
        dc.self_delimited = false; dc.enable_plc = false;
        ok = esp_opus_dec_open(&dc, sizeof dc, &dec) == ESP_AUDIO_ERR_OK && dec;
    }
    if (ok) {
        g_play.len_ms = len_ms;
        OggReader rd; ogg_reader_init(rd, f);
        M5.Mic.end();
        M5.Speaker.begin();
        M5.Speaker.setVolume((uint8_t)cfg_num("memo_vol", 200));
        uint32_t total = (uint32_t)((uint64_t)len_ms * MEMO_RATE / 1000), played = 0;
        int skip = 104;   // encoder pre-skip at 16 kHz
        int k = 0, fill = 0, n;
        while (!s_play_stop && played < total && (n = ogg_next_packet(rd, pkt, 1500)) > 0) {
            esp_audio_dec_in_raw_t in = {}; in.buffer = pkt; in.len = (uint32_t)n;
            esp_audio_dec_out_frame_t out = {};
            out.buffer = (uint8_t*)(pcm[k % 3] + fill); out.len = MEMO_FRAME * 2;
            esp_audio_dec_info_t info = {};
            if (esp_opus_dec_decode(dec, &in, &out, &info) != ESP_AUDIO_ERR_OK) break;
            int got = (int)(out.decoded_size / 2);
            if (skip) { int s = skip < got ? skip : got; memmove(pcm[k % 3] + fill, pcm[k % 3] + fill + s, (got - s) * 2); got -= s; skip -= s; }
            fill += got;
            if (fill > MEMO_FRAME * (PF - 1)) {
                uint32_t m = played + fill > total ? total - played : (uint32_t)fill;
                M5.Speaker.playRaw(pcm[k % 3], m, MEMO_RATE, false, 1, 0, false);   // waits for a free slot
                played += m; k++; fill = 0;
                g_play.pos_ms = (uint32_t)((uint64_t)played * 1000 / MEMO_RATE);
            }
        }
        if (!s_play_stop && fill && played < total) {
            uint32_t m = played + fill > total ? total - played : (uint32_t)fill;
            M5.Speaker.playRaw(pcm[k % 3], m, MEMO_RATE, false, 1, 0, false);
        }
        if (s_play_stop) M5.Speaker.stop(0);
        uint32_t t0 = now_ms();
        while (M5.Speaker.isPlaying(0) && now_ms() - t0 < 1000) vTaskDelay(pdMS_TO_TICKS(10));
        M5.Speaker.end();
    }
    if (dec) esp_opus_dec_close(dec);
    if (f) fclose(f);
    free(pkt); for (auto q : pcm) free(q);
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
    if (xTaskCreatePinnedToCore(play_task, "memo_play", 16 * 1024, (void*)(intptr_t)num, 6, &s_play_task, 1) != pdPASS) {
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
