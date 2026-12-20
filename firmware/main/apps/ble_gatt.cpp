// 04 BLE > GATT: connect to a nearby connectable device, list services/characteristics, read what is readable.
// Central role, no pairing: values behind encryption show LOCKED. Disconnects on leave.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "ble_core.h"
#include "ble_ui.h"
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

struct GSvc { ble_uuid_any_t uuid; uint16_t start, end; };
struct GChr { ble_uuid_any_t uuid; uint16_t vh; uint8_t props; uint8_t svc; char val[19]; bool read; };
enum GState { GS_PICK, GS_CONNECTING, GS_DISC, GS_READING, GS_DONE, GS_FAIL, GS_GONE };

static struct {
    SemaphoreHandle_t mx;
    volatile int state; volatile int err;
    uint16_t conn;
    GSvc svc[16]; int nsvc;
    GChr chr[48]; int nchr;
    int cur_svc, cur_read;
} g;
static struct {
    lv_obj_t* body; bool ok; int sel, top, n; ble_addr_t target; char label[24];
    int idx[BLEC_MAX_DEVS];
    uint32_t sig; BlScreen scr;
} gu;

static void L() { xSemaphoreTake(g.mx, portMAX_DELAY); }
static void U() { xSemaphoreGive(g.mx); }

static uint16_t u16of(const ble_uuid_any_t& u) { return u.u.type == BLE_UUID_TYPE_16 ? u.u16.value : 0; }
static const char* uuid_str(const ble_uuid_any_t& u) {
    if (u.u.type == BLE_UUID_TYPE_16) return fmt("%04X", u.u16.value);
    if (u.u.type == BLE_UUID_TYPE_32) return fmt("%08X", (unsigned)u.u32.value);
    const uint8_t* v = u.u128.value;
    return fmt("%02X%02X%02X%02X..", v[15], v[14], v[13], v[12]);
}

static void format_val(GChr& c, const uint8_t* d, int n) {
    uint16_t u = u16of(c.uuid);
    bool text = u == 0x2A00 || (u >= 0x2A24 && u <= 0x2A29);
    if (u == 0x2A19 && n >= 1) { snprintf(c.val, sizeof c.val, "%u%%", d[0]); return; }
    if (u == 0x2A01 && n >= 2) { snprintf(c.val, sizeof c.val, "APPEAR %04X", d[0] | (d[1] << 8)); return; }
    bool printable = n > 0;
    for (int i = 0; i < n; i++) if (d[i] < 0x20 || d[i] > 0x7E) { if (!(i == n - 1 && d[i] == 0)) printable = false; }
    if (text || printable) {
        char raw[64]; int k = n > 63 ? 63 : n; memcpy(raw, d, k); raw[k] = 0;
        blec_ascii(c.val, raw, sizeof c.val);
        if (!c.val[0]) snprintf(c.val, sizeof c.val, "\"\"");
        return;
    }
    int o = 0;
    for (int i = 0; i < n && o < 18; i++) o += snprintf(c.val + o, sizeof c.val - o, "%02X", d[i]);
    if (!n) snprintf(c.val, sizeof c.val, "(EMPTY)");
}

static int read_next();
static int read_cb(uint16_t, const struct ble_gatt_error* e, struct ble_gatt_attr* a, void* arg) {
    int i = (int)(intptr_t)arg;
    L();
    if (i < g.nchr) {
        GChr& c = g.chr[i];
        c.read = true;
        if (e->status == 0 && a) {
            uint8_t buf[64]; uint16_t n = 0;
            ble_hs_mbuf_to_flat(a->om, buf, sizeof buf, &n);
            format_val(c, buf, n);
        } else if (e->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN) ||
                   e->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_ENC) ||
                   e->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHOR)) {
            snprintf(c.val, sizeof c.val, "LOCKED");
        } else snprintf(c.val, sizeof c.val, "ERR %X", e->status);
    }
    U();
    if (g.state == GS_READING) read_next();
    return 0;
}
static int read_next() {
    L();
    int i = g.cur_read;
    while (i < g.nchr && (!(g.chr[i].props & BLE_GATT_CHR_PROP_READ) || g.chr[i].read)) i++;
    g.cur_read = i + 1;
    bool done = i >= g.nchr;
    uint16_t vh = done ? 0 : g.chr[i].vh;
    if (done) g.state = GS_DONE;
    U();
    if (done) { printf("#EVT ble.gatt done svcs=%d chrs=%d\n", g.nsvc, g.nchr); return 0; }
    int rc = ble_gattc_read(g.conn, vh, read_cb, (void*)(intptr_t)i);
    if (rc) { L(); snprintf(g.chr[i].val, sizeof g.chr[i].val, "ERR %d", rc); g.chr[i].read = true; U(); return read_next(); }
    return 0;
}
static int chr_cb(uint16_t, const struct ble_gatt_error* e, const struct ble_gatt_chr* c, void*);
static void disc_chrs_next() {
    L();
    int s = g.cur_svc++;
    bool more = s < g.nsvc;
    uint16_t a = more ? g.svc[s].start : 0, b = more ? g.svc[s].end : 0;
    U();
    if (!more) { g.state = GS_READING; g.cur_read = 0; read_next(); return; }
    if (ble_gattc_disc_all_chrs(g.conn, a, b, chr_cb, (void*)(intptr_t)s)) disc_chrs_next();
}
static int chr_cb(uint16_t, const struct ble_gatt_error* e, const struct ble_gatt_chr* c, void* arg) {
    if (e->status == 0 && c) {
        L();
        if (g.nchr < 48) {
            GChr& x = g.chr[g.nchr++];
            memset(&x, 0, sizeof x);
            x.uuid = c->uuid; x.vh = c->val_handle; x.props = c->properties; x.svc = (uint8_t)(intptr_t)arg;
        }
        U();
    } else disc_chrs_next();   // BLE_HS_EDONE or error: move on
    return 0;
}
static int svc_cb(uint16_t, const struct ble_gatt_error* e, const struct ble_gatt_svc* s, void*) {
    if (e->status == 0 && s) {
        L();
        if (g.nsvc < 16) { g.svc[g.nsvc].uuid = s->uuid; g.svc[g.nsvc].start = s->start_handle; g.svc[g.nsvc].end = s->end_handle; g.nsvc++; }
        U();
    } else if (e->status == BLE_HS_EDONE) { g.cur_svc = 0; disc_chrs_next(); }
    else { g.state = GS_FAIL; g.err = e->status; }
    return 0;
}
static int gap_cb(struct ble_gap_event* e, void*) {
    switch (e->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (e->connect.status == 0) {
                g.conn = e->connect.conn_handle; g.state = GS_DISC;
                printf("#EVT ble.gatt connected\n");
                ble_gattc_exchange_mtu(g.conn, nullptr, nullptr);
                ble_gattc_disc_all_svcs(g.conn, svc_cb, nullptr);
            } else { g.state = GS_FAIL; g.err = e->connect.status; }
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            if (g.state != GS_PICK) g.state = g.state == GS_DONE ? GS_GONE : (g.state == GS_FAIL ? GS_FAIL : GS_GONE);
            g.err = e->disconnect.reason;
            printf("#EVT ble.gatt disconnected %d\n", e->disconnect.reason);
            break;
        default: break;
    }
    return 0;
}

// ---------------- UI ----------------
static void keys() {
    if (g.state == GS_PICK) ui_keys("CONNECT", false, "NEXT", false);
    else ui_keys(g.state == GS_DONE ? "READ" : "", false, "NEXT", false);
}
static void render_pick(bool force) {
    BleDev* s = bl_snapbuf();
    int n = blec_snapshot(s, BLEC_MAX_DEVS);
    gu.n = 0;
    for (int i = 0; i < n; i++) if (s[i].connectable && now_ms() - s[i].last_ms < 10000) gu.idx[gu.n++] = i;
    int vis = 7;
    BlSig sg; sg.i(GS_PICK); sg.i(gu.n);
    if (gu.n) {
        for (int i = 0; i < gu.n; i++) if (!memcmp(s[gu.idx[i]].addr.val, gu.target.val, 6)) { gu.sel = i; break; }
        if (gu.sel >= gu.n) gu.sel = 0;
        bl_scroll(gu.sel, gu.n, vis, &gu.top);
        sg.i(gu.sel); sg.i(gu.top);
        for (int i = 0; i < vis && gu.top + i < gu.n; i++) { BleDev& v = s[gu.idx[gu.top + i]]; sg.addr(v.addr); sg.rssi(v.rssi_avg); sg.s(bl_dev_label(v)); }
        gu.target = s[gu.idx[gu.sel]].addr;
        snprintf(gu.label, sizeof gu.label, "%s", bl_dev_label(s[gu.idx[gu.sel]]));
    }
    if (!force && sg.h == gu.sig) return;
    gu.sig = sg.h;
    lv_obj_clean(gu.body);
    ui_title_sub(fmt("%d CONN", gu.n));
    if (!gu.n) { bl_empty(gu.body, 30, "SCANNING", "LOOKING FOR\nCONNECTABLE\nDEVICES."); return; }
    for (int i = 0; i < vis && gu.top + i < gu.n; i++) {
        BleDev& v = s[gu.idx[gu.top + i]];
        bl_row(gu.body, i * 24, gu.sel == gu.top + i, bl_clip(bl_dev_label(v), 13), fmt("%d", v.rssi_avg),
               blec_addr_short(v.addr), blec_addr_type(v.addr));
    }
}
static void render_conn(bool force) {
    static const char* st[] = {"", "CONN..", "DISC..", "READ..", "", "FAILED", "LOST"};
    L();
    BlSig sg; sg.i(g.state); sg.i(g.err); sg.i(g.nsvc); sg.i(g.nchr); sg.i(gu.sel); sg.i(gu.top); sg.s(gu.label);
    sg.add(g.svc, g.nsvc * sizeof(GSvc));
    for (int c = 0; c < g.nchr; c++) { sg.s(g.chr[c].val); sg.i(g.chr[c].props); sg.i(g.chr[c].svc); }
    if (!force && sg.h == gu.sig) { U(); return; }
    gu.sig = sg.h;
    lv_obj_clean(gu.body);
    int nrows = g.nsvc + g.nchr;
    // row order: service, its characteristics, next service...
    struct R { bool svc; int i; } rows[64]; int nr = 0;
    for (int s = 0; s < g.nsvc && nr < 64; s++) {
        rows[nr++] = {true, s};
        for (int c = 0; c < g.nchr && nr < 64; c++) if (g.chr[c].svc == s) rows[nr++] = {false, c};
    }
    (void)nrows;
    gu.n = nr;
    if (g.state == GS_DONE) ui_title_sub(fmt("%d CHR", g.nchr));
    else ui_title_sub(st[g.state]);
    if (!nr) {
        U();
        bl_empty(gu.body, 30, g.state == GS_FAIL ? "FAILED" : g.state == GS_GONE ? "LOST" : "WAIT",
                 g.state == GS_FAIL || g.state == GS_GONE ? fmt("REASON %X\n%s", g.err, bl_clip(gu.label, 18)) : bl_clip(gu.label, 18));
        return;
    }
    if (gu.sel >= nr) gu.sel = nr - 1;
    int vis = 7; bl_scroll(gu.sel, nr, vis, &gu.top);
    for (int i = 0; i < vis && gu.top + i < nr; i++) {
        R r = rows[gu.top + i];
        bool sel = gu.sel == gu.top + i;
        if (r.svc) {
            GSvc& s = g.svc[r.i];
            const char* n = blec_uuid16_name(u16of(s.uuid));
            lv_obj_t* row = bl_row(gu.body, i * 24, sel, fmt("SVC %s", uuid_str(s.uuid)), nullptr, n ? bl_clip(n, 7) : "", fmt("%04X-%04X", s.start, s.end));
            if (!sel) ui_rect(row, 0, 0, 2, 23, P.ink);   // service marker
        } else {
            GChr& c = g.chr[r.i];
            const char* n = blec_uuid16_name(u16of(c.uuid));
            char props[8]; int k = 0;
            if (c.props & BLE_GATT_CHR_PROP_READ) props[k++] = 'R';
            if (c.props & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP)) props[k++] = 'W';
            if (c.props & BLE_GATT_CHR_PROP_NOTIFY) props[k++] = 'N';
            if (c.props & BLE_GATT_CHR_PROP_INDICATE) props[k++] = 'I';
            props[k] = 0;
            bl_row(gu.body, i * 24, sel, bl_clip(fmt(" %s %s", uuid_str(c.uuid), n ? n : ""), 14), props,
                   c.val[0] ? fmt(" %s", c.val) : (c.props & BLE_GATT_CHR_PROP_READ ? " ..." : " -"), nullptr);
        }
    }
    U();
}
static void render(bool force = true) {
    if (!gu.ok) { if (force) { lv_obj_clean(gu.body); bl_empty(gu.body, 30, "BLE FAIL", nullptr); } return; }
    if (g.state == GS_PICK) render_pick(force); else render_conn(force);
}
static void disconnect() {
    if (g.state != GS_PICK && g.state != GS_FAIL && g.state != GS_GONE) {
        if (g.state == GS_CONNECTING) ble_gap_conn_cancel();
        else ble_gap_terminate(g.conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}
static void connect() {
    blec_scan_stop();   // NimBLE will not start a connection while discovery runs
    L(); g.nsvc = g.nchr = 0; g.cur_svc = g.cur_read = 0; U();
    g.state = GS_CONNECTING; gu.sel = gu.top = 0;
    uint8_t own; ble_hs_id_infer_auto(0, &own);
    int rc = ble_gap_connect(own, &gu.target, 8000, nullptr, gap_cb, nullptr);
    if (rc) { g.state = GS_FAIL; g.err = rc; }
}
static void enter(lv_obj_t* root) {
    ui_title(root, 4, "GATT", "");
    gu.body = ui_body(root);
    if (!g.mx) g.mx = xSemaphoreCreateMutex();
    g.state = GS_PICK; gu.sel = gu.top = 0; memset(&gu.target, 0, sizeof gu.target); gu.scr.reset();
    // active: rows are labelled by name, which many connectable devices only send in the scan response
    gu.ok = blec_acquire(BLEC_SCAN | BLEC_GATT) && blec_scan_start(true, BLEC_DUTY_LIST);
    render(); keys();
}
static void leave() {
    disconnect();
    g.state = GS_PICK;
    blec_release(BLEC_SCAN | BLEC_GATT);
}
static bool key(Key k) {
    if (k == K_B_TAP) { if (gu.n) gu.sel = (gu.sel + 1) % gu.n; render(); return true; }
    if (k == K_A_TAP) {
        if (g.state == GS_PICK && gu.n) { connect(); render(); keys(); }
        else if (g.state == GS_DONE) {   // re-read every readable value
            L(); for (int i = 0; i < g.nchr; i++) { g.chr[i].read = false; g.chr[i].val[0] = 0; } g.cur_read = 0; U();
            g.state = GS_READING; read_next(); render();
        }
        return true;
    }
    if (k == K_B_HOLD && g.state != GS_PICK) {   // back to the device list
        disconnect(); g.state = GS_PICK; gu.sel = gu.top = 0;
        blec_scan_start(true, BLEC_DUTY_LIST); render(); keys();
        return true;
    }
    return false;
}
static void tick(uint32_t) {
    static int last_state = -1;
    // Screen off: the device list stops scanning; a connection in progress carries on, only drawing stops.
    int e = gu.scr.poll();
    if (e > 0 && g.state == GS_PICK) blec_scan_stop();
    if (gu.scr.off) return;
    if (e < 0) {
        if (g.state == GS_PICK && gu.ok) blec_scan_start(true, BLEC_DUTY_LIST);
        render(true); last_state = g.state; keys();
        return;
    }
    render(false);
    if (last_state != g.state) { last_state = g.state; keys(); }
}
static const App APP = {"ble.gatt", "GATT", 4, enter, leave, key, tick, false, 700};

void ble_gatt_register() { modules_add_child(4, &APP); }
