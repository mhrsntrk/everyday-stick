// Pure helpers for the FILES app (no IDF/LVGL deps, host-testable).
#pragma once
#include <stddef.h>
#include <string.h>

// True if p names something under /fs: exactly "/fs" (only when allow_root) or "/fs/<...>", with no
// "." or ".." component and no empty component ("//"). A single trailing '/' is allowed.
static inline bool fsu_path_ok(const char* p, bool allow_root) {
    if (!p || strncmp(p, "/fs", 3) != 0) return false;
    if (p[3] == 0 || (p[3] == '/' && p[4] == 0)) return allow_root;
    if (p[3] != '/') return false;
    const char* c = p + 4;
    while (*c) {
        const char* e = strchr(c, '/');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if (n == 0) return false;                       // "//"
        if ((n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return false;
        if (!e) break;
        if (e[1] == 0) break;                           // trailing slash
        c = e + 1;
    }
    return true;
}

// Copy with bytes outside 0x20..0x7E replaced by '?', bounded.
static inline void fsu_clean(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        dst[i] = (ch < 0x20 || ch > 0x7E) ? '?' : (char)ch;
    }
    dst[i] = 0;
}

// Wrap text into lines of at most 18 chars. '\n' breaks, '\r' is dropped, '\t' becomes a space,
// other bytes outside 0x20..0x7E become '?'. Returns the number of lines (<= max).
#define FSU_COLS 18
static inline int fsu_wrap(const char* buf, size_t n, char (*lines)[FSU_COLS + 1], int max) {
    if (max <= 0) return 0;
    int ln = 0, col = 0;
    lines[0][0] = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)buf[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (++ln >= max) return max;
            lines[ln][0] = 0; col = 0;
            continue;
        }
        if (col >= FSU_COLS) {
            if (++ln >= max) return max;
            lines[ln][0] = 0; col = 0;
        }
        if (ch == '\t') ch = ' ';
        lines[ln][col++] = (ch < 0x20 || ch > 0x7E) ? '?' : (char)ch;
        lines[ln][col] = 0;
    }
    return (col == 0 && ln > 0) ? ln : ln + 1;   // a trailing newline adds no empty line
}
