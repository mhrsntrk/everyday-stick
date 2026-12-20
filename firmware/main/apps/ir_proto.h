// IR protocol layer: encoders, decoders and AC state builders. Pure C++ (no ESP-IDF, no LVGL)
// so it can be compiled and tested on the host. Timings are signed microseconds:
// positive = mark (carrier on), negative = space (carrier off). A frame always starts with a mark.
#pragma once
#include <stdint.h>
#include <stddef.h>

enum IrProto : uint8_t {
    IRP_RAW = 0,
    IRP_NEC,        // 8-bit address + ~address, 8-bit command + ~command
    IRP_NECEXT,     // 16-bit address; command 8-bit (+ ~cmd) or 16-bit
    IRP_SAMSUNG,    // Samsung32: address, address, command, ~command
    IRP_SONY12,     // SIRC 7-bit command + 5-bit address
    IRP_SONY15,     // SIRC 7-bit command + 8-bit address
    IRP_SONY20,     // SIRC 7-bit command + 13-bit address (5 device + 8 extended)
    IRP_RC5,        // Philips RC5/RC5X: 5-bit address, 7-bit command (bit 6 = inverted field bit)
    IRP_RC6,        // Philips RC6 mode 0: 8-bit address, 8-bit command
    IRP_PANASONIC,  // Kaseikyo vendor 0x2002: 12-bit address (genre1 | genre2<<4 | ...), 8-bit command byte
    IRP_COOLIX,     // 24-bit Coolix (Midea family) AC command
    IRP_NEC48,      // NEC projectors: 16-bit addr, cmd, ~cmd, ext, ~ext (cmd = cmd | ext<<8)
    IRP_PDIST,      // decode only: unknown pulse-distance frame (bytes kept)
    IRP_COUNT
};

struct IrCode { uint8_t proto; uint32_t addr; uint32_t cmd; };

#define IR_MAX_DUR 1024
struct IrFrame {
    uint16_t n = 0;
    uint16_t khz = 38;
    int32_t d[IR_MAX_DUR];
};

const char* ir_proto_name(uint8_t p);       // "NEC", "NECEXT", "SAMSUNG", "SONY12", ...
int ir_proto_parse(const char* s);           // case-insensitive, aliases (sirc, samsung32, kaseikyo); -1 unknown
uint16_t ir_proto_khz(uint8_t p);
uint8_t ir_proto_bits(uint8_t p);

// Encode a code into timings (including the protocol's own repeats, e.g. 3 frames for Sony).
bool ir_encode(const IrCode& c, IrFrame& f);
// NEC 32-bit value in the common "MSB-first" notation (e.g. 0x20DF10EF) to an IrCode.
IrCode ir_nec32(uint32_t v);

struct IrDecoded {
    uint8_t proto = IRP_RAW;
    uint32_t addr = 0, cmd = 0;
    uint8_t bits = 0;
    uint8_t repeats = 0;        // extra identical frames / NEC repeat frames after the first
    uint8_t nbytes = 0;         // IRP_PDIST: bytes LSB-first
    uint8_t bytes[24] = {0};
    bool nec_repeat = false;    // the capture was only an NEC repeat frame
};
// Decode a capture. Returns false if no known protocol matched (out.proto = IRP_RAW).
bool ir_decode(const int32_t* d, int n, IrDecoded& out);
// Drop glitches: merges pulses shorter than min_us into neighbours, strips leading spaces. Returns new n.
int ir_clean(int32_t* d, int n, int min_us);

// ---------------- air conditioners ----------------
enum AcProto : uint8_t { AC_COOLIX = 0, AC_DAIKIN, AC_MITSU, AC_GREE, AC_COUNT };
enum AcMode : uint8_t { ACM_COOL = 0, ACM_HEAT, ACM_DRY, ACM_FAN, ACM_AUTO, ACM_COUNT };
enum AcFan : uint8_t { ACF_AUTO = 0, ACF_LOW, ACF_MED, ACF_HIGH, ACF_COUNT };
struct AcState { uint8_t proto, power, mode, temp, fan; };

const char* ac_proto_name(uint8_t p);        // "COOLIX", "DAIKIN", "MITSUBISHI", "GREE"
const char* ac_proto_short(uint8_t p);       // 3 chars
const char* ac_mode_name(uint8_t m);
const char* ac_fan_name(uint8_t f);
void ac_temp_range(uint8_t proto, int* lo, int* hi);
// Native state bytes (Coolix: 3 bytes MSB first). Returns length.
int ac_state_bytes(const AcState& s, uint8_t* out);
bool ac_encode(const AcState& s, IrFrame& f);
// Frame already-built native state bytes (3 / 35 / 18 / 8 bytes).
bool ac_encode_bytes(uint8_t proto, const uint8_t* b, int n, IrFrame& f);
