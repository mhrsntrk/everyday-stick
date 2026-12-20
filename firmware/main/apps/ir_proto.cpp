// IR protocol layer (pure C++, host-testable). See ir_proto.h.
// Timing and bit layouts follow the public protocol descriptions used by Flipper Zero's
// lib/infrared and IRremoteESP8266 (field packing checked against both).
#include "ir_proto.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

// ---------------- names ----------------
static const char* const PNAMES[IRP_COUNT] = {"RAW", "NEC", "NECEXT", "SAMSUNG", "SONY12", "SONY15", "SONY20",
                                              "RC5", "RC6", "PANASONIC", "COOLIX", "NEC48", "PDIST"};
const char* ir_proto_name(uint8_t p) { return p < IRP_COUNT ? PNAMES[p] : "?"; }

int ir_proto_parse(const char* s) {
    char b[16]; int i = 0;
    for (; s[i] && i < 15; i++) b[i] = (char)toupper((unsigned char)s[i]);
    b[i] = 0;
    for (int p = 0; p < IRP_COUNT; p++) if (!strcmp(b, PNAMES[p])) return p;
    struct { const char* a; int p; } al[] = {
        {"SAMSUNG32", IRP_SAMSUNG}, {"SIRC", IRP_SONY12}, {"SONY", IRP_SONY12}, {"SIRC12", IRP_SONY12},
        {"SIRC15", IRP_SONY15}, {"SIRC20", IRP_SONY20}, {"KASEIKYO", IRP_PANASONIC}, {"PANA", IRP_PANASONIC},
        {"RC5X", IRP_RC5}, {"NECX", IRP_NECEXT}, {"NEC16", IRP_NECEXT}, {"NECPJ", IRP_NEC48}};
    for (auto& a : al) if (!strcmp(b, a.a)) return a.p;
    return -1;
}

uint16_t ir_proto_khz(uint8_t p) {
    switch (p) {
        case IRP_SONY12: case IRP_SONY15: case IRP_SONY20: return 40;
        case IRP_RC5: case IRP_RC6: return 36;
        case IRP_PANASONIC: return 37;
        default: return 38;
    }
}
uint8_t ir_proto_bits(uint8_t p) {
    switch (p) {
        case IRP_NEC: case IRP_NECEXT: case IRP_SAMSUNG: return 32;
        case IRP_SONY12: return 12;
        case IRP_SONY15: return 15;
        case IRP_SONY20: return 20;
        case IRP_RC5: return 14;
        case IRP_RC6: return 20;
        case IRP_PANASONIC: case IRP_NEC48: return 48;
        case IRP_COOLIX: return 24;
        default: return 0;
    }
}

// ---------------- encoder helpers ----------------
namespace {
struct W {
    IrFrame& f;
    bool ok = true;
    explicit W(IrFrame& fr) : f(fr) { f.n = 0; }
    void add(int32_t v) {
        if (!v) return;
        if (f.n == 0 && v < 0) return;  // a frame starts with a mark
        if (f.n && ((f.d[f.n - 1] > 0) == (v > 0))) { f.d[f.n - 1] += v; return; }
        if (f.n >= IR_MAX_DUR) { ok = false; return; }
        f.d[f.n++] = v;
    }
    void mark(int us) { add(us); }
    void space(int us) { add(-us); }
    // pulse-distance bits; LSB first within each byte
    void bytes(const uint8_t* b, int nbytes, int bm, int one, int zero) {
        for (int i = 0; i < nbytes * 8; i++) { mark(bm); space(((b[i >> 3] >> (i & 7)) & 1) ? one : zero); }
    }
    void bits(uint64_t v, int nbits, bool msb, int bm, int one, int zero) {
        for (int i = 0; i < nbits; i++) {
            int bit = msb ? (int)((v >> (nbits - 1 - i)) & 1) : (int)((v >> i) & 1);
            mark(bm); space(bit ? one : zero);
        }
    }
    int32_t total_since(int from) const { int32_t t = 0; for (int i = from; i < f.n; i++) t += abs(f.d[i]); return t; }
    void finish() { while (f.n && f.d[f.n - 1] < 0) f.n--; }
};

uint8_t s_rc5_toggle = 0, s_rc6_toggle = 0;
}  // namespace

IrCode ir_nec32(uint32_t v) {
    // MSB-first notation: first transmitted bit is bit 31. Reverse each byte to get LSB-first bytes.
    uint8_t b[4];
    for (int i = 0; i < 4; i++) {
        uint8_t x = (uint8_t)(v >> (24 - 8 * i)), r = 0;
        for (int k = 0; k < 8; k++) if (x & (1 << k)) r |= (uint8_t)(0x80 >> k);
        b[i] = r;
    }
    IrCode c;
    if (b[1] == (uint8_t)~b[0]) { c.proto = IRP_NEC; c.addr = b[0]; }
    else { c.proto = IRP_NECEXT; c.addr = b[0] | (b[1] << 8); }
    if (b[3] == (uint8_t)~b[2]) c.cmd = b[2];
    else { c.proto = IRP_NECEXT; c.addr = b[0] | (b[1] << 8); c.cmd = b[2] | (b[3] << 8); }
    return c;
}

static void nec_like(W& w, int hm, int hs, int bm, int one, int zero, const uint8_t* b, int nbytes) {
    w.mark(hm); w.space(hs);
    w.bytes(b, nbytes, bm, one, zero);
    w.mark(bm);
}

bool ir_encode(const IrCode& c, IrFrame& f) {
    W w(f);
    f.khz = ir_proto_khz(c.proto);
    switch (c.proto) {
        case IRP_NEC: {
            uint8_t b[4] = {(uint8_t)c.addr, (uint8_t)~c.addr, (uint8_t)c.cmd, (uint8_t)~c.cmd};
            nec_like(w, 9000, 4500, 560, 1690, 560, b, 4);
            break;
        }
        case IRP_NECEXT: {
            uint8_t b[4] = {(uint8_t)c.addr, (uint8_t)(c.addr >> 8), (uint8_t)c.cmd,
                            c.cmd > 0xFF ? (uint8_t)(c.cmd >> 8) : (uint8_t)~c.cmd};
            nec_like(w, 9000, 4500, 560, 1690, 560, b, 4);
            break;
        }
        case IRP_NEC48: {
            uint8_t b[6] = {(uint8_t)c.addr, (uint8_t)(c.addr >> 8), (uint8_t)c.cmd, (uint8_t)~c.cmd,
                            (uint8_t)(c.cmd >> 8), (uint8_t)~(c.cmd >> 8)};
            nec_like(w, 9000, 4500, 560, 1690, 560, b, 6);
            break;
        }
        case IRP_SAMSUNG: {
            uint8_t b[4] = {(uint8_t)c.addr, (uint8_t)c.addr, (uint8_t)c.cmd, (uint8_t)~c.cmd};
            nec_like(w, 4500, 4500, 560, 1690, 560, b, 4);
            break;
        }
        case IRP_SONY12: case IRP_SONY15: case IRP_SONY20: {
            int nb = ir_proto_bits(c.proto);
            uint32_t am = c.proto == IRP_SONY12 ? 0x1F : c.proto == IRP_SONY15 ? 0xFF : 0x1FFF;
            uint32_t v = (c.cmd & 0x7F) | ((c.addr & am) << 7);
            for (int r = 0; r < 3; r++) {
                int start = f.n;
                w.mark(2400);
                for (int i = 0; i < nb; i++) { w.space(600); w.mark(((v >> i) & 1) ? 1200 : 600); }
                if (r < 2) { int32_t len = w.total_since(start); w.space(len < 45000 - 10000 ? 45000 - len : 10000); }
            }
            break;
        }
        case IRP_RC5: {
            // S1=1, S2 = !cmd bit6 (RC5X), toggle, 5 address bits, 6 command bits; MSB first.
            uint32_t v = (1u << 13) | ((c.cmd & 0x40) ? 0 : (1u << 12)) | ((uint32_t)s_rc5_toggle << 11) |
                         ((c.addr & 0x1F) << 6) | (c.cmd & 0x3F);
            s_rc5_toggle ^= 1;
            for (int i = 13; i >= 0; i--) {
                if ((v >> i) & 1) { w.space(889); w.mark(889); }
                else { w.mark(889); w.space(889); }
            }
            break;
        }
        case IRP_RC6: {
            w.mark(2666); w.space(889);
            w.mark(444); w.space(444);                     // start bit '1'
            for (int i = 0; i < 3; i++) { w.space(444); w.mark(444); }   // mode 000
            if (s_rc6_toggle) { w.mark(889); w.space(889); } else { w.space(889); w.mark(889); }
            s_rc6_toggle ^= 1;
            uint32_t v = ((c.addr & 0xFF) << 8) | (c.cmd & 0xFF);
            for (int i = 15; i >= 0; i--) {
                if ((v >> i) & 1) { w.mark(444); w.space(444); }
                else { w.space(444); w.mark(444); }
            }
            break;
        }
        case IRP_PANASONIC: {
            uint8_t b[6];
            b[0] = 0x02; b[1] = 0x20;                       // vendor 0x2002, vendor parity 0
            b[2] = (uint8_t)((c.addr & 0x0F) << 4);
            b[3] = (uint8_t)((c.addr >> 4) & 0xFF);
            b[4] = (uint8_t)c.cmd;
            b[5] = b[2] ^ b[3] ^ b[4];
            nec_like(w, 3456, 1728, 432, 1296, 432, b, 6);
            break;
        }
        case IRP_COOLIX: {
            for (int r = 0; r < 2; r++) {
                w.mark(4692); w.space(4416);
                for (int k = 2; k >= 0; k--) {
                    uint8_t seg = (uint8_t)(c.cmd >> (8 * k));
                    w.bits(seg, 8, true, 552, 1656, 552);
                    w.bits((uint8_t)~seg, 8, true, 552, 1656, 552);
                }
                w.mark(552);
                if (r == 0) w.space(5244);
            }
            break;
        }
        default: return false;
    }
    w.finish();
    return w.ok && f.n > 0;
}

// ---------------- decoders ----------------
static inline int32_t A(int32_t v) { return v < 0 ? -v : v; }
static bool near(int32_t v, int t, int pct = 25) { v = A(v); int tol = t * pct / 100 + 100; return v >= t - tol && v <= t + tol; }

// Pulse-distance reader: pairs (mark, space) from index i. bit = space > thr. Stops at a space > stop_sp,
// at a non-bit mark, at the end, or after maxbits. *endi = index after the last consumed entry
// (the footer mark is consumed). Returns the bit count.
static int pd_read(const int32_t* d, int n, int i, int thr, int stop_sp, int mark_max, uint8_t* bits, int maxbits, int* endi) {
    int k = 0;
    while (i < n && k < maxbits) {
        if (d[i] <= 0 || d[i] > mark_max) break;
        if (i + 1 >= n) { i++; break; }                // trailing footer mark
        int32_t sp = -d[i + 1];
        if (sp > stop_sp) { i++; break; }              // footer mark followed by a gap
        bits[k++] = sp > thr ? 1 : 0;
        i += 2;
    }
    if (endi) *endi = i;
    return k;
}
static uint32_t pack_lsb(const uint8_t* bits, int from, int nb) { uint32_t v = 0; for (int i = 0; i < nb; i++) v |= (uint32_t)bits[from + i] << i; return v; }
static uint32_t pack_msb(const uint8_t* bits, int from, int nb) { uint32_t v = 0; for (int i = 0; i < nb; i++) v = (v << 1) | bits[from + i]; return v; }

static bool same_code(const IrDecoded& a, const IrDecoded& b) {
    return a.proto == b.proto && a.addr == b.addr && a.cmd == b.cmd && a.bits == b.bits &&
           (a.proto != IRP_PDIST || (a.nbytes == b.nbytes && !memcmp(a.bytes, b.bytes, a.nbytes)));
}

static bool dec_pdist(const int32_t* d, int n, int i, IrDecoded& o, int* end) {
    if (i + 3 >= n || d[i] < 2000 || -d[i + 1] < 1000) return false;
    int32_t mn = 1 << 30, mx = 0;
    for (int k = i + 3; k < n && k < i + 3 + 2 * 64; k += 2) {
        if (d[k - 1] > 1300 || d[k - 1] <= 0) break;
        int32_t s = -d[k]; if (s > 3500) break;
        if (s < mn) mn = s;
        if (s > mx) mx = s;
    }
    if (!mx) return false;
    int thr = mx * 10 > mn * 16 ? (mn + mx) / 2 : mx + 1;
    uint8_t bits[200];
    int k = pd_read(d, n, i + 2, thr, 3500, 1300, bits, 192, end);
    if (k < 8) return false;
    o = IrDecoded();
    o.proto = IRP_PDIST; o.bits = (uint8_t)k; o.nbytes = (uint8_t)((k + 7) / 8);
    for (int b = 0; b < k; b++) if (bits[b]) o.bytes[b >> 3] |= (uint8_t)(1 << (b & 7));
    o.cmd = o.bytes[0] | (o.bytes[1] << 8) | (o.bytes[2] << 16) | ((uint32_t)o.bytes[3] << 24);
    return true;
}

static bool dec_rc5(const int32_t* d, int n, int i, IrDecoded& o, int* end) {
    uint8_t h[32]; int nh = 0;
    h[nh++] = 0;   // the leading half of S1 is a space (idle)
    int j = i;
    for (; j < n; j++) {
        int32_t v = A(d[j]);
        int u = near(v, 889, 30) ? 1 : near(v, 1778, 25) ? 2 : 0;
        if (!u) { if (d[j] < 0 && v > 2500) break; return false; }
        for (int k = 0; k < u && nh < 32; k++) h[nh++] = d[j] > 0;
        if (nh >= 28) { j++; break; }
    }
    while (nh < 28) h[nh++] = 0;   // trailing half of a final '0' is the idle space
    uint32_t v = 0;
    for (int b = 0; b < 14; b++) {
        uint8_t a = h[2 * b], c = h[2 * b + 1];
        if (a == c) return false;
        v = (v << 1) | (c ? 1 : 0);
    }
    if (!(v >> 13)) return false;
    o = IrDecoded();
    o.proto = IRP_RC5; o.bits = 14;
    o.addr = (v >> 6) & 0x1F;
    o.cmd = (v & 0x3F) | (((v >> 12) & 1) ? 0 : 0x40);
    *end = j;
    return true;
}

static bool dec_rc6(const int32_t* d, int n, int i, IrDecoded& o, int* end) {
    if (i + 2 >= n || !near(d[i], 2666, 20) || !near(d[i + 1], 889, 30) || d[i + 1] > 0) return false;
    uint8_t u[64]; int nu = 0;
    int j = i + 2;
    for (; j < n && nu < 44; j++) {
        int32_t v = A(d[j]);
        int k = near(v, 444, 35) ? 1 : near(v, 889, 25) ? 2 : near(v, 1333, 20) ? 3 : 0;
        if (!k) { if (d[j] < 0 && v > 2000) break; return false; }
        for (int q = 0; q < k && nu < 64; q++) u[nu++] = d[j] > 0;
    }
    while (nu < 44) u[nu++] = 0;
    if (!(u[0] == 1 && u[1] == 0)) return false;
    for (int b = 0; b < 3; b++) if (!(u[2 + 2 * b] == 0 && u[3 + 2 * b] == 1)) return false;   // mode 0 only
    if (!((u[8] == u[9]) && (u[10] == u[11]) && (u[8] != u[10]))) return false;
    uint32_t v = 0;
    for (int b = 0; b < 16; b++) {
        uint8_t a = u[12 + 2 * b], c = u[13 + 2 * b];
        if (a == c) return false;
        v = (v << 1) | a;
    }
    o = IrDecoded();
    o.proto = IRP_RC6; o.bits = 20;
    o.addr = (v >> 8) & 0xFF; o.cmd = v & 0xFF;
    *end = j;
    return true;
}

static bool dec_sony(const int32_t* d, int n, int i, IrDecoded& o, int* end) {
    if (i + 2 >= n || !near(d[i], 2400, 20) || !near(d[i + 1], 600, 40)) return false;
    uint32_t v = 0; int nb = 0, j = i + 2;
    while (j < n && nb < 20) {
        if (d[j] <= 0) break;
        v |= (uint32_t)(d[j] > 900 ? 1 : 0) << nb; nb++; j++;
        if (j >= n || -d[j] > 1500) break;
        j++;
    }
    o = IrDecoded();
    if (nb == 12) { o.proto = IRP_SONY12; o.addr = v >> 7; }
    else if (nb == 15) { o.proto = IRP_SONY15; o.addr = v >> 7; }
    else if (nb == 20) { o.proto = IRP_SONY20; o.addr = v >> 7; }
    else return false;
    o.cmd = v & 0x7F; o.bits = (uint8_t)nb;
    *end = j;
    return true;
}

static bool dec_at(const int32_t* d, int n, int i, IrDecoded& o, int* end) {
    if (i >= n || d[i] <= 0) return false;
    uint8_t bits[200];
    int k;
    if (i + 1 < n && near(d[i], 9000, 20) && near(d[i + 1], 4500, 20)) {
        k = pd_read(d, n, i + 2, 1125, 3000, 1100, bits, 64, end);
        if (k == 32) {
            uint8_t b0 = (uint8_t)pack_lsb(bits, 0, 8), b1 = (uint8_t)pack_lsb(bits, 8, 8);
            uint8_t b2 = (uint8_t)pack_lsb(bits, 16, 8), b3 = (uint8_t)pack_lsb(bits, 24, 8);
            o = IrDecoded(); o.bits = 32;
            if (b1 == (uint8_t)~b0 && b3 == (uint8_t)~b2) { o.proto = IRP_NEC; o.addr = b0; o.cmd = b2; }
            else { o.proto = IRP_NECEXT; o.addr = b0 | (b1 << 8); o.cmd = (b3 == (uint8_t)~b2) ? b2 : (uint32_t)(b2 | (b3 << 8)); }
            return true;
        }
        if (k == 48) {
            uint8_t b[6]; for (int q = 0; q < 6; q++) b[q] = (uint8_t)pack_lsb(bits, q * 8, 8);
            if (b[3] == (uint8_t)~b[2] && b[5] == (uint8_t)~b[4]) {
                o = IrDecoded(); o.proto = IRP_NEC48; o.bits = 48; o.addr = b[0] | (b[1] << 8); o.cmd = b[2] | (b[4] << 8);
                return true;
            }
        }
        return dec_pdist(d, n, i, o, end);
    }
    if (i + 1 < n && (near(d[i], 4500, 15) || near(d[i], 4692, 15)) && (near(d[i + 1], 4500, 15) || near(d[i + 1], 4416, 15))) {
        k = pd_read(d, n, i + 2, 1100, 3000, 1100, bits, 64, end);
        if (k == 48) {
            uint8_t s[6]; for (int q = 0; q < 6; q++) s[q] = (uint8_t)pack_msb(bits, q * 8, 8);
            if (s[1] == (uint8_t)~s[0] && s[3] == (uint8_t)~s[2] && s[5] == (uint8_t)~s[4]) {
                o = IrDecoded(); o.proto = IRP_COOLIX; o.bits = 24;
                o.cmd = ((uint32_t)s[0] << 16) | (s[2] << 8) | s[4];
                return true;
            }
        }
        if (k == 32) {
            uint8_t b0 = (uint8_t)pack_lsb(bits, 0, 8), b1 = (uint8_t)pack_lsb(bits, 8, 8);
            uint8_t b2 = (uint8_t)pack_lsb(bits, 16, 8), b3 = (uint8_t)pack_lsb(bits, 24, 8);
            if (b0 == b1 && b3 == (uint8_t)~b2) {
                o = IrDecoded(); o.proto = IRP_SAMSUNG; o.bits = 32; o.addr = b0; o.cmd = b2;
                return true;
            }
        }
        return dec_pdist(d, n, i, o, end);
    }
    if (dec_rc6(d, n, i, o, end)) return true;
    if (dec_sony(d, n, i, o, end)) return true;
    if (i + 1 < n && near(d[i], 3456, 15) && near(d[i + 1], 1728, 15)) {
        k = pd_read(d, n, i + 2, 864, 3000, 900, bits, 200, end);
        if (k == 48) {
            uint8_t b[6]; for (int q = 0; q < 6; q++) b[q] = (uint8_t)pack_lsb(bits, q * 8, 8);
            if (b[0] == 0x02 && b[1] == 0x20 && (b[2] & 0x0F) == 0 && b[5] == (uint8_t)(b[2] ^ b[3] ^ b[4])) {
                o = IrDecoded(); o.proto = IRP_PANASONIC; o.bits = 48;
                o.addr = (b[2] >> 4) | (b[3] << 4); o.cmd = b[4];
                return true;
            }
        }
        return dec_pdist(d, n, i, o, end);
    }
    if (dec_rc5(d, n, i, o, end)) return true;
    return dec_pdist(d, n, i, o, end);
}

static bool is_nec_repeat(const int32_t* d, int n, int i) {
    if (i + 1 >= n || d[i] <= 0 || d[i + 1] >= 0) return false;
    if (!near(d[i], 9000, 20) || !near(d[i + 1], 2250, 25)) return false;
    return i + 2 >= n || near(d[i + 2], 560, 60);
}

// index of the next mark that follows a space of at least gap_us, starting at i
static int next_frame(const int32_t* d, int n, int i, int gap_us) {
    for (; i < n; i++) if (d[i] < 0 && -d[i] >= gap_us && i + 1 < n) return i + 1;
    return n;
}

bool ir_decode(const int32_t* d, int n, IrDecoded& out) {
    out = IrDecoded();
    if (n < 2) return false;
    if (is_nec_repeat(d, n, 0)) {
        out.nec_repeat = true;
        int i = next_frame(d, n, 0, 5000);
        while (i < n && is_nec_repeat(d, n, i)) { if (out.repeats < 255) out.repeats++; i = next_frame(d, n, i, 5000); }
        return false;
    }
    int end = 0;
    bool ok = dec_at(d, n, 0, out, &end);
    if (!ok) {
        // a leading preamble (e.g. Daikin's 5 zero bits + gap): try the frame after the first long gap
        int j = next_frame(d, n, 0, 5000);
        if (j < n && dec_at(d, n, j, out, &end)) ok = true;
    }
    if (!ok) { out = IrDecoded(); return false; }
    int i = next_frame(d, n, end, 4000);
    while (i < n) {
        IrDecoded r; int e;
        if ((out.proto == IRP_NEC || out.proto == IRP_NECEXT) && is_nec_repeat(d, n, i)) {
            if (out.repeats < 255) out.repeats++;
            i = next_frame(d, n, i + 1, 4000);
            continue;
        }
        if (dec_at(d, n, i, r, &e) && same_code(r, out)) {
            if (out.repeats < 255) out.repeats++;
            i = next_frame(d, n, e, 4000);
            continue;
        }
        if (out.proto == IRP_PDIST && dec_at(d, n, i, r, &e) && r.proto == IRP_PDIST) {
            // multi-section AC frame: keep the longest section, count sections as repeats
            if (r.bits > out.bits) { uint8_t rep = out.repeats; out = r; out.repeats = rep; }
            if (out.repeats < 255) out.repeats++;
            i = next_frame(d, n, e, 4000);
            continue;
        }
        break;
    }
    return out.proto != IRP_PDIST;
}

int ir_clean(int32_t* d, int n, int min_us) {
    // 1) absorb glitches into the previous entry, 2) merge equal-sign neighbours.
    int m = 0;
    for (int i = 0; i < n; i++) {
        int32_t v = d[i];
        if (!v) continue;
        if (m == 0) { if (v < 0) continue; d[m++] = v; continue; }
        bool same = (d[m - 1] > 0) == (v > 0);
        if (same) { d[m - 1] += v; continue; }
        if (A(v) < min_us && i + 1 < n) {
            // glitch: count it as part of the surrounding level
            d[m - 1] += d[m - 1] > 0 ? A(v) : -A(v);
            continue;
        }
        d[m++] = v;
    }
    while (m && d[m - 1] < 0) m--;
    return m;
}

// ---------------- air conditioners ----------------
static const char* const ACN[AC_COUNT] = {"COOLIX", "DAIKIN", "MITSUBISHI", "GREE"};
static const char* const ACS[AC_COUNT] = {"CLX", "DAI", "MIT", "GRE"};
static const char* const ACM[ACM_COUNT] = {"COOL", "HEAT", "DRY", "FAN", "AUTO"};
static const char* const ACF[ACF_COUNT] = {"AUTO", "LOW", "MED", "HIGH"};
const char* ac_proto_name(uint8_t p) { return p < AC_COUNT ? ACN[p] : "?"; }
const char* ac_proto_short(uint8_t p) { return p < AC_COUNT ? ACS[p] : "?"; }
const char* ac_mode_name(uint8_t m) { return m < ACM_COUNT ? ACM[m] : "?"; }
const char* ac_fan_name(uint8_t f) { return f < ACF_COUNT ? ACF[f] : "?"; }
void ac_temp_range(uint8_t p, int* lo, int* hi) {
    switch (p) {
        case AC_COOLIX: *lo = 17; *hi = 30; break;
        case AC_MITSU: *lo = 16; *hi = 31; break;
        default: *lo = 16; *hi = 30; break;
    }
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static uint8_t sum8(const uint8_t* b, int n) { uint8_t s = 0; for (int i = 0; i < n; i++) s += b[i]; return s; }

static uint32_t coolix_state(const AcState& s) {
    if (!s.power) return 0xB27BE0;
    static const uint8_t TMAP[14] = {0x0, 0x1, 0x3, 0x2, 0x6, 0x7, 0x5, 0x4, 0xC, 0xD, 0x9, 0x8, 0xA, 0xB};
    int t = clampi(s.temp, 17, 30);
    uint32_t mode, tcode = TMAP[t - 17], fan;
    switch (s.mode) {
        case ACM_COOL: mode = 0; break;
        case ACM_DRY: mode = 1; break;
        case ACM_HEAT: mode = 3; break;
        case ACM_FAN: mode = 1; tcode = 0xE; break;   // fan = dry + special temp code
        default: mode = 2; break;                    // auto
    }
    static const uint8_t FMAP[ACF_COUNT] = {0x5, 0x4, 0x2, 0x1};
    fan = FMAP[s.fan < ACF_COUNT ? s.fan : 0];
    if (s.mode == ACM_AUTO || s.mode == ACM_DRY) fan = 0;   // locked to auto0
    return 0xB20000u | (fan << 13) | (0x1Fu << 8) | (tcode << 4) | (mode << 2);
}

int ac_state_bytes(const AcState& s, uint8_t* o) {
    switch (s.proto) {
        case AC_COOLIX: {
            uint32_t v = coolix_state(s);
            o[0] = (uint8_t)(v >> 16); o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)v;
            return 3;
        }
        case AC_DAIKIN: {
            static const uint8_t R[35] = {0x11, 0xDA, 0x27, 0x00, 0xC5, 0x00, 0x00, 0x00,
                                          0x11, 0xDA, 0x27, 0x00, 0x42, 0x00, 0x00, 0x00,
                                          0x11, 0xDA, 0x27, 0x00, 0x00, 0x49, 0x1E, 0x00, 0xB0, 0x00,
                                          0x00, 0x06, 0x60, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00};
            memcpy(o, R, 35);
            static const uint8_t MM[ACM_COUNT] = {3, 4, 2, 6, 0};
            static const uint8_t FM[ACF_COUNT] = {0xA, 3, 5, 7};
            o[21] = (uint8_t)(0x08 | (s.power ? 1 : 0) | (MM[s.mode % ACM_COUNT] << 4));
            int t = clampi(s.temp, 10, 32);
            o[22] = (uint8_t)(s.mode == ACM_DRY ? 0xC0 : s.mode == ACM_FAN ? 25 * 2 : t * 2);
            o[24] = (uint8_t)(FM[s.fan % ACF_COUNT] << 4);   // swing off
            o[7] = sum8(o, 7);
            o[15] = sum8(o + 8, 7);
            o[34] = sum8(o + 16, 18);
            return 35;
        }
        case AC_MITSU: {
            static const uint8_t R[18] = {0x23, 0xCB, 0x26, 0x01, 0x00, 0x20, 0x08, 0x06, 0x30, 0x45, 0x67};
            memcpy(o, R, 18);
            static const uint8_t MM[ACM_COUNT] = {3, 1, 2, 7, 4};
            static const uint8_t B8[ACM_COUNT] = {0x36, 0x30, 0x32, 0x37, 0x30};
            o[5] = s.power ? 0x20 : 0x00;
            o[6] = (uint8_t)((o[6] & ~0x38) | (MM[s.mode % ACM_COUNT] << 3));
            o[7] = (uint8_t)(clampi(s.temp, 16, 31) - 16);
            o[8] = B8[s.mode % ACM_COUNT];
            static const uint8_t FM[ACF_COUNT] = {0, 1, 2, 4};
            uint8_t f = FM[s.fan % ACF_COUNT];
            o[9] = (uint8_t)(f | 0x40 | (s.fan == ACF_AUTO ? 0x80 : 0));   // vane auto (VaneBit set)
            o[17] = sum8(o, 17);
            return 18;
        }
        case AC_GREE: {
            static const uint8_t MM[ACM_COUNT] = {1, 4, 2, 3, 0};
            uint8_t mode = MM[s.mode % ACM_COUNT];
            uint8_t fan = s.fan % ACF_COUNT;   // AUTO 0, LOW 1, MED 2, HIGH 3
            if (s.mode == ACM_DRY) fan = 1;
            int t = s.mode == ACM_AUTO ? 25 : clampi(s.temp, 16, 30);
            memset(o, 0, 8);
            o[0] = (uint8_t)(mode | (s.power ? 0x08 : 0) | (fan << 4));
            o[1] = (uint8_t)(t - 16);
            o[2] = (uint8_t)(0x20 | (s.power ? 0x40 : 0));   // light on; YAW1F model bit follows power
            o[3] = 0x50;
            o[5] = 0x20;
            uint8_t sum = 10;
            for (int i = 0; i < 4; i++) sum += o[i] & 0x0F;
            for (int i = 4; i < 7; i++) sum += o[i] >> 4;
            o[7] = (uint8_t)((sum & 0x0F) << 4);
            return 8;
        }
    }
    return 0;
}

bool ac_encode(const AcState& s, IrFrame& f) {
    uint8_t b[36];
    int n = ac_state_bytes(s, b);
    return n && ac_encode_bytes(s.proto, b, n, f);
}

bool ac_encode_bytes(uint8_t proto, const uint8_t* b, int n, IrFrame& f) {
    static const int need[AC_COUNT] = {3, 35, 18, 8};
    if (proto >= AC_COUNT || n != need[proto]) return false;
    if (proto == AC_COOLIX) {
        IrCode c{IRP_COOLIX, 0, ((uint32_t)b[0] << 16) | (b[1] << 8) | b[2]};
        return ir_encode(c, f);
    }
    W w(f);
    f.khz = 38;
    switch (proto) {
        case AC_DAIKIN: {
            for (int i = 0; i < 5; i++) { w.mark(428); w.space(428); }
            w.mark(428); w.space(428 + 29000);
            const int sec[3][2] = {{0, 8}, {8, 8}, {16, 19}};
            for (int k = 0; k < 3; k++) {
                w.mark(3650); w.space(1623);
                w.bytes(b + sec[k][0], sec[k][1], 428, 1280, 428);
                w.mark(428);
                if (k < 2) w.space(428 + 29000);
            }
            break;
        }
        case AC_MITSU: {
            for (int r = 0; r < 2; r++) {
                w.mark(3400); w.space(1750);
                w.bytes(b, 18, 450, 1300, 420);
                w.mark(440);
                if (r == 0) w.space(15500);
            }
            break;
        }
        case AC_GREE: {
            w.mark(9000); w.space(4500);
            w.bytes(b, 4, 620, 1600, 540);
            w.bits(0b010, 3, false, 620, 1600, 540);
            w.mark(620); w.space(19980);
            w.bytes(b + 4, 4, 620, 1600, 540);
            w.mark(620);
            break;
        }
    }
    w.finish();
    return w.ok;
}
