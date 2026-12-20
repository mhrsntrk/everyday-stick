// TV and projector code sets. Every value was checked against Flipper-IRDB captures
// (majority across files per brand/address); keys a set does not have are {IRP_RAW} = no code.
// NECEXT commands are 8-bit (the inverted byte is added on send).
#include "ir_core.h"
#include <string.h>

const char* const TV_KEY_NAMES[TK_COUNT] = {"POWER", "MUTE", "VOL+", "CH+", "INPUT", "VOL-", "CH-", "MENU", "OK"};
const char* const PJ_KEY_NAMES[PK_COUNT] = {"POWER", "OFF", "INPUT", "BLANK", "FREEZE"};

#define N {IRP_RAW, 0, 0}
#define K(p, a, c) {p, a, c}

// order: POWER MUTE VOL+ CH+ INPUT VOL- CH- MENU OK
static const KeyCode TV_SAMSUNG[] = {K(IRP_SAMSUNG, 0x07, 0x02), K(IRP_SAMSUNG, 0x07, 0x0F), K(IRP_SAMSUNG, 0x07, 0x07),
                                     K(IRP_SAMSUNG, 0x07, 0x12), K(IRP_SAMSUNG, 0x07, 0x01), K(IRP_SAMSUNG, 0x07, 0x0B),
                                     K(IRP_SAMSUNG, 0x07, 0x10), K(IRP_SAMSUNG, 0x07, 0x1A), K(IRP_SAMSUNG, 0x07, 0x68)};
static const KeyCode TV_LG[] = {K(IRP_NEC, 0x04, 0x08), K(IRP_NEC, 0x04, 0x09), K(IRP_NEC, 0x04, 0x02),
                                K(IRP_NEC, 0x04, 0x00), K(IRP_NEC, 0x04, 0x0B), K(IRP_NEC, 0x04, 0x03),
                                K(IRP_NEC, 0x04, 0x01), K(IRP_NEC, 0x04, 0x43), K(IRP_NEC, 0x04, 0x44)};
static const KeyCode TV_SONY[] = {K(IRP_SONY12, 1, 0x15), K(IRP_SONY12, 1, 0x14), K(IRP_SONY12, 1, 0x12),
                                  K(IRP_SONY12, 1, 0x10), K(IRP_SONY12, 1, 0x25), K(IRP_SONY12, 1, 0x13),
                                  K(IRP_SONY12, 1, 0x11), K(IRP_SONY12, 1, 0x60), K(IRP_SONY12, 1, 0x65)};
// Panasonic: MENU and OK carry the Kaseikyo id bit (0x40) in the command byte.
static const KeyCode TV_PANASONIC[] = {K(IRP_PANASONIC, 0x008, 0x3D), K(IRP_PANASONIC, 0x008, 0x32), K(IRP_PANASONIC, 0x008, 0x20),
                                       K(IRP_PANASONIC, 0x008, 0x34), K(IRP_PANASONIC, 0x008, 0x05), K(IRP_PANASONIC, 0x008, 0x21),
                                       K(IRP_PANASONIC, 0x008, 0x35), K(IRP_PANASONIC, 0x008, 0x52), K(IRP_PANASONIC, 0x008, 0x49)};
static const KeyCode TV_PHILIPS6[] = {K(IRP_RC6, 0, 0x0C), K(IRP_RC6, 0, 0x0D), K(IRP_RC6, 0, 0x10),
                                      K(IRP_RC6, 0, 0x20), K(IRP_RC6, 0, 0x38), K(IRP_RC6, 0, 0x11),
                                      K(IRP_RC6, 0, 0x21), K(IRP_RC6, 0, 0x54), K(IRP_RC6, 0, 0x5C)};
static const KeyCode TV_PHILIPS5[] = {K(IRP_RC5, 0, 0x0C), K(IRP_RC5, 0, 0x0D), K(IRP_RC5, 0, 0x10),
                                      K(IRP_RC5, 0, 0x20), K(IRP_RC5, 0, 0x38), K(IRP_RC5, 0, 0x11),
                                      K(IRP_RC5, 0, 0x21), K(IRP_RC5, 0, 0x52), K(IRP_RC5, 0, 0x57)};
// TCL Roku TV: no channel, input or menu keys on the remote; MENU = HOME.
static const KeyCode TV_TCL[] = {K(IRP_NECEXT, 0xC7EA, 0x17), K(IRP_NECEXT, 0xC7EA, 0x20), K(IRP_NECEXT, 0xC7EA, 0x0F),
                                 N, N, K(IRP_NECEXT, 0xC7EA, 0x10),
                                 N, K(IRP_NECEXT, 0xC7EA, 0x03), K(IRP_NECEXT, 0xC7EA, 0x2A)};
static const KeyCode TV_HISENSE[] = {K(IRP_NECEXT, 0xBF00, 0x0D), K(IRP_NECEXT, 0xBF00, 0x0E), K(IRP_NECEXT, 0xBF00, 0x44),
                                     K(IRP_NECEXT, 0xBF00, 0x4A), K(IRP_NECEXT, 0xBF00, 0x12), K(IRP_NECEXT, 0xBF00, 0x43),
                                     K(IRP_NECEXT, 0xBF00, 0x4B), K(IRP_NECEXT, 0xBF00, 0x14), K(IRP_NECEXT, 0xBF00, 0x15)};
static const KeyCode TV_HISENSE2[] = {K(IRP_NEC, 0x04, 0x08), K(IRP_NEC, 0x04, 0x09), K(IRP_NEC, 0x04, 0x02),
                                      K(IRP_NEC, 0x04, 0x00), K(IRP_NEC, 0x04, 0x0B), K(IRP_NEC, 0x04, 0x03),
                                      K(IRP_NEC, 0x04, 0x01), K(IRP_NEC, 0x04, 0x43), K(IRP_NEC, 0x04, 0x5A)};
static const KeyCode TV_SHARP[] = {K(IRP_NECEXT, 0x7F00, 0x0A), K(IRP_NECEXT, 0x7F00, 0x50), K(IRP_NECEXT, 0x7F00, 0x1E),
                                   K(IRP_NECEXT, 0x7F00, 0x1F), K(IRP_NECEXT, 0x7F00, 0x53), K(IRP_NECEXT, 0x7F00, 0x5F),
                                   K(IRP_NECEXT, 0x7F00, 0x5C), K(IRP_NECEXT, 0x7F00, 0x57), K(IRP_NECEXT, 0x7F00, 0x5A)};
static const KeyCode TV_TOSHIBA[] = {K(IRP_NEC, 0x40, 0x12), K(IRP_NEC, 0x40, 0x10), K(IRP_NEC, 0x40, 0x1A),
                                     K(IRP_NEC, 0x40, 0x1B), K(IRP_NEC, 0x40, 0x0F), K(IRP_NEC, 0x40, 0x1E),
                                     K(IRP_NEC, 0x40, 0x1F), K(IRP_NEC, 0x40, 0x5B), K(IRP_NEC, 0x40, 0x21)};
static const KeyCode TV_TOSHIBA2[] = {K(IRP_NECEXT, 0x7D02, 0x46), K(IRP_NECEXT, 0x7D02, 0x4C), K(IRP_NECEXT, 0x7D02, 0x0C),
                                      K(IRP_NECEXT, 0x7D02, 0x0F), N, K(IRP_NECEXT, 0x7D02, 0x19),
                                      K(IRP_NECEXT, 0x7D02, 0x5A), K(IRP_NECEXT, 0x7D02, 0x45), K(IRP_NECEXT, 0x7D02, 0x4A)};
static const KeyCode TV_VIZIO[] = {K(IRP_NEC, 0x04, 0x08), K(IRP_NEC, 0x04, 0x09), K(IRP_NEC, 0x04, 0x02),
                                   K(IRP_NEC, 0x04, 0x00), K(IRP_NEC, 0x04, 0x2F), K(IRP_NEC, 0x04, 0x03),
                                   K(IRP_NEC, 0x04, 0x01), K(IRP_NEC, 0x04, 0x4F), K(IRP_NEC, 0x04, 0x44)};
static const KeyCode TV_INSIGNIA[] = {K(IRP_NECEXT, 0x0586, 0x0F), K(IRP_NECEXT, 0x0586, 0x0E), K(IRP_NECEXT, 0x0586, 0x0C),
                                      K(IRP_NECEXT, 0x0586, 0x0A), K(IRP_NECEXT, 0x0586, 0x1D), K(IRP_NECEXT, 0x0586, 0x0D),
                                      K(IRP_NECEXT, 0x0586, 0x0B), K(IRP_NECEXT, 0x0586, 0x14), K(IRP_NECEXT, 0x0586, 0x18)};

static const Brand TVS[] = {
    {"SAMSUNG", "SAM", TV_SAMSUNG},       {"LG", "LG", TV_LG},
    {"SONY", "SNY", TV_SONY},             {"PANASONIC", "PAN", TV_PANASONIC},
    {"PHILIPS RC6", "PH6", TV_PHILIPS6},  {"PHILIPS RC5", "PH5", TV_PHILIPS5},
    {"TCL ROKU", "TCL", TV_TCL},          {"HISENSE", "HIS", TV_HISENSE},
    {"HISENSE NEC", "HI2", TV_HISENSE2},  {"SHARP AQUOS", "SHP", TV_SHARP},
    {"TOSHIBA", "TOS", TV_TOSHIBA},       {"TOSHIBA 2", "TO2", TV_TOSHIBA2},
    {"VIZIO", "VIZ", TV_VIZIO},           {"INSIGNIA", "INS", TV_INSIGNIA},
};

// order: POWER OFF INPUT BLANK FREEZE. OFF is sent twice (projectors ask to confirm standby).
static const KeyCode PJ_EPSON[] = {K(IRP_NECEXT, 0x5583, 0x90), K(IRP_NECEXT, 0x5583, 0x90), K(IRP_NECEXT, 0x5583, 0x8C),
                                   K(IRP_NECEXT, 0x5583, 0x93), K(IRP_NECEXT, 0x5583, 0x92)};
static const KeyCode PJ_BENQ[] = {K(IRP_NECEXT, 0x3000, 0x4F), K(IRP_NECEXT, 0x3000, 0x4E), K(IRP_NECEXT, 0x3000, 0x04),
                                  K(IRP_NECEXT, 0x3000, 0x07), K(IRP_NECEXT, 0x3000, 0x03)};
static const KeyCode PJ_OPTOMA[] = {K(IRP_NEC, 0x32, 0x02), K(IRP_NEC, 0x32, 0x2E), K(IRP_NEC, 0x32, 0x18), N, N};
static const KeyCode PJ_NEC[] = {K(IRP_NEC48, 0xE918, 0x08), K(IRP_NEC48, 0xE918, 0x14), K(IRP_NEC48, 0xE918, 0x4D),
                                 K(IRP_NEC48, 0xE918, 0x47), K(IRP_NEC48, 0xE918, 0x4C)};
static const KeyCode PJ_VIEWSONIC[] = {K(IRP_NECEXT, 0xF483, 0x4F), K(IRP_NECEXT, 0xF483, 0x4E), K(IRP_NECEXT, 0xF483, 0x40),
                                       K(IRP_NECEXT, 0xF483, 0x07), K(IRP_NECEXT, 0xF483, 0x03)};
static const Brand PJS[] = {
    {"EPSON", "EPS", PJ_EPSON}, {"BENQ", "BNQ", PJ_BENQ}, {"OPTOMA", "OPT", PJ_OPTOMA},
    {"NEC", "NEC", PJ_NEC},     {"VIEWSONIC", "VSN", PJ_VIEWSONIC},
};

int ir_tv_count() { return sizeof TVS / sizeof TVS[0]; }
const Brand& ir_tv(int i) { return TVS[(i >= 0 && i < ir_tv_count()) ? i : 0]; }
int ir_pj_count() { return sizeof PJS / sizeof PJS[0]; }
const Brand& ir_pj(int i) { return PJS[(i >= 0 && i < ir_pj_count()) ? i : 0]; }

static int find(const char* const* names, int n, const char* s) {
    for (int i = 0; i < n; i++) if (!strcasecmp(names[i], s)) return i;
    return -1;
}
int ir_tv_key(const char* s) { return find(TV_KEY_NAMES, TK_COUNT, s); }
int ir_pj_key(const char* s) { return find(PJ_KEY_NAMES, PK_COUNT, s); }
bool ir_key_code(const KeyCode& k, IrCode& out) {
    if (k.proto == IRP_RAW) return false;
    out.proto = k.proto; out.addr = k.addr; out.cmd = k.cmd;
    return true;
}
