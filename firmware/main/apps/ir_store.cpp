// IR persistence: rooms (cfg "ir_rooms" = comma list, "ir_room" = active index), per-room ints
// ("ir<kind><idx>"), learned codes in /fs/ir/<ROOM>/<NAME>.ir and macros in /fs/ir/macros.txt.
#include "ir_core.h"
#include "sys.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef IR_FS
#define IR_FS "/fs/ir"   // overridable for host tests
#endif

const char* const IR_PRESET_NAMES[] = {"POWER", "VOL+", "VOL-", "MUTE", "CH+", "CH-", "INPUT", "MENU", "OK",
                                       "UP", "DOWN", "LEFT", "RIGHT", "BACK", "HOME", "PLAY", "PAUSE", "STOP",
                                       "ON", "OFF", "BLANK", "MODE", "FAN", "TEMP+", "TEMP-", "LIGHT", "KEY 1",
                                       "KEY 2", "KEY 3", "KEY 4"};
const int IR_PRESET_COUNT = sizeof IR_PRESET_NAMES / sizeof IR_PRESET_NAMES[0];

// ---------------- rooms ----------------
void ir_room_sanitize(const char* in, char* out) {
    int k = 0;
    for (; *in && k < IR_ROOM_LEN - 1; in++) {
        char c = (char)toupper((unsigned char)*in);
        if (c == '_') c = ' ';
        if (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '+') {
            if (c == ' ' && (k == 0 || out[k - 1] == ' ')) continue;
            out[k++] = c;
        }
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

int ir_rooms(char names[][IR_ROOM_LEN]) {
    char buf[IR_MAX_ROOMS * IR_ROOM_LEN + 8];
    if (!cfg_get("ir_rooms", buf, sizeof buf) || !buf[0]) strcpy(buf, "HOME");
    int n = 0;
    char* save = nullptr;
    for (char* t = strtok_r(buf, ",", &save); t && n < IR_MAX_ROOMS; t = strtok_r(nullptr, ",", &save)) {
        ir_room_sanitize(t, names[n]);
        if (names[n][0]) n++;
    }
    if (!n) { strcpy(names[0], "HOME"); n = 1; }
    return n;
}
static void rooms_save(char names[][IR_ROOM_LEN], int n) {
    char buf[IR_MAX_ROOMS * IR_ROOM_LEN + 8] = "";
    for (int i = 0; i < n; i++) { if (i) strlcat(buf, ",", sizeof buf); strlcat(buf, names[i], sizeof buf); }
    cfg_set("ir_rooms", buf);
}
int ir_room_active() {
    char names[IR_MAX_ROOMS][IR_ROOM_LEN];
    int n = ir_rooms(names), a = cfg_get_int("ir_room", 0);
    return (a >= 0 && a < n) ? a : 0;
}
void ir_room_set_active(int i) { cfg_set_int("ir_room", i); }
const char* ir_room_name() {
    static char names[IR_MAX_ROOMS][IR_ROOM_LEN];
    ir_rooms(names);
    return names[ir_room_active()];
}
bool ir_room_add(const char* name) {
    char names[IR_MAX_ROOMS][IR_ROOM_LEN], s[IR_ROOM_LEN];
    int n = ir_rooms(names);
    ir_room_sanitize(name, s);
    if (!s[0] || n >= IR_MAX_ROOMS) return false;
    for (int i = 0; i < n; i++) if (!strcmp(names[i], s)) return false;
    strcpy(names[n++], s);
    rooms_save(names, n);
    char dir[96]; snprintf(dir, sizeof dir, IR_FS "/%s", s);
    mkdir(IR_FS, 0775); mkdir(dir, 0775);
    return true;
}
static void key_for(char* k, const char* kind, int idx) { snprintf(k, 16, "ir%s%d", kind, idx); }
bool ir_room_remove(int idx) {
    char names[IR_MAX_ROOMS][IR_ROOM_LEN];
    int n = ir_rooms(names);
    if (n <= 1 || idx < 0 || idx >= n) return false;
    // shift per-room settings down so indices stay aligned with the list
    static const char* kinds[] = {"tv", "pj", "ac"};
    for (const char* kd : kinds) {
        char k[16], k2[16];
        for (int i = idx; i < n - 1; i++) {
            key_for(k, kd, i); key_for(k2, kd, i + 1);
            int v = cfg_get_int(k2, -1);
            if (v < 0) cfg_erase(k); else cfg_set_int(k, v);
        }
        key_for(k, kd, n - 1); cfg_erase(k);
    }
    for (int i = idx; i < n - 1; i++) strcpy(names[i], names[i + 1]);
    n--;
    rooms_save(names, n);
    int a = cfg_get_int("ir_room", 0);
    if (a == idx) a = 0; else if (a > idx) a--;
    cfg_set_int("ir_room", a);
    return true;   // the room's code files are kept on flash (re-adding the room restores them)
}
int ir_room_cfg(const char* kind, int def) { char k[16]; key_for(k, kind, ir_room_active()); return cfg_get_int(k, def); }
void ir_room_cfg_set(const char* kind, int v) { char k[16]; key_for(k, kind, ir_room_active()); cfg_set_int(k, v); }

// ---------------- codes ----------------
static void room_dir(char* out, size_t len) {
    snprintf(out, len, IR_FS "/%s", ir_room_name());
    mkdir(IR_FS, 0775);
    mkdir(out, 0775);
}
static bool name_ok(const char* n) { return n && n[0] && !strchr(n, '/') && strlen(n) < IR_NAME_LEN; }
static void code_path(char* out, size_t len, const char* name) {
    char d[96]; room_dir(d, sizeof d);
    snprintf(out, len, "%s/%s.ir", d, name);
}

int ir_code_list(char names[][IR_NAME_LEN], int max) {
    char d[96]; room_dir(d, sizeof d);
    DIR* dp = opendir(d);
    if (!dp) return 0;
    int n = 0; struct dirent* e;
    while ((e = readdir(dp)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 4 || strcmp(e->d_name + l - 3, ".ir") || l - 3 >= IR_NAME_LEN) continue;
        memcpy(names[n], e->d_name, l - 3); names[n][l - 3] = 0; n++;
    }
    closedir(dp);
    // sort: presets in their natural order first, then alphabetical
    auto rank = [](const char* s) { for (int i = 0; i < IR_PRESET_COUNT; i++) if (!strcmp(s, IR_PRESET_NAMES[i])) return i; return 1000; };
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--) {
            int ra = rank(names[j - 1]), rb = rank(names[j]);
            if (ra > rb || (ra == rb && strcmp(names[j - 1], names[j]) > 0)) {
                char t[IR_NAME_LEN]; strcpy(t, names[j]); strcpy(names[j], names[j - 1]); strcpy(names[j - 1], t);
            } else break;
        }
    return n;
}

bool ir_code_save(const char* name, const IrCode& c, const int32_t* raw, int n, int khz) {
    if (!name_ok(name)) return false;
    char p[128]; code_path(p, sizeof p, name);
    FILE* f = fopen(p, "w");
    if (!f) return false;
    if (c.proto != IRP_RAW && c.proto < IRP_PDIST) {
        fprintf(f, "proto=%s\naddr=0x%lX\ncmd=0x%lX\n", ir_proto_name(c.proto), (unsigned long)c.addr, (unsigned long)c.cmd);
    } else {
        fprintf(f, "proto=RAW\nkhz=%d\nus=", khz > 0 ? khz : 38);
        for (int i = 0; i < n; i++) fprintf(f, i ? ",%ld" : "%ld", (long)raw[i]);
        fprintf(f, "\n");
    }
    fclose(f);
    return true;
}

static long read_num(FILE* f, int* ch) {
    // skips to the next number; returns it and the char that ended it
    int c = fgetc(f);
    while (c != EOF && c != '-' && !isdigit(c) && c != '\n') c = fgetc(f);
    if (c == EOF || c == '\n') { *ch = c; return 0; }
    bool neg = c == '-'; long v = 0;
    if (neg) c = fgetc(f);
    while (c != EOF && isdigit(c)) { v = v * 10 + (c - '0'); c = fgetc(f); }
    *ch = c;
    return neg ? -v : v;
}

bool ir_code_load(const char* name, IrFrame& fr, IrCode* out) {
    if (!name_ok(name)) return false;
    char p[128]; code_path(p, sizeof p, name);
    FILE* f = fopen(p, "r");
    if (!f) return false;
    IrCode c{IRP_RAW, 0, 0};
    int khz = 38;
    bool raw = false, have_us = false;
    char key[12]; int k = 0, ch;
    fr.n = 0;
    while ((ch = fgetc(f)) != EOF) {
        if (ch == '\n' || ch == '\r') { k = 0; continue; }
        if (ch != '=') { if (k < 11) key[k++] = (char)ch; continue; }
        key[k] = 0; k = 0;
        if (!strcmp(key, "us")) {
            have_us = true;
            int end = 0;
            while (fr.n < IR_MAX_DUR) {
                long v = read_num(f, &end);
                if (v) {
                    // unsigned lists alternate mark/space
                    if (v > 0 && fr.n && fr.d[fr.n - 1] > 0) v = -v;
                    fr.d[fr.n++] = (int32_t)v;
                }
                if (end != ',') break;
            }
            continue;
        }
        char val[24]; int vk = 0;
        while ((ch = fgetc(f)) != EOF && ch != '\n' && ch != '\r') if (vk < 23) val[vk++] = (char)ch;
        val[vk] = 0;
        if (!strcmp(key, "proto")) { int pr = ir_proto_parse(val); raw = pr <= 0; c.proto = pr > 0 ? (uint8_t)pr : (uint8_t)IRP_RAW; }
        else if (!strcmp(key, "addr")) c.addr = strtoul(val, nullptr, 0);
        else if (!strcmp(key, "cmd")) c.cmd = strtoul(val, nullptr, 0);
        else if (!strcmp(key, "khz")) khz = atoi(val);
    }
    fclose(f);
    if (out) *out = c;
    if (raw) { fr.khz = (uint16_t)khz; return have_us && fr.n > 0; }
    return ir_encode(c, fr);
}
bool ir_code_remove(const char* name) {
    if (!name_ok(name)) return false;
    char p[128]; code_path(p, sizeof p, name);
    return unlink(p) == 0;
}
const char* ir_code_proto(const char* name) {
    static char out[12];
    char p[128]; code_path(p, sizeof p, name);
    FILE* f = fopen(p, "r");
    strcpy(out, "?");
    if (!f) return out;
    char line[40];
    if (fgets(line, sizeof line, f) && !strncmp(line, "proto=", 6)) {
        strlcpy(out, line + 6, sizeof out);
        out[strcspn(out, "\r\n")] = 0;
        if (!strcmp(out, "PANASONIC")) strcpy(out, "PANA");
        if (!strcmp(out, "SAMSUNG")) strcpy(out, "SAMS");
    }
    fclose(f);
    return out;
}

// ---------------- macros ----------------
static const char* MACRO_FILE = IR_FS "/macros.txt";
static const char* MACRO_DEFAULTS =
    "TV ON: tv POWER; wait 3000; tv INPUT; tv VOL- x3\n"
    "QUIET: tv VOL- x5\n"
    "MOVIE: tv POWER; wait 2000; pj POWER\n";

static void macros_ensure() {
    struct stat st;
    if (stat(MACRO_FILE, &st) == 0) return;
    mkdir(IR_FS, 0775);
    FILE* f = fopen(MACRO_FILE, "w");
    if (f) { fputs(MACRO_DEFAULTS, f); fclose(f); }
}

int ir_macro_list(char names[][IR_NAME_LEN], char bodies[][IR_MACRO_LEN], int max) {
    macros_ensure();
    FILE* f = fopen(MACRO_FILE, "r");
    if (!f) return 0;
    char line[IR_NAME_LEN + IR_MACRO_LEN + 8];
    int n = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char* colon = strchr(line, ':');
        if (!colon || line[0] == '#') continue;
        *colon = 0;
        char nm[IR_ROOM_LEN];
        ir_room_sanitize(line, nm);
        if (!nm[0]) continue;
        strlcpy(names[n], nm, IR_NAME_LEN);
        const char* b = colon + 1; while (*b == ' ') b++;
        strlcpy(bodies[n], b, IR_MACRO_LEN);
        n++;
    }
    fclose(f);
    return n;
}
static bool macros_write(char names[][IR_NAME_LEN], char bodies[][IR_MACRO_LEN], int n) {
    FILE* f = fopen(MACRO_FILE, "w");
    if (!f) return false;
    for (int i = 0; i < n; i++) fprintf(f, "%s: %s\n", names[i], bodies[i]);
    fclose(f);
    return true;
}
bool ir_macro_add(const char* name, const char* body) {
    static char names[IR_MAX_MACROS][IR_NAME_LEN], bodies[IR_MAX_MACROS][IR_MACRO_LEN];
    char nm[IR_ROOM_LEN]; ir_room_sanitize(name, nm);
    if (!nm[0]) return false;
    MacroStep tmp[24];
    if (ir_macro_steps(body, tmp, 24) <= 0) return false;
    int n = ir_macro_list(names, bodies, IR_MAX_MACROS), i = 0;
    for (; i < n; i++) if (!strcmp(names[i], nm)) break;
    if (i == n) { if (n >= IR_MAX_MACROS) return false; n++; }
    strlcpy(names[i], nm, IR_NAME_LEN);
    strlcpy(bodies[i], body, IR_MACRO_LEN);
    return macros_write(names, bodies, n);
}
bool ir_macro_remove(const char* name) {
    static char names[IR_MAX_MACROS][IR_NAME_LEN], bodies[IR_MAX_MACROS][IR_MACRO_LEN];
    char nm[IR_ROOM_LEN]; ir_room_sanitize(name, nm);
    int n = ir_macro_list(names, bodies, IR_MAX_MACROS), i = 0;
    for (; i < n; i++) if (!strcmp(names[i], nm)) break;
    if (i == n) return false;
    for (; i < n - 1; i++) { strcpy(names[i], names[i + 1]); strcpy(bodies[i], bodies[i + 1]); }
    return macros_write(names, bodies, n - 1);
}

bool ir_macro_parse_step(const char* s, MacroStep& o) {
    while (*s == ' ') s++;
    char w[12] = ""; int k = 0;
    while (*s && *s != ' ' && k < 11) w[k++] = (char)tolower((unsigned char)*s++);
    w[k] = 0;
    while (*s == ' ') s++;
    o = MacroStep(); o.count = 1;
    if (!strcmp(w, "wait")) {
        o.kind = 'w';
        int v = atoi(s);
        if (v <= 0) return false;
        o.wait_ms = v > 60000 ? 60000 : v;
        return true;
    }
    if (!strcmp(w, "tv")) o.kind = 't';
    else if (!strcmp(w, "pj") || !strcmp(w, "proj")) o.kind = 'p';
    else if (!strcmp(w, "code")) o.kind = 'c';
    else return false;
    // argument, optionally followed by " xN"
    char arg[IR_NAME_LEN + 8]; strlcpy(arg, s, sizeof arg);
    int len = (int)strlen(arg);
    while (len && arg[len - 1] == ' ') arg[--len] = 0;
    char* x = strrchr(arg, ' ');
    if (x && (x[1] == 'x' || x[1] == 'X') && isdigit((unsigned char)x[2])) {
        o.count = atoi(x + 2);
        if (o.count < 1) o.count = 1;
        if (o.count > 20) o.count = 20;
        *x = 0;
    }
    for (char* c = arg; *c; c++) *c = (char)toupper((unsigned char)*c);
    if (!arg[0]) return false;
    if (o.kind == 't' && ir_tv_key(arg) < 0) return false;
    if (o.kind == 'p' && ir_pj_key(arg) < 0) return false;
    strlcpy(o.arg, arg, sizeof o.arg);
    return true;
}
int ir_macro_steps(const char* body, MacroStep* out, int max) {
    char buf[IR_MACRO_LEN]; strlcpy(buf, body, sizeof buf);
    int n = 0; char* save = nullptr;
    for (char* t = strtok_r(buf, ";", &save); t && n < max; t = strtok_r(nullptr, ";", &save)) {
        while (*t == ' ') t++;
        if (!*t) continue;
        if (!ir_macro_parse_step(t, out[n])) return -1;
        n++;
    }
    return n;
}
bool ir_macro_send(const MacroStep& s, char* err, int errlen) {
    IrCode c;
    if (s.kind == 't') {
        const Brand& b = ir_tv(ir_room_cfg("tv", 0));
        if (!ir_key_code(b.keys[ir_tv_key(s.arg)], c)) { snprintf(err, errlen, "NO %s CODE", s.arg); return false; }
        return ir_send_code(c);
    }
    if (s.kind == 'p') {
        const Brand& b = ir_pj(ir_room_cfg("pj", 0));
        if (!ir_key_code(b.keys[ir_pj_key(s.arg)], c)) { snprintf(err, errlen, "NO %s CODE", s.arg); return false; }
        return ir_send_code(c);
    }
    if (s.kind == 'c') {
        static IrFrame f;
        if (!ir_code_load(s.arg, f, &c)) { snprintf(err, errlen, "NO CODE %s", s.arg); return false; }
        return ir_send_frame(f);
    }
    return false;
}
