#include "memo_adpcm.h"
#include <string.h>

static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767};
static const int8_t IDX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static inline int clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static inline uint8_t enc1(AdpcmState& st, int sample) {
    int step = STEP[st.index];
    int diff = sample - st.pred;
    uint8_t nib = 0;
    if (diff < 0) { nib = 8; diff = -diff; }
    int vp = step >> 3;
    if (diff >= step) { nib |= 4; diff -= step; vp += step; }
    step >>= 1;
    if (diff >= step) { nib |= 2; diff -= step; vp += step; }
    step >>= 1;
    if (diff >= step) { nib |= 1; vp += step; }
    st.pred = clamp16((nib & 8) ? st.pred - vp : st.pred + vp);
    st.index += IDX[nib & 7];
    if (st.index < 0) st.index = 0;
    if (st.index > 88) st.index = 88;
    return nib;
}
static inline int dec1(AdpcmState& st, uint8_t nib) {
    int step = STEP[st.index];
    int vp = step >> 3;
    if (nib & 4) vp += step;
    if (nib & 2) vp += step >> 1;
    if (nib & 1) vp += step >> 2;
    st.pred = clamp16((nib & 8) ? st.pred - vp : st.pred + vp);
    st.index += IDX[nib & 7];
    if (st.index < 0) st.index = 0;
    if (st.index > 88) st.index = 88;
    return st.pred;
}

void adpcm_encode_block(AdpcmState& st, const int16_t* pcm, uint8_t* b) {
    st.pred = pcm[0];
    b[0] = (uint8_t)(pcm[0] & 0xFF);
    b[1] = (uint8_t)((pcm[0] >> 8) & 0xFF);
    b[2] = (uint8_t)st.index;
    b[3] = 0;
    for (int i = 0; i < (MEMO_BLOCK - 4); i++) {
        uint8_t lo = enc1(st, pcm[1 + i * 2]);
        uint8_t hi = enc1(st, pcm[2 + i * 2]);
        b[4 + i] = (uint8_t)(lo | (hi << 4));
    }
}
void adpcm_decode_block(const uint8_t* b, int16_t* pcm) {
    AdpcmState st;
    st.pred = (int16_t)(b[0] | (b[1] << 8));
    st.index = b[2] > 88 ? 88 : b[2];
    pcm[0] = (int16_t)st.pred;
    for (int i = 0; i < (MEMO_BLOCK - 4); i++) {
        pcm[1 + i * 2] = (int16_t)dec1(st, b[4 + i] & 0x0F);
        pcm[2 + i * 2] = (int16_t)dec1(st, b[4 + i] >> 4);
    }
}

static void w16(uint8_t*& p, uint32_t v) { *p++ = v & 0xFF; *p++ = (v >> 8) & 0xFF; }
static void w32(uint8_t*& p, uint32_t v) { w16(p, v & 0xFFFF); w16(p, v >> 16); }
static void wtag(uint8_t*& p, const char* t) { memcpy(p, t, 4); p += 4; }
static uint32_t r16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static uint32_t r32(const uint8_t* p) { return r16(p) | (r16(p + 2) << 16); }

size_t memo_wav_header(uint8_t* out, uint32_t data_bytes, uint32_t total_samples, const char* iso) {
    uint8_t* p = out;
    size_t isolen = iso ? strnlen(iso, 23) : 0;   // keeps the header within 128 bytes
    size_t icrd = isolen ? ((isolen + 1 + 1) & ~(size_t)1) : 0;   // NUL-terminated, even-padded
    uint32_t list_sz = isolen ? (uint32_t)(4 + 8 + icrd) : 0;
    wtag(p, "RIFF");
    uint32_t riff = 4 + (8 + 20) + (8 + 4) + (list_sz ? 8 + list_sz : 0) + 8 + data_bytes;
    w32(p, riff);
    wtag(p, "WAVE");
    wtag(p, "fmt "); w32(p, 20);
    w16(p, 0x0011); w16(p, 1); w32(p, MEMO_RATE);
    w32(p, (uint32_t)((uint64_t)MEMO_RATE * MEMO_BLOCK / MEMO_SPB));   // avg bytes/s
    w16(p, MEMO_BLOCK); w16(p, 4); w16(p, 2); w16(p, MEMO_SPB);
    wtag(p, "fact"); w32(p, 4); w32(p, total_samples);
    if (list_sz) {
        wtag(p, "LIST"); w32(p, list_sz); wtag(p, "INFO");
        wtag(p, "ICRD"); w32(p, (uint32_t)icrd);
        memset(p, 0, icrd); memcpy(p, iso, isolen); p += icrd;
    }
    wtag(p, "data"); w32(p, data_bytes);
    return (size_t)(p - out);
}

size_t memo_pcm_header(uint8_t* out, uint32_t n, uint32_t rate) {
    uint8_t* p = out;
    wtag(p, "RIFF"); w32(p, 36 + n * 2); wtag(p, "WAVE");
    wtag(p, "fmt "); w32(p, 16); w16(p, 1); w16(p, 1); w32(p, rate); w32(p, rate * 2); w16(p, 2); w16(p, 16);
    wtag(p, "data"); w32(p, n * 2);
    return (size_t)(p - out);
}

bool memo_wav_parse(const uint8_t* b, size_t len, WavInfo& wi) {
    memset(&wi, 0, sizeof wi);
    if (len < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return false;
    size_t off = 12;
    bool fmt = false;
    while (off + 8 <= len) {
        const uint8_t* c = b + off;
        uint32_t sz = r32(c + 4);
        if (!memcmp(c, "fmt ", 4) && off + 8 + 16 <= len) {
            wi.format = (uint16_t)r16(c + 8); wi.rate = r32(c + 12); wi.block_align = (uint16_t)r16(c + 20);
            fmt = true;
        } else if (!memcmp(c, "fact", 4) && off + 12 <= len) {
            wi.samples = r32(c + 8);
        } else if (!memcmp(c, "LIST", 4) && off + 12 <= len && !memcmp(c + 8, "INFO", 4)) {
            size_t q = off + 12, end = off + 8 + sz;
            while (q + 8 <= end && q + 8 <= len) {
                uint32_t s2 = r32(b + q + 4);
                if (!memcmp(b + q, "ICRD", 4)) {
                    size_t n = s2 < sizeof(wi.created) - 1 ? s2 : sizeof(wi.created) - 1;
                    if (q + 8 + n <= len) { memcpy(wi.created, b + q + 8, n); wi.created[n] = 0; }
                }
                q += 8 + ((s2 + 1) & ~1u);
            }
        } else if (!memcmp(c, "data", 4)) {
            wi.data_off = (uint32_t)(off + 8); wi.data_len = sz;
            if (wi.format == 1 && !wi.samples) wi.samples = sz / 2;
            return fmt;
        }
        off += 8 + ((sz + 1) & ~1u);
    }
    return false;
}
