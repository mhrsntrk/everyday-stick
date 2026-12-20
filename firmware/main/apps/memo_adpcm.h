// IMA-ADPCM (Microsoft/IMA WAV flavour, mono) codec + WAV header for MEMO.
// Pure C++: no ESP-IDF includes, so it can be compiled and tested on a host.
#pragma once
#include <stdint.h>
#include <stddef.h>

#define MEMO_RATE 16000
#define MEMO_BLOCK 512                       // bytes per ADPCM block
#define MEMO_SPB ((MEMO_BLOCK - 4) * 2 + 1)  // samples per block = 1017

struct AdpcmState { int pred; int index; };

// Encode exactly MEMO_SPB samples into one MEMO_BLOCK-byte block.
void adpcm_encode_block(AdpcmState& st, const int16_t* pcm, uint8_t* block);
// Decode one MEMO_BLOCK-byte block into MEMO_SPB samples.
void adpcm_decode_block(const uint8_t* block, int16_t* pcm);

// Fixed-layout WAV header: RIFF, fmt (IMA ADPCM, 20 bytes), fact, LIST/INFO/ICRD, data.
// iso_time may be null/empty (no LIST chunk). Returns header length (<= 128).
size_t memo_wav_header(uint8_t* out, uint32_t data_bytes, uint32_t total_samples, const char* iso_time);
// 16-bit PCM WAV header (44 bytes) used when uploading decoded audio.
size_t memo_pcm_header(uint8_t* out, uint32_t total_samples, uint32_t rate);

// Parse a WAV header from the first bytes of a file.
struct WavInfo {
    uint16_t format;          // 0x11 IMA ADPCM, 1 PCM
    uint32_t rate;
    uint16_t block_align;
    uint32_t samples;         // from fact chunk (ADPCM) or data size (PCM)
    uint32_t data_off, data_len;
    char created[24];         // ICRD, "" if absent
};
bool memo_wav_parse(const uint8_t* buf, size_t len, WavInfo& wi);
