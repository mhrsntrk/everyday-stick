// MEMO audio: Opus (16 kHz mono, 16 kbps VBR, 20 ms frames) in an Ogg container (RFC 7845).
// The recorder encodes into a PSRAM packet store and writes the whole .opus file when the take ends.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#define MEMO_RATE 16000
#define MEMO_FRAME 320                 // samples per 20 ms Opus frame
#define MEMO_BITRATE 16000
#define MEMO_BYTES_PER_S 2600          // planning figure for free space (VBR peaks above 2000 B/s)

// ---- encoder (one take at a time, recorder task only) ----
bool opus_rec_open(uint32_t max_ms);   // allocates the packet store for max_ms of audio
void opus_rec_close();
void opus_rec_reset();                 // start a new take
bool opus_rec_feed(const int16_t* pcm, int n);   // false: store full or encoder error
bool opus_rec_flush();                 // pad and encode the last partial frame
uint32_t opus_rec_samples();           // samples fed (16 kHz)
size_t opus_rec_bytes();               // estimated file size
uint32_t opus_rec_enc_us();            // total time spent encoding this take
bool opus_rec_write(const char* path, const char* created_iso);

// ---- file ----
// Duration and creation time from the OpusTags comments (DURATION_MS, DATE).
bool opus_file_info(FILE* f, uint32_t& ms, char* created, size_t cap);

// Packet reader over an open .opus file (skips the two header packets).
struct OggReader {
    FILE* f;
    uint8_t seg[255];
    int nseg, iseg;
    int packets_seen;
};
void ogg_reader_init(OggReader& r, FILE* f);
// Next audio packet into buf; returns its length, 0 at end, -1 on a broken file.
int ogg_next_packet(OggReader& r, uint8_t* buf, int cap);
