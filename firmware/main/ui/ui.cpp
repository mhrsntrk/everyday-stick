#include "freertos/FreeRTOS.h"
#include "ui.h"
#include "app.h"
#include "sys.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

Palette P;
static bool s_night = false;

void theme_set_night(bool night) {
    s_night = night;
    if (!night) {
        P = { hex(0xF3F1EA), hex(0xCFCBC3), hex(0xFBFAF6), hex(0x1B1B1B), hex(0x55524B), hex(0xD4CFC4),
              hex(0x00FFFF), hex(0xFF0000), hex(0xFF0000), hex(0x2F6B2F), hex(0x1B1B1B) };
    } else {
        P = { hex(0x1C1B19), hex(0x262522), hex(0x24231F), hex(0xECE8DF), hex(0xA9A49A), hex(0x3A3833),
              hex(0x00FFFF), hex(0xFF0000), hex(0xFF0000), hex(0x7FBF6A), hex(0x1B1B1B) };
    }
}
bool theme_is_night() { return s_night; }

const char* fmt(const char* f, ...) {
    // One ring per core: the UI runs on core 0, background jobs on core 1, and neither may overwrite
    // the other's strings mid-use.
    static char bufs[2][8][96];
    static uint8_t idx[2];
    int c = xPortGetCoreID() & 1;
    char* b = bufs[c][idx[c]++ & 7];
    va_list ap; va_start(ap, f); vsnprintf(b, 96, f, ap); va_end(ap);
    return b;
}

static const lv_font_t* font_for(Size s) { return s == S44 ? &font_dm44 : s == S22 ? &font_dm22 : &font_dm11; }

static lv_obj_t* plain(lv_obj_t* parent) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    return o;
}

lv_obj_t* ui_rect(lv_obj_t* parent, int x, int y, int w, int h, lv_color_t fill) {
    lv_obj_t* o = plain(parent);
    lv_obj_set_pos(o, x, y); lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, fill, 0); lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}
lv_obj_t* ui_box(lv_obj_t* parent, int x, int y, int w, int h, lv_color_t border, int radius) {
    lv_obj_t* o = plain(parent);
    lv_obj_set_pos(o, x, y); lv_obj_set_size(o, w, h);
    lv_obj_set_style_border_color(o, border, 0); lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0); lv_obj_set_style_radius(o, radius, 0);
    return o;
}
lv_obj_t* ui_hline(lv_obj_t* parent, int x, int y, int w, lv_color_t c) { return ui_rect(parent, x, y, w, 1, c); }
lv_obj_t* ui_dash(lv_obj_t* parent, int x, int y, int w) {
    lv_obj_t* o = plain(parent);
    lv_obj_set_pos(o, x, y); lv_obj_set_size(o, w, 1);
    for (int i = 0; i < w; i += 3) ui_rect(o, i, 0, 1, 1, P.ink);
    return o;
}

lv_obj_t* ui_text(lv_obj_t* parent, int x, int y, const char* txt, Size s, lv_color_t c) {
    lv_obj_t* l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font_for(s), 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_letter_space(l, 0, 0);
    lv_obj_set_style_text_line_space(l, s == S11 ? 2 : 0, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}
lv_obj_t* ui_text_r(lv_obj_t* parent, int right_x, int y, const char* txt, Size s, lv_color_t c) {
    lv_obj_t* l = ui_text(parent, 0, y, txt, s, c);
    int pw = lv_obj_get_width(parent);
    if (pw <= 0) pw = SCR_W;
    lv_obj_align(l, LV_ALIGN_TOP_RIGHT, right_x - pw, y);
    return l;
}
// lv_label_set_text always reallocates and invalidates, even for the same text: ticks that rewrite
// unchanged values would repaint every frame. Compare first.
static void set_if_changed(lv_obj_t* l, const char* t) {
    if (!l || !t) return;
    const char* cur = lv_label_get_text(l);
    if (cur && !strcmp(cur, t)) return;
    lv_label_set_text(l, t);
}
void ui_set_text(lv_obj_t* l, const char* t) { set_if_changed(l, t); }
void ui_set_textf(lv_obj_t* l, const char* f, ...) {
    char b[128]; va_list ap; va_start(ap, f); vsnprintf(b, sizeof b, f, ap); va_end(ap);
    set_if_changed(l, b);
}
lv_obj_t* ui_stamp(lv_obj_t* parent, int x, int y, const char* txt, lv_color_t c, bool right) {
    int w = (int)strlen(txt) * 7 + 5;
    if (right) x = x - w;
    lv_obj_t* b = ui_box(parent, x, y, w, 11, c, 2);
    ui_text(b, 2, 0, txt, S11, c);
    return b;
}

// ---------- pixel art ----------
static void canvas_del_cb(lv_event_t* e) {
    lv_draw_buf_t* d = (lv_draw_buf_t*)lv_event_get_user_data(e);
    if (d) lv_draw_buf_destroy(d);
}
lv_obj_t* ui_bits(lv_obj_t* parent, int x, int y, const char* const* rows, int nrows, lv_color_t c, int scale) {
    int w = (int)strlen(rows[0]);
    lv_draw_buf_t* d = lv_draw_buf_create(w * scale, nrows * scale, LV_COLOR_FORMAT_ARGB8888, 0);
    lv_obj_t* cv = lv_canvas_create(parent);
    lv_canvas_set_draw_buf(cv, d);
    lv_canvas_fill_bg(cv, c, LV_OPA_TRANSP);
    for (int yy = 0; yy < nrows; yy++)
        for (int xx = 0; xx < w; xx++)
            if (rows[yy][xx] == '1')
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++)
                        lv_canvas_set_px(cv, xx * scale + sx, yy * scale + sy, c, LV_OPA_COVER);
    lv_obj_set_pos(cv, x, y);
    lv_obj_add_event_cb(cv, canvas_del_cb, LV_EVENT_DELETE, d);
    return cv;
}
static const char* NUM[10] = {"111101101101111","010110010010111","111001111100111","111001111001111","101101111001001",
                              "111100111001111","111100111101111","111001010010010","111101111101111","111101111001111"};
int ui_pnum_w(const char* digits, int scale) { int n = (int)strlen(digits); return (n * 4 - 1) * scale; }
lv_obj_t* ui_pnum(lv_obj_t* parent, int x, int y, const char* digits, lv_color_t c, int scale) {
    static char rows[5][64];
    int n = (int)strlen(digits);
    for (int r = 0; r < 5; r++) {
        int k = 0;
        for (int i = 0; i < n; i++) {
            int d = digits[i] - '0'; if (d < 0 || d > 9) d = 0;
            for (int cc = 0; cc < 3; cc++) rows[r][k++] = NUM[d][r * 3 + cc];
            if (i < n - 1) rows[r][k++] = '0';
        }
        rows[r][k] = 0;
    }
    const char* rp[5] = {rows[0], rows[1], rows[2], rows[3], rows[4]};
    return ui_bits(parent, x, y, rp, 5, c, scale);
}

static const char* const IC_ROWS[][7] = {
    {"0011100","0100010","1001001","0010100","0000000","0001000","0000000"}, // wifi
    {"0001000","0001100","0101010","0011100","0101010","0001100","0001000"}, // ble
    {"0011100","0010100","0010100","0011100","1000001","0111110","0001000"}, // mic
    {"0001000","0011100","0011100","0011100","0111110","0000000","0001000"}, // bell
    {"1000000","0100100","0010010","1111001","0010010","0100100","1000000"}, // ir
    {"0001000","0001000","0011100","1111111","0001000","0011100","0000000"}, // plane
    {"0111110","1000001","1001001","1001001","1000101","1000001","0111110"}, // clock
    {"0010100","0010100","0111110","0111110","0011100","0001000","0001000"}, // plug
    {"0011100","0100010","0100010","1111111","1110111","1110111","1111111"}, // lock
    {"0000000","0001000","0010000","0100000","0010000","0001000","0000000"}, // back
    {"0100000","0110000","0111000","0111100","0111000","0110000","0100000"}, // play
    {"0000000","0111110","0111110","0111110","0111110","0111110","0000000"}, // stop
};
lv_obj_t* ui_icon(lv_obj_t* parent, int x, int y, Icon ic, lv_color_t c) { return ui_bits(parent, x, y, IC_ROWS[ic], 7, c, 1); }

// ---------- persistent chrome ----------
static lv_obj_t *s_sb, *s_sb_time, *s_sb_icons, *s_ks, *s_root, *s_title_sub;

static void batt_draw(lv_obj_t* parent, int x, int y, int pct) {
    lv_color_t c = pct <= 15 ? P.red : P.ink;
    ui_box(parent, x, y, 12, 7, c, 0);
    ui_rect(parent, x + 12, y + 2, 1, 3, c);
    int f = (pct * 9 + 50) / 100; if (f > 9) f = 9; if (f < 0) f = 0;
    if (f) ui_rect(parent, x + 2, y + 2, f - 1 > 0 ? f - 1 : 1, 3, c);
}

void ui_status_refresh() {
    if (!s_sb) return;
    lv_obj_set_style_bg_color(s_sb, P.console, 0);
    time_t t = time(nullptr) + tz_offset_min() * 60;
    struct tm tm; gmtime_r(&t, &tm);
    if (time_valid()) ui_set_textf(s_sb_time, "%02d:%02d", tm.tm_hour, tm.tm_min);
    else ui_set_text(s_sb_time, "--:--");
    lv_obj_set_style_text_color(s_sb_time, P.ink, 0);
    lv_obj_clean(s_sb_icons);
    PowerInfo pi = power_info();
    int x = 135 - 4 - 13;
    batt_draw(s_sb_icons, x, 3, pi.pct);
    if (pi.charging) { x -= 11; ui_icon(s_sb_icons, x, 3, IC_PLUG, P.ink); }
    if (g_memo_queue > 0) { x -= 11; ui_icon(s_sb_icons, x, 3, IC_MIC, P.ink); }
    if (g_radio == R_WIFI) { x -= 11; ui_icon(s_sb_icons, x, 3, IC_WIFI, P.ink); }
    if (g_radio == R_BLE) { x -= 11; ui_icon(s_sb_icons, x, 3, IC_BLE, P.ink); }
}

void ui_keys(const char* a, bool a_hold, const char* b, bool b_hold) {
    if (!s_ks) return;
    lv_obj_clean(s_ks);
    lv_obj_set_style_bg_color(s_ks, P.console, 0);
    ui_hline(s_ks, 0, 0, SCR_W, P.ink);
    auto cap = [](lv_obj_t* p, int x, const char* L, bool hold) {
        lv_obj_t* c = ui_box(p, x, 4, 11, 11, P.ink, 2);
        if (!hold) { lv_obj_set_style_bg_color(c, P.ink, 0); lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0); }
        ui_text(c, 2, 0, L, S11, hold ? P.ink : P.paper);
    };
    if (a && *a) { cap(s_ks, 4, "A", a_hold); ui_text(s_ks, 18, 4, a, S11, P.ink); }
    if (b && *b) { cap(s_ks, SCR_W - 15, "B", b_hold); ui_text_r(s_ks, SCR_W - 18, 4, b, S11, P.ink); }
}
void ui_status_hidden(bool h) { if (s_sb) { if (h) lv_obj_add_flag(s_sb, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_sb, LV_OBJ_FLAG_HIDDEN); } }
void ui_keys_hidden(bool h) { if (s_ks) { if (h) lv_obj_add_flag(s_ks, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_ks, LV_OBJ_FLAG_HIDDEN); } }

lv_obj_t* ui_app_root() { return s_root; }
void ui_clear_app() {
    lv_obj_clean(s_root);
    ui_status_hidden(false);   // full-screen apps hide chrome; the next app always gets it back
    ui_keys_hidden(false);
    lv_obj_set_style_bg_color(lv_screen_active(), P.paper, 0);
    s_title_sub = nullptr;
}

lv_obj_t* ui_title(lv_obj_t* root, int module, const char* name, const char* sub, bool modal) {
    lv_obj_t* t = plain(root);
    lv_obj_set_pos(t, 0, 0); lv_obj_set_size(t, SCR_W, TT_H);
    ui_hline(t, 0, TT_H - 1, SCR_W, P.ink);
    int x = 4;
    if (!modal) { ui_icon(t, x - 1, 5, IC_BACK, P.soft); x += 5; }
    lv_obj_t* bd = ui_rect(t, x, 3, 13, 11, P.orange);
    char d[4]; snprintf(d, sizeof d, "%02d", module);
    ui_pnum(bd, 3, 3, d, P.onOrange);
    ui_text(t, x + 18, 3, name, S11, P.ink);
    s_title_sub = ui_text_r(t, SCR_W - 4, 3, sub ? sub : "", S11, P.soft);
    return t;
}
void ui_title_sub(const char* sub) {
    if (!s_title_sub) return;
    set_if_changed(s_title_sub, sub ? sub : "");
}
lv_obj_t* ui_body(lv_obj_t* root) {
    lv_obj_t* b = plain(root);
    lv_obj_set_pos(b, 0, TT_H + 1); lv_obj_set_size(b, SCR_W, 210 - TT_H - 1);
    return b;
}

void ui_init() {
    lv_obj_t* scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, P.paper, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    s_root = plain(scr);
    lv_obj_set_pos(s_root, 0, SB_H); lv_obj_set_size(s_root, SCR_W, SCR_H - SB_H - KS_H);

    s_sb = ui_rect(lv_layer_top(), 0, 0, SCR_W, SB_H, P.console);
    ui_hline(s_sb, 0, SB_H - 1, SCR_W, P.ink);
    s_sb_time = ui_text(s_sb, 4, 1, "--:--");
    s_sb_icons = plain(s_sb); lv_obj_set_size(s_sb_icons, SCR_W, SB_H - 1);

    s_ks = ui_rect(lv_layer_top(), 0, SCR_H - KS_H, SCR_W, KS_H, P.console);
    ui_status_refresh();
}

// ---------- menu ----------
void menu_build(Menu& m, lv_obj_t* parent, int y, int h, int row_h) {
    m.cont = plain(parent);
    m.row_h = row_h; m.y0 = y;
    lv_obj_set_pos(m.cont, 0, y); lv_obj_set_size(m.cont, SCR_W, h);
    m.rows_visible = h / row_h; if (m.rows_visible > 16) m.rows_visible = 16;
    m.sel = 0; m.top = 0;
}
void menu_set(Menu& m, int idx, const char* label, const char* value) {
    if (idx >= 48) return;
    m.items[idx] = {label, value};
    if (idx >= m.count) m.count = idx + 1;
}
void menu_render(Menu& m) {
    if (!m.cont) return;
    lv_obj_clean(m.cont);
    if (m.sel < m.top) m.top = m.sel;
    if (m.sel >= m.top + m.rows_visible) m.top = m.sel - m.rows_visible + 1;
    for (int i = 0; i < m.rows_visible && m.top + i < m.count; i++) {
        int idx = m.top + i;
        bool sel = idx == m.sel;
        lv_obj_t* r = ui_rect(m.cont, 0, i * m.row_h, SCR_W, m.row_h, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, m.row_h - 1, SCR_W, P.rule);
        int ty = (m.row_h - 11) / 2;
        ui_text(r, 4, ty, m.items[idx].label, S11, sel ? P.onOrange : P.ink);
        if (m.items[idx].value) ui_text_r(r, SCR_W - 4, ty, m.items[idx].value, S11, sel ? P.onOrange : P.soft);
    }
    // scroll marker when the list overflows
    if (m.count > m.rows_visible) {
        int h = m.rows_visible * m.row_h;
        int th = h * m.rows_visible / m.count; if (th < 6) th = 6;
        int ty = (h - th) * m.top / (m.count - m.rows_visible);
        ui_rect(m.cont, SCR_W - 2, ty, 2, th, P.ink);
    }
}
void menu_next(Menu& m) { if (m.count) { m.sel = (m.sel + 1) % m.count; menu_render(m); } }
void menu_prev(Menu& m) { if (m.count) { m.sel = (m.sel + m.count - 1) % m.count; menu_render(m); } }
