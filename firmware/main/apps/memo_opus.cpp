// Opus encoder wrapper and a minimal Ogg Opus writer/reader (RFC 3533 pages, RFC 7845 mapping).
#include "memo_opus.h"
#include <string.h>
#include <initializer_list>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "encoder/impl/esp_opus_enc.h"

static const uint16_t PRE_SKIP = 312;   // encoder lookahead at 48 kHz (104 samples at 16 kHz)

// ---------------- encoder ----------------
// Packet store: [u16 length][payload] repeated, in PSRAM.
static void* s_enc;
static uint8_t* s_store;
static size_t s_cap, s_used;
static int16_t s_acc[MEMO_FRAME];
static int s_acc_n;
static uint32_t s_samples, s_frames, s_enc_us;
static uint8_t s_out[1500];

bool opus_rec_open(uint32_t max_ms) {
    if (s_enc) return true;
    // 2.5x the nominal bitrate plus the length words: VBR speech rarely exceeds 1.3x.
    s_cap = (size_t)max_ms * MEMO_BITRATE / 8000 * 5 / 2 + (max_ms / 20 + 8) * 2;
    s_store = (uint8_t*)heap_caps_malloc(s_cap, MALLOC_CAP_SPIRAM);
    if (!s_store) return false;
    esp_opus_enc_config_t c = ESP_OPUS_ENC_CONFIG_DEFAULT();
    c.sample_rate = MEMO_RATE;
    c.channel = 1;
    c.bits_per_sample = 16;
    c.bitrate = MEMO_BITRATE;
    c.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    c.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    c.complexity = 5;
    c.enable_fec = false;
    c.enable_dtx = false;
    c.enable_vbr = true;
    if (esp_opus_enc_open(&c, sizeof c, &s_enc) != ESP_AUDIO_ERR_OK || !s_enc) {
        s_enc = nullptr;
        heap_caps_free(s_store); s_store = nullptr;
        return false;
    }
    opus_rec_reset();
    return true;
}

void opus_rec_close() {
    if (s_enc) { esp_opus_enc_close(s_enc); s_enc = nullptr; }
    heap_caps_free(s_store); s_store = nullptr; s_cap = 0;
}

void opus_rec_reset() {
    if (s_enc) esp_opus_enc_reset(s_enc);
    s_used = 0; s_acc_n = 0; s_samples = 0; s_frames = 0; s_enc_us = 0;
}

static bool encode_frame(const int16_t* pcm) {
    esp_audio_enc_in_frame_t in = {(uint8_t*)pcm, MEMO_FRAME * 2};
    esp_audio_enc_out_frame_t out = {};
    out.buffer = s_out;
    out.len = sizeof s_out;
    int64_t t0 = esp_timer_get_time();
    if (esp_opus_enc_process(s_enc, &in, &out) != ESP_AUDIO_ERR_OK) return false;
    s_enc_us += (uint32_t)(esp_timer_get_time() - t0);
    uint32_t n = out.encoded_bytes;
    if (s_used + 2 + n > s_cap) return false;
    s_store[s_used] = n & 0xFF; s_store[s_used + 1] = n >> 8;
    memcpy(s_store + s_used + 2, s_out, n);
    s_used += 2 + n;
    s_frames++;
    return true;
}

bool opus_rec_feed(const int16_t* pcm, int n) {
    if (!s_enc) return false;
    s_samples += n;
    while (n > 0) {
        int take = MEMO_FRAME - s_acc_n;
        if (take > n) take = n;
        memcpy(s_acc + s_acc_n, pcm, take * 2);
        s_acc_n += take; pcm += take; n -= take;
        if (s_acc_n == MEMO_FRAME) {
            s_acc_n = 0;
            if (!encode_frame(s_acc)) return false;
        }
    }
    return true;
}

bool opus_rec_flush() {
    if (!s_enc || !s_acc_n) return true;
    memset(s_acc + s_acc_n, 0, (MEMO_FRAME - s_acc_n) * 2);
    s_acc_n = 0;
    return encode_frame(s_acc);
}

uint32_t opus_rec_samples() { return s_samples; }
size_t opus_rec_bytes() { return s_used - s_frames * 2 + s_frames + 200; }
uint32_t opus_rec_enc_us() { return s_enc_us; }

// ---------------- Ogg writer ----------------
static uint32_t s_crc[256];
static void crc_init() {
    if (s_crc[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t r = i << 24;
        for (int j = 0; j < 8; j++) r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
        s_crc[i] = r;
    }
}
static uint32_t crc_upd(uint32_t c, const uint8_t* p, size_t n) {
    while (n--) c = (c << 8) ^ s_crc[((c >> 24) ^ *p++) & 0xFF];
    return c;
}
static void le32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// One page holding whole packets only. lens/datas describe up to 255 lacing values.
static bool write_page(FILE* f, uint8_t flags, uint64_t granule, uint32_t seq,
                       const uint8_t* const* data, const uint16_t* lens, int npk) {
    static const uint32_t SERIAL = 0x45535443;   // "ESTC"
    uint8_t h[27 + 255];
    int ns = 0;
    for (int i = 0; i < npk; i++) {
        int l = lens[i];
        while (l >= 255) { h[27 + ns++] = 255; l -= 255; }
        h[27 + ns++] = (uint8_t)l;
    }
    memcpy(h, "OggS", 4);
    h[4] = 0; h[5] = flags;
    for (int i = 0; i < 8; i++) h[6 + i] = (uint8_t)(granule >> (8 * i));
    le32(h + 14, SERIAL); le32(h + 18, seq); le32(h + 22, 0);
    h[26] = (uint8_t)ns;
    uint32_t c = crc_upd(0, h, 27 + ns);
    for (int i = 0; i < npk; i++) c = crc_upd(c, data[i], lens[i]);
    le32(h + 22, c);
    if (fwrite(h, 1, 27 + ns, f) != (size_t)(27 + ns)) return false;
    for (int i = 0; i < npk; i++) if (fwrite(data[i], 1, lens[i], f) != lens[i]) return false;
    return true;
}

bool opus_rec_write(const char* path, const char* created_iso) {
    crc_init();
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    uint32_t ms = (uint32_t)((uint64_t)s_samples * 1000 / MEMO_RATE);
    uint8_t head[19];
    memcpy(head, "OpusHead", 8);
    head[8] = 1; head[9] = 1;
    head[10] = PRE_SKIP & 0xFF; head[11] = PRE_SKIP >> 8;
    le32(head + 12, MEMO_RATE);
    head[16] = 0; head[17] = 0; head[18] = 0;
    uint8_t tags[160];
    static const char VENDOR[] = "everyday-stick";
    char c1[48], c2[40];
    snprintf(c1, sizeof c1, "DATE=%s", created_iso && created_iso[0] ? created_iso : "");
    snprintf(c2, sizeof c2, "DURATION_MS=%u", (unsigned)ms);
    size_t tl = 0;
    memcpy(tags, "OpusTags", 8); tl = 8;
    le32(tags + tl, sizeof VENDOR - 1); tl += 4;
    memcpy(tags + tl, VENDOR, sizeof VENDOR - 1); tl += sizeof VENDOR - 1;
    le32(tags + tl, 2); tl += 4;
    for (const char* cm : {c1, c2}) { size_t l = strlen(cm); le32(tags + tl, l); tl += 4; memcpy(tags + tl, cm, l); tl += l; }

    const uint8_t* d[1]; uint16_t l[1];
    d[0] = head; l[0] = sizeof head;
    bool ok = write_page(f, 0x02, 0, 0, d, l, 1);
    d[0] = tags; l[0] = (uint16_t)tl;
    ok = ok && write_page(f, 0x00, 0, 1, d, l, 1);

    // Audio pages of up to 50 packets (1 s), each packet needing at most a few lacing values.
    static const uint8_t* pd[50];
    static uint16_t pl[50];
    uint32_t seq = 2, frames = 0;
    size_t off = 0;
    uint64_t end_granule = PRE_SKIP + (uint64_t)s_samples * 3;
    while (ok && off < s_used) {
        int n = 0, lacing = 0;
        while (off < s_used && n < 50) {
            uint16_t len = s_store[off] | (s_store[off + 1] << 8);
            int lv = len / 255 + 1;
            if (lacing + lv > 255) break;
            pd[n] = s_store + off + 2; pl[n] = len; n++;
            lacing += lv; off += 2 + len; frames++;
        }
        bool last = off >= s_used;
        uint64_t g = last ? end_granule : PRE_SKIP + (uint64_t)frames * 960;
        ok = write_page(f, last ? 0x04 : 0x00, g, seq++, pd, pl, n);
    }
    ok = (fclose(f) == 0) && ok;
    return ok;
}

// ---------------- file info ----------------
bool opus_file_info(FILE* f, uint32_t& ms, char* created, size_t cap) {
    ms = 0;
    if (cap) created[0] = 0;
    uint8_t b[256];
    fseek(f, 0, SEEK_SET);
    size_t n = fread(b, 1, sizeof b, f);
    if (n < 64 || memcmp(b, "OggS", 4) || memcmp(b + 28, "OpusHead", 8)) return false;
    for (size_t i = 0; i + 8 < n; i++) {
        if (memcmp(b + i, "OpusTags", 8)) continue;
        size_t p = i + 8;
        if (p + 4 > n) return true;
        uint32_t vl = b[p] | b[p + 1] << 8 | b[p + 2] << 16 | (uint32_t)b[p + 3] << 24;
        p += 4 + vl;
        if (p + 4 > n) return true;
        uint32_t cnt = b[p] | b[p + 1] << 8;
        p += 4;
        for (uint32_t k = 0; k < cnt && p + 4 <= n; k++) {
            uint32_t cl = b[p] | b[p + 1] << 8;
            p += 4;
            if (p + cl > n) break;
            const char* s = (const char*)b + p;
            if (cl > 5 && !strncmp(s, "DATE=", 5)) { size_t m = cl - 5 < cap - 1 ? cl - 5 : cap - 1; memcpy(created, s + 5, m); created[m] = 0; }
            else if (cl > 12 && !strncmp(s, "DURATION_MS=", 12)) ms = (uint32_t)strtoul(s + 12, nullptr, 10);
            p += cl;
        }
        return true;
    }
    return true;
}

// ---------------- Ogg reader ----------------
void ogg_reader_init(OggReader& r, FILE* f) {
    r.f = f; r.nseg = 0; r.iseg = 0; r.packets_seen = 0;
    fseek(f, 0, SEEK_SET);
}

static bool next_page(OggReader& r) {
    uint8_t h[27];
    if (fread(h, 1, 27, r.f) != 27) return false;
    if (memcmp(h, "OggS", 4)) return false;
    r.nseg = h[26];
    r.iseg = 0;
    return fread(r.seg, 1, r.nseg, r.f) == (size_t)r.nseg;
}

int ogg_next_packet(OggReader& r, uint8_t* buf, int cap) {
    for (;;) {
        int len = 0;
        bool done = false;
        while (!done) {
            if (r.iseg >= r.nseg) {
                if (!next_page(r)) return len ? -1 : 0;
            }
            int s = r.seg[r.iseg++];
            if (len + s > cap) return -1;
            if (s && fread(buf + len, 1, s, r.f) != (size_t)s) return -1;
            len += s;
            if (s < 255) done = true;
        }
        if (++r.packets_seen <= 2) continue;   // OpusHead, OpusTags
        return len;
    }
}
