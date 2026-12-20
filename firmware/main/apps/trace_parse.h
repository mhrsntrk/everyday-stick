// Pure ICMP reply matcher for WIFI > NET TOOLS > TRACEROUTE (host-testable, no IDF deps).
#pragma once
#include <stdint.h>
#include <string.h>

// Parse one packet read from a raw IPPROTO_ICMP socket. lwIP hands raw sockets the outer IPv4 header;
// a buffer that starts at the ICMP header is accepted too (ICMP types 3/11 have a zero top nibble).
// Matches only time-exceeded (11) and destination-unreachable (3) whose quoted datagram is UDP to
// want_dst (network order) and want_port. On a match returns true with the ICMP source (network order,
// 0 if no outer header), type and code.
static inline bool tr_match(const uint8_t* b, int n, uint32_t want_dst, uint16_t want_port,
                            uint32_t* src, uint8_t* type, uint8_t* code) {
    if (!b || n < 8) return false;
    int off = 0;
    uint32_t s = 0;
    if ((b[0] >> 4) == 4) {
        int ihl = (b[0] & 0x0F) * 4;
        if (ihl < 20 || n < ihl + 8 || b[9] != 1) return false;   // outer protocol must be ICMP
        memcpy(&s, b + 12, 4);
        off = ihl;
    }
    const uint8_t* ic = b + off;
    int rem = n - off;
    if (rem < 8 + 20 + 4) return false;
    if (ic[0] != 11 && ic[0] != 3) return false;
    const uint8_t* in = ic + 8;
    if ((in[0] >> 4) != 4) return false;
    int ihl2 = (in[0] & 0x0F) * 4;
    if (ihl2 < 20 || rem < 8 + ihl2 + 4 || in[9] != 17) return false;   // quoted protocol must be UDP
    uint32_t d; memcpy(&d, in + 16, 4);
    if (d != want_dst) return false;
    const uint8_t* udp = in + ihl2;
    uint16_t dport = (uint16_t)((udp[2] << 8) | udp[3]);
    if (dport != want_port) return false;
    if (src) *src = s;
    if (type) *type = ic[0];
    if (code) *code = ic[1];
    return true;
}
