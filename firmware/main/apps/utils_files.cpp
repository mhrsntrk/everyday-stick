// 07 UTILS > FILES: browse the LittleFS partition at /fs, file info, small text preview, delete.
// CLI: `fs ls [dir]`, `fs rm <path>` (paths must stay under /fs).
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "fs_util.h"
#include "memo.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#define FB_MOD 7
#define FB_MAX 64
#define FB_ROWS 7
#define FB_TEXT_MAX 4096
#define FB_TLINES 64

struct FEnt { char name[64]; bool dir; uint32_t size; };
static FEnt fb_ents[FB_MAX];
static int fb_n, fb_skipped, fb_sel, fb_top;
static char fb_cwd[160] = "/fs";
enum FbView : uint8_t { FV_LIST, FV_INFO, FV_TEXT };
static FbView fb_view;
static bool fb_confirm;
static lv_obj_t* fb_body;
static volatile bool fb_reload;               // set by `fs rm` from the CLI
static char fb_lines[FB_TLINES][FSU_COLS + 1];
static int fb_nlines, fb_ltop;
static char fb_tbuf[FB_TEXT_MAX];
static char fb_note[10];                      // title sub override, <= 9 chars (clears "FILES")
static size_t fb_tot, fb_used;               // cached per load_dir()

static bool at_root() { return strcmp(fb_cwd, "/fs") == 0; }
static int rows_total() { return fb_n + (at_root() ? 0 : 1); }
// Row index -> entry index (-1 = ".." row)
static int row_ent(int row) { return at_root() ? row : row - 1; }

static bool join(char* out, size_t cap, const char* dir, const char* name) {
    int r = snprintf(out, cap, "%s/%s", dir, name);
    return r > 0 && (size_t)r < cap;
}

static const char* size_str(uint32_t b) {
    if (b < 10240) return fmt("%.1f KB", b / 1024.0f);
    return fmt("%lu KB", (unsigned long)((b + 1023) / 1024));
}
static const char* short_k(size_t b) {
    if (b < 1000 * 1024) return fmt("%uK", (unsigned)((b + 1023) / 1024));
    return fmt("%.1fM", b / 1048576.0f);
}
static const char* title_sub() {
    size_t tot = fb_tot, used = fb_used;
    char u[8], f[8];
    snprintf(u, sizeof u, "%s", short_k(used));
    snprintf(f, sizeof f, "%s", short_k(tot > used ? tot - used : 0));
    return fmt("%s/%s", u, f);
}

static bool is_text_name(const char* n) {
    const char* dot = strrchr(n, '.');
    return dot && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".ir") || !strcasecmp(dot, ".json"));
}

static bool ent_less(const FEnt& a, const FEnt& b) {
    if (a.dir != b.dir) return a.dir;
    return strcasecmp(a.name, b.name) < 0;
}

static void load_dir() {
    fb_n = 0; fb_skipped = 0;
    fb_tot = fs_total(); fb_used = fs_used();
    DIR* d = opendir(fb_cwd);
    if (!d) return;
    struct dirent* e;
    char p[256];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strlen(e->d_name) >= sizeof fb_ents[0].name || fb_n >= FB_MAX || !join(p, sizeof p, fb_cwd, e->d_name)) { fb_skipped++; continue; }
        FEnt f = {};
        strlcpy(f.name, e->d_name, sizeof f.name);
        struct stat st;
        if (!stat(p, &st)) { f.dir = S_ISDIR(st.st_mode); f.size = f.dir ? 0 : (uint32_t)st.st_size; }
        else f.dir = e->d_type == DT_DIR;
        int pos = fb_n;   // insertion sort: dirs first, then name
        while (pos > 0 && ent_less(f, fb_ents[pos - 1])) { fb_ents[pos] = fb_ents[pos - 1]; pos--; }
        fb_ents[pos] = f;
        fb_n++;
    }
    closedir(d);
}

static const FEnt* sel_ent() {
    int i = row_ent(fb_sel);
    return (i >= 0 && i < fb_n) ? &fb_ents[i] : nullptr;
}
static bool sel_path(char* out, size_t cap) {
    const FEnt* f = sel_ent();
    return f && join(out, cap, fb_cwd, f->name);
}

static void set_keys() {
    if (fb_confirm) { ui_keys("DELETE", true, "CANCEL", false); return; }
    if (fb_view == FV_LIST) {
        const FEnt* f = sel_ent();
        ui_keys(!f || f->dir ? "OPEN" : "INFO", false, "NEXT", false);
    } else if (fb_view == FV_TEXT) ui_keys("CLOSE", false, fb_nlines > 12 ? "PAGE" : "", false);
    else ui_keys("CLOSE", false, "", false);
}

static void render_confirm() {
    const FEnt* f = sel_ent();
    char nm[19];
    fsu_clean(nm, sizeof nm, f ? f->name : "");
    ui_text(fb_body, 4, 8, "DELETE?", S22, P.ink);
    ui_text(fb_body, 4, 38, nm, S11, P.ink);
    if (f) ui_text(fb_body, 4, 52, size_str(f->size), S11, P.soft);
    ui_dash(fb_body, 4, 70, SCR_W - 8);
    ui_text(fb_body, 4, 78, "HOLD A AGAIN TO", S11, P.soft);
    ui_text(fb_body, 4, 91, "DELETE FOR GOOD.", S11, P.soft);
    ui_text(fb_body, 4, 104, "TAP B TO CANCEL.", S11, P.soft);
}

static void render_list() {
    char path[19];
    size_t L = strlen(fb_cwd);
    if (L <= 18) fsu_clean(path, sizeof path, fb_cwd);
    else { char tail[17]; fsu_clean(tail, sizeof tail, fb_cwd + L - 16); snprintf(path, sizeof path, "..%s", tail); }
    ui_text(fb_body, 4, 3, path, S11, P.soft);
    if (fb_skipped) ui_text_r(fb_body, SCR_W - 4, 3, fmt("+%d", fb_skipped), S11, P.soft);
    ui_hline(fb_body, 0, 17, SCR_W, P.ink);
    int n = rows_total();
    if (!n) { ui_text(fb_body, 4, 26, "EMPTY", S11, P.soft); return; }
    if (fb_sel >= n) fb_sel = n - 1;
    if (fb_sel < 0) fb_sel = 0;
    if (fb_sel < fb_top) fb_top = fb_sel;
    if (fb_sel >= fb_top + FB_ROWS) fb_top = fb_sel - FB_ROWS + 1;
    for (int i = 0; i < FB_ROWS && fb_top + i < n; i++) {
        int row = fb_top + i;
        bool sel = row == fb_sel;
        lv_obj_t* r = ui_rect(fb_body, 0, 18 + i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        int ei = row_ent(row);
        if (ei < 0) {
            ui_text(r, 4, 2, "..", S11, ink);
            ui_text(r, 4, 13, "UP ONE LEVEL", S11, soft);
            continue;
        }
        const FEnt& f = fb_ents[ei];
        char nm[19];
        fsu_clean(nm, f.dir ? 18 : 19, f.name);           // dirs keep a column for the '/'
        ui_text(r, 4, 2, f.dir ? fmt("%s/", nm) : nm, S11, ink);
        ui_text(r, 4, 13, f.dir ? "DIR" : size_str(f.size), S11, soft);
    }
    if (n > FB_ROWS) {
        int hh = FB_ROWS * 24, th = hh * FB_ROWS / n; if (th < 6) th = 6;
        ui_rect(fb_body, SCR_W - 2, 18 + (hh - th) * fb_top / (n - FB_ROWS), 2, th, P.ink);
    }
}

static const char* mtime_str(time_t t, bool with_year) {
    if (t < 1577836800) return "--";               // before 2020: clock was not set when written
    t += (time_t)tz_offset_min() * 60;
    struct tm tm; gmtime_r(&t, &tm);
    if (with_year) return fmt("%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    return fmt("%02d-%02d %02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
}

static void render_info() {
    const FEnt* f = sel_ent();
    char p[256];
    struct stat st = {};
    bool ok = f && sel_path(p, sizeof p) && !stat(p, &st);
    char nm[64];
    fsu_clean(nm, sizeof nm, f ? f->name : "");
    ui_text(fb_body, 4, 6, "NAME", S11, P.soft);
    ui_text(fb_body, 4, 20, fmt("%.18s", nm), S11, P.ink);
    if (strlen(nm) > 18) ui_text(fb_body, 4, 33, fmt("%.18s", nm + 18), S11, P.ink);
    ui_dash(fb_body, 4, 50, SCR_W - 8);
    ui_text(fb_body, 4, 58, "SIZE", S11, P.soft);
    ui_text_r(fb_body, SCR_W - 4, 58, ok ? fmt("%ld B", (long)st.st_size) : "--", S11, P.ink);
    ui_text(fb_body, 4, 73, "KB", S11, P.soft);
    ui_text_r(fb_body, SCR_W - 4, 73, ok ? size_str((uint32_t)st.st_size) : "--", S11, P.ink);
    ui_text(fb_body, 4, 88, "MODIFIED", S11, P.soft);
    ui_text_r(fb_body, SCR_W - 4, 103, ok ? mtime_str(st.st_mtime, true) : "--", S11, P.ink);
    ui_text(fb_body, 4, 118, "TYPE", S11, P.soft);
    ui_text_r(fb_body, SCR_W - 4, 118, f && is_text_name(f->name) ? (st.st_size < FB_TEXT_MAX ? "TEXT" : "TEXT >4K") : "BINARY", S11, P.ink);
    ui_text(fb_body, 4, 150, "HOLD A: DELETE", S11, P.soft);
}

static void render_text() {
    const FEnt* f = sel_ent();
    char nm[19];
    fsu_clean(nm, sizeof nm, f ? f->name : "");
    ui_text(fb_body, 4, 2, nm, S11, P.soft);
    char p[256]; struct stat st = {};
    if (f && sel_path(p, sizeof p) && !stat(p, &st)) {
        const char* sz = size_str((uint32_t)st.st_size);
        ui_text(fb_body, 4, 14, sz, S11, P.soft);
        ui_text_r(fb_body, SCR_W - 4, 14, mtime_str(st.st_mtime, false), S11, P.soft);
    }
    ui_dash(fb_body, 4, 28, SCR_W - 8);
    for (int i = 0; i < 12 && fb_ltop + i < fb_nlines; i++) ui_text(fb_body, 4, 33 + i * 13, fb_lines[fb_ltop + i], S11, P.ink);
    if (fb_nlines > 12) ui_title_sub(fmt("L%d/%d", fb_ltop + 1, fb_nlines));
}

static void render() {
    if (!fb_body) return;
    lv_obj_clean(fb_body);
    ui_title_sub(fb_note[0] ? fb_note : title_sub());
    if (fb_confirm) render_confirm();
    else if (fb_view == FV_LIST) render_list();
    else if (fb_view == FV_INFO) render_info();
    else render_text();
    set_keys();
}

static bool open_text() {
    char p[256];
    if (!sel_path(p, sizeof p)) return false;
    FILE* fp = fopen(p, "rb");
    if (!fp) return false;
    size_t n = fread(fb_tbuf, 1, sizeof fb_tbuf, fp);
    fclose(fp);
    fb_nlines = fsu_wrap(fb_tbuf, n, fb_lines, FB_TLINES);
    fb_ltop = 0;
    return true;
}

static void enter_dir(const char* name) {
    char np[sizeof fb_cwd];
    if (!join(np, sizeof np, fb_cwd, name) || !fsu_path_ok(np, false)) { strlcpy(fb_note, "TOO DEEP", sizeof fb_note); return; }
    strlcpy(fb_cwd, np, sizeof fb_cwd);
    fb_sel = fb_top = 0;
    load_dir();
}
static void go_up() {
    if (at_root()) return;
    char* s = strrchr(fb_cwd, '/');
    if (s && s != fb_cwd) *s = 0;
    if (!fsu_path_ok(fb_cwd, true)) strlcpy(fb_cwd, "/fs", sizeof fb_cwd);
    fb_sel = fb_top = 0;
    load_dir();
}

static void do_delete() {
    char p[256];
    bool ok = sel_path(p, sizeof p) && fsu_path_ok(p, false);
    struct stat st;
    ok = ok && !stat(p, &st) && S_ISREG(st.st_mode) && unlink(p) == 0;
    char clean[256]; fsu_clean(clean, sizeof clean, p);
    printf("#EVT utils.files rm %s %s\n", clean, ok ? "ok" : "fail");
    strlcpy(fb_note, ok ? "DELETED" : "RM FAILED", sizeof fb_note);
    if (ok) memo_refresh_queue();   // MEMO caches its queue count and free space
    fb_confirm = false;
    fb_view = FV_LIST;
    load_dir();
}

static void enter(lv_obj_t* root) {
    ui_title(root, FB_MOD, "FILES", "");
    fb_body = ui_body(root);
    if (!fsu_path_ok(fb_cwd, true)) strlcpy(fb_cwd, "/fs", sizeof fb_cwd);
    fb_view = FV_LIST; fb_confirm = false; fb_note[0] = 0;
    load_dir();
    render();
}
static void leave() { fb_body = nullptr; fb_confirm = false; fb_view = FV_LIST; }
static void tick(uint32_t) {
    if (fb_reload) { fb_reload = false; if (fb_view == FV_LIST && !fb_confirm) { load_dir(); render(); } }
}
static bool key(Key k) {
    if (k == K_A_UP) return true;
    bool had_note = fb_note[0] != 0;
    fb_note[0] = 0;
    if (fb_confirm) {
        if (k == K_A_HOLD) { do_delete(); render(); }
        else if (k == K_B_TAP) { fb_confirm = false; render(); }
        else if (had_note) render();
        return k != K_B_HOLD && k != K_B_UP;
    }
    if (k == K_A_HOLD) {
        const FEnt* f = sel_ent();
        if (f && !f->dir) fb_confirm = true;
        else strlcpy(fb_note, "FILE ONLY", sizeof fb_note);
        render();
        return true;
    }
    if (fb_view == FV_LIST) {
        int n = rows_total();
        if ((k == K_B_TAP) && n) { fb_sel = (fb_sel + 1) % n; render(); return true; }
        if (k == K_A_TAP) {
            int ei = row_ent(fb_sel);
            if (ei < 0 && !at_root()) go_up();
            else if (ei >= 0 && ei < fb_n) {
                const FEnt& f = fb_ents[ei];
                if (f.dir) enter_dir(f.name);
                else if (is_text_name(f.name) && f.size < FB_TEXT_MAX && open_text()) fb_view = FV_TEXT;
                else fb_view = FV_INFO;
            }
            render();
            return true;
        }
        if (had_note) render();
        return false;
    }
    // INFO / TEXT
    if (k == K_A_TAP) { fb_view = FV_LIST; render(); return true; }
    if (fb_view == FV_TEXT && fb_nlines > 12) {
        if (k == K_B_TAP) { fb_ltop = fb_ltop + 12 < fb_nlines ? fb_ltop + 12 : 0; render(); return true; }
    }
    if (had_note) render();
    return k == K_B_TAP;
}
static const App UAPP_FILES = {"utils.files", "FILES", FB_MOD, enter, leave, key, tick, false, 500};

// ---------------- CLI ----------------
static void join_args(char* out, size_t cap, int argc, char** argv, int from) {
    out[0] = 0;
    for (int i = from; i < argc; i++) { if (i > from) strlcat(out, " ", cap); strlcat(out, argv[i], cap); }
}
static void c_fs(int argc, char** argv) {
    char p[200], clean[200];
    if (argc >= 2 && !strcmp(argv[1], "ls")) {
        if (argc >= 3) join_args(p, sizeof p, argc, argv, 2); else strlcpy(p, "/fs", sizeof p);
        size_t L = strlen(p);
        if (L > 3 && p[L - 1] == '/') p[L - 1] = 0;
        if (!fsu_path_ok(p, true)) { printf("ERR path must be under /fs\n"); return; }
        DIR* d = opendir(p);
        if (!d) { printf("ERR cannot open\n"); return; }
        struct dirent* e; char fp[300]; int n = 0;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            fsu_clean(clean, sizeof clean, e->d_name);
            struct stat st;
            bool have = join(fp, sizeof fp, p, e->d_name) && !stat(fp, &st);
            if (have && S_ISDIR(st.st_mode)) printf("#EVT fs.ls d - %s\n", clean);
            else printf("#EVT fs.ls f %ld %s\n", have ? (long)st.st_size : -1L, clean);
            n++;
        }
        closedir(d);
        printf("#EVT fs.ls done %d used=%u total=%u\n", n, (unsigned)fs_used(), (unsigned)fs_total());
        return;
    }
    if (argc >= 3 && !strcmp(argv[1], "rm")) {
        join_args(p, sizeof p, argc, argv, 2);
        if (!fsu_path_ok(p, false)) { printf("ERR path must be a file under /fs\n"); return; }
        struct stat st;
        fsu_clean(clean, sizeof clean, p);
        if (stat(p, &st) || !S_ISREG(st.st_mode)) { printf("ERR not a file: %s\n", clean); return; }
        bool ok = unlink(p) == 0;
        printf("#EVT fs.rm %s %s\n", clean, ok ? "ok" : "fail");
        fb_reload = true;
        return;
    }
    printf("usage: fs ls [dir] | fs rm <path>   (under /fs)\n");
}

void files_apps_register() {
    modules_add_child(FB_MOD, &UAPP_FILES);
    cli_register("fs", c_fs, "fs ls [dir] | fs rm <path> (under /fs)");
}
