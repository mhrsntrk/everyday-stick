// Module 05 IR: LEARN (capture + name + replay), DECODER (live RX), TIMING (mark/space viewer), MACROS.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "ir_core.h"
#include "ir_ui.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static IrCapture* s_view;      // scratch copy of the newest capture (PSRAM)
static bool view_ready() { if (!s_view) s_view = ir_capture_alloc(); return s_view != nullptr; }

static const char* hexval(uint32_t v) { return fmt(v > 0xFFFF ? "0x%06lX" : v > 0xFF ? "0x%04lX" : "0x%02lX", (unsigned long)v); }

// ======================= LEARN =======================
enum { L_LIST, L_WAIT, L_NAME };
static int s_ls;
static Menu s_lm;
static char s_lnames[40][IR_NAME_LEN];
static char s_lproto[40][8];
static int s_ln, s_lname_i;
static uint32_t s_lseq, s_lstart;
static lv_obj_t *s_lbody, *s_lbar;
#define LEARN_MS 15000

static void l_keys() {
    if (s_ls == L_LIST) {
        if (s_lm.sel == 0) ui_keys("LEARN", true, "NEXT", false);
        else ui_keys("SEND", false, "NEXT", false);
    } else if (s_ls == L_WAIT) ui_keys("", false, "CANCEL", false);
    else ui_keys("SAVE", false, "NAME", false);
}
static void l_list(const char* select) {
    lv_obj_clean(s_lbody);
    s_ln = ir_code_list(s_lnames, 40);
    int sel = s_lm.sel;
    s_lm = Menu();
    menu_build(s_lm, s_lbody, 0, 10 * 19, 19);
    menu_set(s_lm, 0, "+ LEARN NEW", "");
    for (int i = 0; i < s_ln && i < 47; i++) {
        strlcpy(s_lproto[i], ir_code_proto(s_lnames[i]), sizeof s_lproto[i]);
        menu_set(s_lm, i + 1, s_lnames[i], s_lproto[i]);
        if (select && !strcmp(select, s_lnames[i])) sel = i + 1;
    }
    s_lm.sel = sel < s_lm.count ? sel : 0;
    menu_render(s_lm);
    if (!s_ln) {
        ui_text(s_lbody, 4, 30, "NO CODES IN", S11, P.soft);
        ui_text(s_lbody, 4, 44, irui_trunc(ir_room_name(), 18), S11, P.soft);
        ui_text(s_lbody, 4, 66, "HOLD A ON THE ROW", S11, P.soft);
        ui_text(s_lbody, 4, 80, "ABOVE TO LEARN", S11, P.soft);
    }
    irui_sub(fmt("%d", s_ln));
    l_keys();
}
static void l_wait_draw() {
    lv_obj_clean(s_lbody);
    ui_text(s_lbody, 4, 6, "LISTENING", S22, P.ink);
    ui_text(s_lbody, 4, 38, "AIM THE REMOTE AT", S11, P.ink);
    ui_text(s_lbody, 4, 52, "THE STICK'S TOP", S11, P.ink);
    ui_text(s_lbody, 4, 66, "EDGE, PRESS A KEY", S11, P.ink);
    ui_box(s_lbody, 4, 90, SCR_W - 8, 9, P.ink);
    s_lbar = ui_rect(s_lbody, 5, 91, SCR_W - 10, 7, P.ink);
    irui_room_line(s_lbody, 177);
    l_keys();
}
static void l_name_draw() {
    lv_obj_clean(s_lbody);
    const IrDecoded& d = s_view->dec;
    bool known = s_view->ok && d.proto < IRP_PDIST;
    ui_text(s_lbody, 4, 4, known ? irui_trunc(ir_proto_name(d.proto), 9) : "RAW", S22, P.ink);
    if (known) {
        ui_text(s_lbody, 4, 30, "ADDR", S11, P.soft); ui_text_r(s_lbody, SCR_W - 4, 30, hexval(d.addr), S11, P.ink);
        ui_text(s_lbody, 4, 44, "CMD", S11, P.soft); ui_text_r(s_lbody, SCR_W - 4, 44, hexval(d.cmd), S11, P.ink);
    } else {
        ui_text(s_lbody, 4, 30, "EDGES", S11, P.soft); ui_text_r(s_lbody, SCR_W - 4, 30, fmt("%d", s_view->n), S11, P.ink);
        ui_text(s_lbody, 4, 44, "SAVED AS", S11, P.soft); ui_text_r(s_lbody, SCR_W - 4, 44, "TIMINGS", S11, P.ink);
    }
    ui_dash(s_lbody, 4, 62, SCR_W - 8);
    ui_text(s_lbody, 4, 70, "NAME", S11, P.soft);
    ui_text_r(s_lbody, SCR_W - 4, 70, fmt("%d/%d", s_lname_i + 1, IR_PRESET_COUNT), S11, P.soft);
    ui_box(s_lbody, 4, 86, SCR_W - 8, 32, P.ink);
    ui_text(s_lbody, 9, 91, IR_PRESET_NAMES[s_lname_i], S22, P.ink);
    for (int i = 0; i < s_ln; i++)
        if (!strcmp(s_lnames[i], IR_PRESET_NAMES[s_lname_i])) { ui_text(s_lbody, 4, 124, "REPLACES SAVED", S11, P.redtext); break; }
    irui_room_line(s_lbody, 177);
    l_keys();
}
static void l_stop_rx() { if (s_ls == L_WAIT) ir_rx_stop(IR_OWN_APP); }
static void learn_enter(lv_obj_t* root) {
    s_ls = L_LIST;
    s_lm = Menu();
    irui_title(root, "LEARN", "");
    s_lbody = ui_body(root);
    ir_tx_hold(true);
    l_list(nullptr);
}
static void learn_leave() { l_stop_rx(); s_ls = L_LIST; ir_tx_hold(false); }
static bool learn_key(Key k) {
    if (s_ls == L_LIST) {
        if (k == K_B_TAP) { menu_next(s_lm); l_keys(); return true; }
        if (k == K_A_HOLD && s_lm.sel == 0) {
            if (!view_ready() || !ir_rx_start(IR_OWN_APP)) { irui_note("RX ERR"); return true; }
            s_lseq = ir_rx_seq();
            s_lstart = now_ms();
            s_ls = L_WAIT;
            l_wait_draw();
            return true;
        }
        if (k == K_A_TAP) {
            if (s_lm.sel == 0) { irui_note("HOLD A"); return true; }
            static IrFrame f;
            IrCode c;
            const char* nm = s_lnames[s_lm.sel - 1];
            if (!ir_code_load(nm, f, &c)) { irui_note("READ ERR"); return true; }
            if (ir_send_frame(f)) irui_tx_flash(); else irui_note("TX ERR");
            return true;
        }
        return false;
    }
    if (s_ls == L_WAIT) {
        if (k == K_B_TAP) { l_stop_rx(); s_ls = L_LIST; l_list(nullptr); irui_note("CANCELLED"); return true; }
        return false;
    }
    // L_NAME
    if (k == K_B_TAP) { s_lname_i = (s_lname_i + 1) % IR_PRESET_COUNT; l_name_draw(); return true; }
    if (k == K_A_TAP) {
        const IrDecoded& d = s_view->dec;
        const char* nm = IR_PRESET_NAMES[s_lname_i];
        bool known = s_view->ok && d.proto < IRP_PDIST;
        IrCode c{known ? d.proto : (uint8_t)IRP_RAW, d.addr, d.cmd};
        bool ok = ir_code_save(nm, c, s_view->d, s_view->n, 38);
        printf("#EVT IR LEARNED %s %s ok=%d\n", nm, known ? ir_proto_name(d.proto) : "RAW", ok);
        s_ls = L_LIST;
        l_list(nm);
        irui_note(ok ? "SAVED" : "SAVE ERR");
        return true;
    }
    return false;
}
static void learn_tick(uint32_t now) {
    irui_tick(now);
    if (s_ls != L_WAIT) return;
    uint32_t el = now - s_lstart;
    if (ir_rx_seq() != s_lseq) {
        s_lseq = ir_rx_seq();
        if (ir_rx_copy(*s_view) && !s_view->dec.nec_repeat) {
            ir_rx_stop(IR_OWN_APP);
            s_ls = L_NAME;
            s_lname_i = 0;
            // suggest the first preset name not used yet in this room
            for (int p = 0; p < IR_PRESET_COUNT; p++) {
                bool used = false;
                for (int i = 0; i < s_ln; i++) if (!strcmp(s_lnames[i], IR_PRESET_NAMES[p])) used = true;
                if (!used) { s_lname_i = p; break; }
            }
            irui_note("GOT IT");
            l_name_draw();
            return;
        }
    }
    if (el >= LEARN_MS) { ir_rx_stop(IR_OWN_APP); s_ls = L_LIST; l_list(nullptr); irui_note("NO SIGNAL"); return; }
    if (s_lbar) lv_obj_set_width(s_lbar, (SCR_W - 10) * (LEARN_MS - el) / LEARN_MS);
}
static const App APP_LEARN = {"ir.learn", "LEARN", 5, learn_enter, learn_leave, learn_key, learn_tick, false, 40};

// ======================= DECODER =======================
static uint32_t s_dseq, s_dopen, s_dlast, s_ddraw;
static int s_dframes, s_dextra;
static bool s_dfrozen, s_dhave;
static lv_obj_t* s_dbody;

static void d_draw() {
    lv_obj_clean(s_dbody);
    uint32_t now = now_ms();
    bool stale = s_dhave ? (now - s_dlast > 5000) : (now - s_dopen > 5000);
    const IrDecoded& d = s_view->dec;
    const char* head;
    if (!s_dhave) head = stale ? "NO SIGNAL" : "LISTENING";
    else if (stale && !s_dfrozen) head = "NO SIGNAL";
    else if (d.proto == IRP_PDIST) head = "PULSE";
    else if (!s_view->ok) head = "RAW";
    else head = ir_proto_name(d.proto);
    ui_text(s_dbody, 4, 4, irui_trunc(head, 9), S22, (s_dhave && !stale) || s_dfrozen ? P.ink : P.soft);
    lv_color_t vc = s_dhave ? (stale && !s_dfrozen ? P.soft : P.ink) : P.soft;
    bool known = s_dhave && s_view->ok;
    char cmdbuf[20] = "--";
    if (s_dhave && d.proto == IRP_PDIST) {
        int k = 0;
        for (int i = 0; i < d.nbytes && i < 4; i++) k += snprintf(cmdbuf + k, sizeof cmdbuf - k, "%02X", d.bytes[i]);
        if (d.nbytes > 4) strlcat(cmdbuf, "..", sizeof cmdbuf);
    } else if (known) strlcpy(cmdbuf, hexval(d.cmd), sizeof cmdbuf);
    const char* rows[6][2] = {
        {"ADDR", known ? hexval(d.addr) : "--"},
        {"CMD", cmdbuf},
        {"BITS", s_dhave && d.bits ? fmt("%u", d.bits) : "--"},
        {"CARRIER", known ? fmt("%u KHZ NOM", ir_proto_khz(d.proto)) : "--"},
        {s_dhave && d.proto == IRP_PDIST ? "SECTIONS" : "REPEAT",
         s_dhave ? fmt("%d", d.proto == IRP_PDIST ? (int)d.repeats + 1 : (int)d.repeats + s_dextra) : "--"},
        {"EDGES", s_dhave ? fmt("%d", s_view->n) : "--"},
    };
    for (int i = 0; i < 6; i++) {
        ui_text(s_dbody, 4, 34 + i * 15, rows[i][0], S11, P.soft);
        ui_text_r(s_dbody, SCR_W - 4, 34 + i * 15, rows[i][1], S11, vc);
    }
    ui_dash(s_dbody, 4, 128, SCR_W - 8);
    ui_text(s_dbody, 4, 135, "FRAMES", S11, P.soft);
    ui_text_r(s_dbody, SCR_W - 4, 135, fmt("%d", s_dframes), S11, P.ink);
    ui_text(s_dbody, 4, 150, "LAST", S11, P.soft);
    if (s_dhave) {
        uint32_t ago = (now - s_dlast) / 100;
        ui_text_r(s_dbody, SCR_W - 4, 150, ago < 600 ? fmt("%lu.%lu S AGO", (unsigned long)(ago / 10), (unsigned long)(ago % 10)) : "> 1 MIN", S11, P.ink);
    } else ui_text_r(s_dbody, SCR_W - 4, 150, "--", S11, P.soft);
    if (s_dfrozen) ui_stamp(s_dbody, SCR_W - 4, 170, "FROZEN", P.ink, true);
    ui_keys("CLEAR", false, s_dfrozen ? "LIVE" : "FREEZE", false);
}
static void dec_enter(lv_obj_t* root) {
    irui_title(root, "DECODER", "RX");
    s_dbody = ui_body(root);
    s_dframes = s_dextra = 0; s_dhave = s_dfrozen = false;
    s_dopen = s_ddraw = now_ms();
    if (!view_ready() || !ir_rx_start(IR_OWN_APP)) irui_note("RX ERR", 3000);
    s_dseq = ir_rx_seq();
    d_draw();
}
static void dec_leave() { ir_rx_stop(IR_OWN_APP); }
static bool dec_key(Key k) {
    if (k == K_A_TAP) { s_dframes = s_dextra = 0; s_dhave = false; s_dopen = now_ms(); d_draw(); return true; }
    if (k == K_B_TAP) { s_dfrozen = !s_dfrozen; d_draw(); return true; }
    return false;
}
static void dec_tick(uint32_t now) {
    irui_tick(now);
    if (!s_view) return;
    uint32_t seq = ir_rx_seq();
    if (seq != s_dseq) {
        s_dseq = seq;
        s_dframes++;
        if (!s_dfrozen) {
            static IrCapture* tmp = ir_capture_alloc();
            if (tmp && ir_rx_copy(*tmp)) {
                if (tmp->dec.nec_repeat && s_dhave && (s_view->dec.proto == IRP_NEC || s_view->dec.proto == IRP_NECEXT)) {
                    s_dextra += 1 + tmp->dec.repeats;    // held key: count repeat frames
                } else {
                    memcpy(s_view, tmp, sizeof(IrCapture));
                    s_dextra = 0;
                    s_dhave = true;
                }
                s_dlast = now;
            }
        }
        d_draw();
        s_ddraw = now;
        return;
    }
    if (now - s_ddraw >= 500) { s_ddraw = now; d_draw(); }
}
static const App APP_DEC = {"ir.decode", "DECODER", 5, dec_enter, dec_leave, dec_key, dec_tick, false, 40};

// ======================= TIMING =======================
#define T_ROWS 9
static int s_ttop;
static bool s_tarmed, s_thave;
static uint32_t s_tseq, s_tstart;
static lv_obj_t* s_tbody;

static void t_draw() {
    lv_obj_clean(s_tbody);
    if (s_tarmed) {
        ui_text(s_tbody, 4, 6, "LISTENING", S22, P.ink);
        ui_text(s_tbody, 4, 38, "PRESS A REMOTE KEY", S11, P.ink);
        ui_text(s_tbody, 4, 52, "AT THE TOP EDGE", S11, P.ink);
        ui_keys("", false, "CANCEL", false);
        return;
    }
    if (!s_thave) {
        ui_text(s_tbody, 4, 6, "NO CAPTURE", S22, P.soft);
        ui_text(s_tbody, 4, 38, "HOLD A TO CAPTURE", S11, P.ink);
        ui_text(s_tbody, 4, 52, "ONE FRAME, OR USE", S11, P.soft);
        ui_text(s_tbody, 4, 66, "LEARN / DECODER", S11, P.soft);
        ui_keys("CAPTURE", true, "", false);
        return;
    }
    int n = s_view->n;
    int32_t* d = s_view->d;
    uint32_t total = 0; int32_t mx = 1;
    for (int i = 0; i < n; i++) { int32_t a = abs(d[i]); total += a; if (a > mx) mx = a; }
    const IrDecoded& dc = s_view->dec;
    const char* nm = s_view->ok ? ir_proto_name(dc.proto) : dc.proto == IRP_PDIST ? "PULSE" : "RAW";
    ui_text(s_tbody, 4, 3, fmt("%s %d", irui_trunc(nm, 9), n), S11, P.ink);
    ui_text_r(s_tbody, SCR_W - 4, 3, fmt("%lu.%lu MS", (unsigned long)(total / 1000), (unsigned long)(total % 1000 / 100)), S11, P.soft);
    // waveform of the visible window; the top row's pulse is the orange live mark
    int end = s_ttop + T_ROWS; if (end > n) end = n;
    uint32_t span = 0;
    for (int i = s_ttop; i < end; i++) { int32_t a = abs(d[i]); span += a > 10000 ? 10000 : a; }
    if (!span) span = 1;
    int x = 4, W = SCR_W - 8;
    uint32_t acc = 0;
    ui_hline(s_tbody, 4, 38, W, P.ink);
    for (int i = s_ttop; i < end; i++) {
        int32_t a = abs(d[i]); if (a > 10000) a = 10000;
        int x0 = 4 + (int)((uint64_t)acc * W / span);
        acc += a;
        int x1 = 4 + (int)((uint64_t)acc * W / span);
        if (x1 <= x0) x1 = x0 + 1;
        if (d[i] > 0) ui_rect(s_tbody, x0, 21, x1 - x0, 18, i == s_ttop ? P.orange : P.ink);
        else if (i == s_ttop) ui_rect(s_tbody, x0, 37, x1 - x0, 2, P.orange);
        x = x1;
    }
    (void)x;
    ui_dash(s_tbody, 4, 44, W);
    int32_t scale = mx > 10000 ? 10000 : mx;
    for (int r = 0; r < T_ROWS && s_ttop + r < n; r++) {
        int i = s_ttop + r, y = 50 + r * 14;
        int32_t a = abs(d[i]);
        ui_text(s_tbody, 4, y, fmt("%03d", i), S11, P.soft);
        ui_text(s_tbody, 28, y, d[i] > 0 ? "M" : "S", S11, P.ink);
        ui_text_r(s_tbody, 81, y, a > 99999 ? ">99999" : fmt("%ld", (long)a), S11, P.ink);
        int bw = (int)((int64_t)(a > scale ? scale : a) * 46 / scale);
        if (bw < 1) bw = 1;
        if (d[i] > 0) ui_rect(s_tbody, 85, y + 2, bw, 7, P.ink);
        else ui_box(s_tbody, 85, y + 2, bw < 2 ? 2 : bw, 7, P.ink);
    }
    irui_sub(fmt("%d-%d", s_ttop, end - 1));
    ui_keys("CAPTURE", true, "PAGE", false);
}
static void timing_enter(lv_obj_t* root) {
    irui_title(root, "TIMING", "US");
    s_tbody = ui_body(root);
    s_ttop = 0; s_tarmed = false;
    s_thave = view_ready() && ir_rx_copy(*s_view);
    t_draw();
}
static void timing_leave() { if (s_tarmed) ir_rx_stop(IR_OWN_APP); s_tarmed = false; }
static bool timing_key(Key k) {
    if (s_tarmed) {
        if (k == K_B_TAP) { ir_rx_stop(IR_OWN_APP); s_tarmed = false; t_draw(); irui_note("CANCELLED"); return true; }
        return false;
    }
    if (k == K_A_HOLD) {
        if (!view_ready() || !ir_rx_start(IR_OWN_APP)) { irui_note("RX ERR"); return true; }
        s_tarmed = true; s_tseq = ir_rx_seq(); s_tstart = now_ms();
        irui_sub("");
        t_draw();
        return true;
    }
    if (!s_thave) return false;
    int n = s_view->n;
    if (k == K_B_TAP) { s_ttop = s_ttop + T_ROWS >= n ? 0 : s_ttop + T_ROWS; t_draw(); return true; }
    return false;
}
static void timing_tick(uint32_t now) {
    irui_tick(now);
    if (!s_tarmed) return;
    if (ir_rx_seq() != s_tseq && ir_rx_copy(*s_view)) {
        ir_rx_stop(IR_OWN_APP);
        s_tarmed = false; s_thave = true; s_ttop = 0;
        t_draw();
        return;
    }
    if (now - s_tstart > LEARN_MS) { ir_rx_stop(IR_OWN_APP); s_tarmed = false; t_draw(); irui_note("NO SIGNAL"); }
}
static const App APP_TIMING = {"ir.timing", "TIMING", 5, timing_enter, timing_leave, timing_key, timing_tick, false, 40};

// ======================= MACROS =======================
static char s_mnames[IR_MAX_MACROS][IR_NAME_LEN], s_mbodies[IR_MAX_MACROS][IR_MACRO_LEN];
static char s_msteps_txt[IR_MAX_MACROS][8];
static int s_mn;
static Menu s_mm;
static lv_obj_t* s_mbody;
static bool s_mrun;
static MacroStep s_steps[24];
static int s_nsteps, s_si, s_srep;
static uint32_t s_snext, s_sdone_at;
static char s_merr[24];

static void m_list() {
    lv_obj_clean(s_mbody);
    s_mn = ir_macro_list(s_mnames, s_mbodies, IR_MAX_MACROS);
    int sel = s_mm.sel;
    s_mm = Menu();
    menu_build(s_mm, s_mbody, 0, 10 * 19, 19);
    for (int i = 0; i < s_mn; i++) {
        MacroStep tmp[24];
        int ns = ir_macro_steps(s_mbodies[i], tmp, 24);
        snprintf(s_msteps_txt[i], sizeof s_msteps_txt[i], ns < 0 ? "ERR" : "%d", ns);
        menu_set(s_mm, i, s_mnames[i], s_msteps_txt[i]);
    }
    s_mm.sel = sel < s_mm.count ? sel : 0;
    menu_render(s_mm);
    if (!s_mn) {
        ui_text(s_mbody, 4, 8, "NO MACROS", S22, P.soft);
        ui_text(s_mbody, 4, 40, "ADD OVER SERIAL:", S11, P.soft);
        ui_text(s_mbody, 4, 54, "IR MACRO ADD", S11, P.soft);
    }
    irui_sub(fmt("%d", s_mn));
    ui_keys(s_mn ? "RUN" : "", false, s_mn ? "NEXT" : "", false);
}
static const char* step_text(const MacroStep& s) {
    if (s.kind == 'w') return fmt("WAIT %d.%d S", s.wait_ms / 1000, s.wait_ms % 1000 / 100);
    const char* k = s.kind == 't' ? "TV" : s.kind == 'p' ? "PJ" : "CODE";
    return s.count > 1 ? fmt("%s %s X%d", k, s.arg, s.count) : fmt("%s %s", k, s.arg);
}
static void m_run_draw() {
    lv_obj_clean(s_mbody);
    ui_text(s_mbody, 4, 6, irui_trunc(s_mnames[s_mm.sel], 9), S22, P.ink);
    bool done = s_si >= s_nsteps;
    ui_text(s_mbody, 4, 36, s_merr[0] ? "STOPPED" : done ? "DONE" : fmt("STEP %d/%d", s_si + 1, s_nsteps), S11,
            s_merr[0] ? P.redtext : P.ink);
    ui_box(s_mbody, 4, 52, SCR_W - 8, 9, P.ink);
    int w = s_nsteps ? (SCR_W - 10) * (done ? s_nsteps : s_si) / s_nsteps : 0;
    if (w > 0) ui_rect(s_mbody, 5, 53, w, 7, P.ink);
    if (!done && !s_merr[0]) {
        // current step in orange-marked row, the next steps below in soft ink
        ui_rect(s_mbody, 0, 68, SCR_W, 17, P.orange);
        ui_text(s_mbody, 4, 71, irui_trunc(step_text(s_steps[s_si]), 18), S11, P.onOrange);
        for (int i = 1; i <= 5 && s_si + i < s_nsteps; i++)
            ui_text(s_mbody, 4, 71 + i * 16, irui_trunc(step_text(s_steps[s_si + i]), 18), S11, P.soft);
    }
    if (s_merr[0]) ui_text(s_mbody, 4, 71, irui_trunc(s_merr, 18), S11, P.redtext);
    ui_keys("", false, done || s_merr[0] ? "" : "STOP", false);
}
static void macro_enter(lv_obj_t* root) {
    s_mrun = false;
    s_mm = Menu();
    irui_title(root, "MACROS", "");
    s_mbody = ui_body(root);
    ir_tx_hold(true);
    m_list();
}
static void macro_leave() { s_mrun = false; ir_tx_hold(false); }
static bool macro_key(Key k) {
    if (s_mrun) {
        if (k == K_B_TAP && s_si < s_nsteps && !s_merr[0]) {
            s_mrun = false;
            printf("#EVT IR MACRO_STOPPED %s\n", s_mnames[s_mm.sel]);
            m_list();
            irui_note("STOPPED");
            return true;
        }
        return false;
    }
    if (!s_mn) return false;
    if (k == K_B_TAP) { menu_next(s_mm); return true; }
    if (k == K_A_TAP) {
        s_nsteps = ir_macro_steps(s_mbodies[s_mm.sel], s_steps, 24);
        if (s_nsteps <= 0) { irui_note("BAD MACRO"); return true; }
        s_si = 0; s_srep = 0; s_merr[0] = 0; s_sdone_at = 0;
        s_snext = now_ms();
        s_mrun = true;
        m_run_draw();
        return true;
    }
    return false;
}
static void macro_tick(uint32_t now) {
    irui_tick(now);
    if (!s_mrun) return;
    if (s_sdone_at) {
        if ((int32_t)(now - s_sdone_at) >= 0) { s_mrun = false; m_list(); }
        return;
    }
    if ((int32_t)(now - s_snext) < 0) return;
    MacroStep& st = s_steps[s_si];
    if (st.kind == 'w') {
        if (!s_srep) { s_srep = 1; s_snext = now + st.wait_ms; m_run_draw(); return; }   // waiting: keep it on screen
        s_srep = 0; s_si++;
        s_snext = now;
    } else {
        if (!ir_macro_send(st, s_merr, sizeof s_merr)) {
            printf("#EVT IR MACRO_ERROR %s %s\n", s_mnames[s_mm.sel], s_merr);
            s_sdone_at = now + 2500;
            m_run_draw();
            return;
        }
        irui_tx_flash();
        if (++s_srep < st.count) { s_snext = now + 350; return; }
        s_srep = 0; s_si++;
        s_snext = now + 400;
    }
    if (s_si >= s_nsteps) {
        printf("#EVT IR MACRO_DONE %s\n", s_mnames[s_mm.sel]);
        s_sdone_at = now + 1200;
    }
    m_run_draw();
}
static const App APP_MACRO = {"ir.macro", "MACROS", 5, macro_enter, macro_leave, macro_key, macro_tick, false, 40};

void ir_learn_register() {
    modules_add_child(5, &APP_LEARN);
    modules_add_child(5, &APP_DEC);
    modules_add_child(5, &APP_TIMING);
    modules_add_child(5, &APP_MACRO);
}
