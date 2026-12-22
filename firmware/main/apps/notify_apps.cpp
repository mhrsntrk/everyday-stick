// 02 NOTIFY: iPhone notifications over ANCS (Apple Notification Center Service), incoming-call modal.
// Background service: with cfg notify_on=1 the stick keeps the shared NimBLE host up (ble_core), advertises to
// its bonded iPhone, and runs the ANCS client on the NimBLE task. The UI only reads a mutex-guarded ring.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "ble_core.h"
#include "ble_ui.h"
#include "xmod.h"
#include <M5Unified.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// ---------------- ANCS UUIDs (little-endian) ----------------
static const ble_uuid128_t U_ANCS = BLE_UUID128_INIT(0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4, 0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79);
static const ble_uuid128_t U_NS = BLE_UUID128_INIT(0xBD, 0x1D, 0xA2, 0x99, 0xE6, 0x25, 0x58, 0x8C, 0xD9, 0x42, 0x01, 0x63, 0x0D, 0x12, 0xBF, 0x9F);
static const ble_uuid128_t U_CP = BLE_UUID128_INIT(0xD9, 0xD9, 0xAA, 0xFD, 0xBD, 0x9B, 0x21, 0x98, 0xA8, 0x49, 0xE1, 0x45, 0xF3, 0xD8, 0xD1, 0x69);
static const ble_uuid128_t U_DS = BLE_UUID128_INIT(0xFB, 0x7B, 0x7C, 0xCE, 0x6A, 0xB3, 0x44, 0xBE, 0xB5, 0x4B, 0xD6, 0x24, 0xE9, 0xC6, 0xEA, 0x22);

enum { CAT_OTHER, CAT_CALL, CAT_MISSED, CAT_VOICEMAIL, CAT_SOCIAL, CAT_SCHEDULE, CAT_EMAIL, CAT_NEWS, CAT_HEALTH, CAT_FINANCE, CAT_LOCATION, CAT_MEDIA };
static const char* k_cat[] = {"OTHER", "CALL", "MISSED", "VOICEMAIL", "SOCIAL", "SCHEDULE", "EMAIL", "NEWS", "HEALTH", "FINANCE", "LOCATION", "MEDIA"};
enum { EF_SILENT = 1, EF_IMPORTANT = 2, EF_PREEXISTING = 4, EF_POSITIVE = 8, EF_NEGATIVE = 16 };

// ---------------- ring of notifications (newest first) ----------------
#define NRING 20
struct Notif {
    uint32_t uid; uint8_t cat, flags; bool fetched, unread, local; uint32_t t_ms;
    char app[13]; char title[33]; char sub[25]; char msg[129];
};
static SemaphoreHandle_t s_mx;
static Notif s_ring[NRING];
static int s_n = 0;
static uint32_t s_ver = 1;   // change counter (mostly under s_mx; UI only compares)
static volatile uint32_t s_call_uid = 0;      // pending incoming call (0 = none)
// cfg "notify_on", cached: loaded once on the UI thread at register, written only by set_on(). Read from the
// NimBLE task and the watchdog timer, which must never touch NVS.
static volatile bool s_notify_on = false;
static void L() { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void U() { xSemaphoreGive(s_mx); }
static int find_uid(uint32_t uid) { for (int i = 0; i < s_n; i++) if (s_ring[i].uid == uid) return i; return -1; }
static void ring_remove(int i) { memmove(&s_ring[i], &s_ring[i + 1], (s_n - i - 1) * sizeof(Notif)); s_n--; s_ver++; }
static Notif* ring_add(uint32_t uid, uint8_t cat, uint8_t flags, bool local) {
    int i = find_uid(uid);
    if (i >= 0) ring_remove(i);
    if (s_n == NRING) s_n--;    // drop the oldest
    memmove(&s_ring[1], &s_ring[0], s_n * sizeof(Notif));
    s_n++;
    Notif& n = s_ring[0];
    memset(&n, 0, sizeof n);
    n.uid = uid; n.cat = cat < 12 ? cat : 0; n.flags = flags; n.local = local; n.t_ms = now_ms();
    n.unread = !(flags & EF_PREEXISTING);
    snprintf(n.app, sizeof n.app, "%s", k_cat[n.cat]);
    s_ver++;
    return &n;
}
static void app_label(const char* bundle, char* out, int max) {
    static const struct { const char* id; const char* l; } k[] = {
        {"com.apple.MobileSMS", "MESSAGES"}, {"com.apple.mobilephone", "PHONE"}, {"com.apple.mobilecal", "CALENDAR"},
        {"com.apple.mobilemail", "MAIL"}, {"com.apple.reminders", "REMINDERS"}, {"com.apple.facetime", "FACETIME"},
        {"net.whatsapp.WhatsApp", "WHATSAPP"}, {"ph.telegra.Telegraph", "TELEGRAM"}, {"com.tinyspeck.chatlyio", "SLACK"},
        {"com.google.Gmail", "GMAIL"}, {"org.whispersystems.signal", "SIGNAL"}, {"com.microsoft.skype.teams", "TEAMS"},
        {"com.linkedin.LinkedIn", "LINKEDIN"}, {"com.burbn.instagram", "INSTAGRAM"}, {"com.apple.Passbook", "WALLET"},
        {"com.apple.Health", "HEALTH"}, {"com.apple.findmy", "FIND MY"}, {"com.apple.Home", "HOME"},
    };
    for (auto& e : k) if (!strcmp(bundle, e.id)) { snprintf(out, max, "%s", e.l); return; }
    const char* last = strrchr(bundle, '.');
    last = last ? last + 1 : bundle;
    if (!*last) return;
    int i = 0;
    for (; last[i] && i < max - 1; i++) { char c = last[i]; out[i] = (c >= 'a' && c <= 'z') ? c - 32 : (c >= 0x20 && c < 0x7F ? c : '?'); }
    out[i] = 0;
}

// ---------------- ANCS client (NimBLE task) ----------------
enum { PH_IDLE, PH_DISC_SVC, PH_DISC_CHR, PH_DISC_DSC, PH_SUB, PH_READY, PH_NONE };
static struct {
    volatile int conn = -1; volatile int phase = PH_IDLE;
    uint16_t s0, s1, ns, cp, ds, ns_cccd, ds_cccd;
    uint32_t q[24]; int qn;
    bool inflight; uint32_t inflight_uid, inflight_t;
    uint8_t buf[640]; int bn;
    int non_ancs_conn = -1;   // a link that has no ANCS (Mac): don't retry discovery on it
} an;

static void post_refresh(void*) { /* the NOTIFY app polls s_ver; nothing to do */ }
static void call_show(void*);
static void call_end(void*);

static SemaphoreHandle_t s_qmx;   // recursive: guards the fetch queue (NimBLE task + watchdog timer)
static void fetch_kick() {
    if (!s_qmx || !blec_ready()) return;   // host may have been torn down under the watchdog timer
    xSemaphoreTakeRecursive(s_qmx, portMAX_DELAY);
    struct G { ~G() { xSemaphoreGiveRecursive(s_qmx); } } g;
    if (an.phase != PH_READY || an.conn < 0) return;
    if (an.inflight && now_ms() - an.inflight_t > 5000) an.inflight = false;   // stale request
    if (an.inflight || !an.qn) return;
    uint32_t uid = an.q[0];
    memmove(&an.q[0], &an.q[1], (--an.qn) * sizeof(uint32_t));
    uint8_t c[] = {0x00, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                   0x00,               // app identifier
                   0x01, 32, 0x00,     // title, max 32
                   0x02, 24, 0x00,     // subtitle, max 24
                   0x03, 120, 0x00};   // message, max 120
    an.inflight = true; an.inflight_uid = uid; an.inflight_t = now_ms(); an.bn = 0;
    auto cb = [](uint16_t, const struct ble_gatt_error* e, struct ble_gatt_attr*, void*) -> int {
        if (e->status) { an.inflight = false; fetch_kick(); }   // e.g. 0xA3: notification already gone
        return 0;
    };
    if (ble_gattc_write_flat(an.conn, an.cp, c, sizeof c, cb, nullptr)) an.inflight = false;
}
static void enqueue(uint32_t uid) {
    xSemaphoreTakeRecursive(s_qmx, portMAX_DELAY);
    struct G { ~G() { xSemaphoreGiveRecursive(s_qmx); } } g;
    for (int i = 0; i < an.qn; i++) if (an.q[i] == uid) return;
    if (an.qn == 24) memmove(&an.q[0], &an.q[1], (--an.qn) * sizeof(uint32_t));
    an.q[an.qn++] = uid;
}
static void perform_action(uint32_t uid, int action) {
    if (an.phase != PH_READY || an.conn < 0) return;
    uint8_t c[] = {0x02, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24), (uint8_t)action};
    ble_gattc_write_flat(an.conn, an.cp, c, sizeof c, nullptr, nullptr);
}
static void ns_rx(const uint8_t* d, int n) {
    if (n < 8) return;
    uint8_t ev = d[0], fl = d[1], cat = d[2];
    uint32_t uid = d[4] | (d[5] << 8) | (d[6] << 16) | ((uint32_t)d[7] << 24);
    L();
    if (ev == 0 || ev == 1) {          // added / modified
        if (ev == 0 || find_uid(uid) < 0) ring_add(uid, cat, fl, false);
        else { int i = find_uid(uid); s_ring[i].flags = fl; }
        if (ev == 0 && cat == CAT_CALL && !(fl & EF_PREEXISTING)) s_call_uid = uid;
        U();
        enqueue(uid);
        fetch_kick();
    } else if (ev == 2) {               // removed
        int i = find_uid(uid);
        if (i >= 0) ring_remove(i);
        U();
        if (uid == s_call_uid) { s_call_uid = 0; ui_post(call_end, nullptr); }
    } else U();
}
static void apply_attrs(uint32_t uid, const char* app, const char* title, const char* sub, const char* msg) {
    L();
    int i = find_uid(uid);
    if (i >= 0) {
        Notif& n = s_ring[i];
        if (app[0]) app_label(app, n.app, sizeof n.app);
        blec_ascii(n.title, title, sizeof n.title);
        blec_ascii(n.sub, sub, sizeof n.sub);
        blec_ascii(n.msg, msg, sizeof n.msg);
        n.fetched = true; s_ver++;
    }
    bool call = uid == s_call_uid;
    U();
    printf("#EVT notify.add uid=%u\n", (unsigned)uid);
    if (call) ui_post(call_show, nullptr);
}
static void ds_rx(const uint8_t* d, int n) {
    if (!an.inflight) return;
    if (an.bn + n > (int)sizeof an.buf) { an.inflight = false; an.bn = 0; fetch_kick(); return; }
    memcpy(an.buf + an.bn, d, n); an.bn += n;
    // parse: cmd(1) uid(4) then 4 attributes in request order: id(1) len(2) data
    if (an.bn < 5 || an.buf[0] != 0x00) return;
    uint32_t uid = an.buf[1] | (an.buf[2] << 8) | (an.buf[3] << 16) | ((uint32_t)an.buf[4] << 24);
    static char vals[4][130];   // NimBLE host task only (notify_gap_event -> ds_rx): static keeps it off that stack
    for (auto& v : vals) v[0] = 0;
    int p = 5;
    for (int a = 0; a < 4; a++) {
        if (p + 3 > an.bn) return;                     // wait for more fragments
        int id = an.buf[p], len = an.buf[p + 1] | (an.buf[p + 2] << 8);
        if (p + 3 + len > an.bn) return;
        if (id < 4) { int k = len > 129 ? 129 : len; memcpy(vals[id], an.buf + p + 3, k); vals[id][k] = 0; }
        p += 3 + len;
    }
    an.inflight = false; an.bn = 0;
    apply_attrs(uid, vals[0], vals[1], vals[2], vals[3]);
    fetch_kick();
}

// ---- phone clock: Current Time Service (0x1805) on the iPhone, read once per connection after ANCS is ready.
// Local Time Information (0x2A0F) gives the zone + DST in 15-minute steps; Current Time (0x2A2B) is local time.
static int s_cts_tz = -1000;   // minutes east of UTC incl. DST, from 0x2A0F
static int cts_time_cb(uint16_t, const struct ble_gatt_error* e, struct ble_gatt_attr* a, void*) {
    if (e->status != 0 || !a || !a->om) return 0;
    uint8_t v[10] = {};
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(a->om, v, sizeof v, &n) || n < 7) return 0;
    struct tm tm = {};
    tm.tm_year = (v[0] | (v[1] << 8)) - 1900; tm.tm_mon = v[2] - 1; tm.tm_mday = v[3];
    tm.tm_hour = v[4]; tm.tm_min = v[5]; tm.tm_sec = v[6];
    if (tm.tm_year < 125 || tm.tm_mon < 0 || tm.tm_mon > 11) return 0;
    time_t local = mktime(&tm);   // TZ is UTC0 (time_init), so this is the local wall clock as if UTC
    int tz = s_cts_tz > -900 ? s_cts_tz : tz_offset_min();
    time_sync((int64_t)local - (int64_t)tz * 60, s_cts_tz, "phone");
    return 0;
}
static int cts_lti_cb(uint16_t conn, const struct ble_gatt_error* e, struct ble_gatt_attr* a, void*) {
    if (e->status == 0 && a && a->om) {
        uint8_t v[2] = {};
        uint16_t n = 0;
        if (!ble_hs_mbuf_to_flat(a->om, v, sizeof v, &n) && n >= 2 && (int8_t)v[0] != -128 && v[1] != 255)
            s_cts_tz = (int8_t)v[0] * 15 + v[1] * 15;
        return 0;
    }
    // done (or no 0x2A0F): read the time itself
    static const ble_uuid16_t U_CT = BLE_UUID16_INIT(0x2A2B);
    ble_gattc_read_by_uuid(conn, 1, 0xFFFF, &U_CT.u, cts_time_cb, nullptr);
    return 0;
}
static void cts_read(uint16_t conn) {
    static const ble_uuid16_t U_LTI = BLE_UUID16_INIT(0x2A0F);
    s_cts_tz = -1000;
    if (ble_gattc_read_by_uuid(conn, 1, 0xFFFF, &U_LTI.u, cts_lti_cb, nullptr)) printf("#EVT notify.err cts\n");
}

static int sub_cb(uint16_t, const struct ble_gatt_error* e, struct ble_gatt_attr* a, void* arg);
static void subscribe(int which) {   // 0: Data Source first (Apple's advice), 1: Notification Source
    static const uint8_t on[2] = {0x01, 0x00};
    uint16_t h = which == 0 ? (an.ds_cccd ? an.ds_cccd : an.ds + 1) : (an.ns_cccd ? an.ns_cccd : an.ns + 1);
    if (ble_gattc_write_flat(an.conn, h, on, 2, sub_cb, (void*)(intptr_t)which)) printf("#EVT notify.err subscribe\n");
}
static int sub_cb(uint16_t, const struct ble_gatt_error* e, struct ble_gatt_attr*, void* arg) {
    int which = (int)(intptr_t)arg;
    if (e->status) { printf("#EVT notify.err cccd %d status=%d\n", which, e->status); return 0; }
    if (which == 0) subscribe(1);
    else {
        an.phase = PH_READY; s_ver++; printf("#EVT notify.ready\n"); fetch_kick();
        cts_read((uint16_t)an.conn);
        // Discovery and subscription ran at the phone's fast interval; idle ANCS traffic is sparse, so ask for
        // 120-150 ms, latency 4, 5 s supervision (inside Apple's accessory guidelines).
        struct ble_gap_upd_params up = {};
        up.itvl_min = 96; up.itvl_max = 120; up.latency = 4; up.supervision_timeout = 500;
        int rc = ble_gap_update_params((uint16_t)an.conn, &up);
        if (rc) printf("#EVT notify.err conn params rc=%d\n", rc);
    }
    return 0;
}
static int dsc_cb(uint16_t, const struct ble_gatt_error* e, uint16_t chr_vh, const struct ble_gatt_dsc* d, void*) {
    if (e->status == 0 && d) {
        if (d->uuid.u.type == BLE_UUID_TYPE_16 && d->uuid.u16.value == 0x2902) {
            // assign to the closest characteristic value handle before it
            uint16_t best = 0;
            for (uint16_t vh : {an.ns, an.ds, an.cp}) if (vh && vh < d->handle && vh > best) best = vh;
            if (best == an.ns) an.ns_cccd = d->handle;
            else if (best == an.ds) an.ds_cccd = d->handle;
        }
    } else { an.phase = PH_SUB; subscribe(0); }
    (void)chr_vh;
    return 0;
}
static int chr_cb(uint16_t, const struct ble_gatt_error* e, const struct ble_gatt_chr* c, void*) {
    if (e->status == 0 && c) {
        if (!ble_uuid_cmp(&c->uuid.u, &U_NS.u)) an.ns = c->val_handle;
        else if (!ble_uuid_cmp(&c->uuid.u, &U_CP.u)) an.cp = c->val_handle;
        else if (!ble_uuid_cmp(&c->uuid.u, &U_DS.u)) an.ds = c->val_handle;
    } else {
        if (!an.ns || !an.cp || !an.ds) { an.phase = PH_NONE; printf("#EVT notify.err ancs chars missing\n"); return 0; }
        uint16_t lo = an.ns < an.ds ? an.ns : an.ds; if (an.cp < lo) lo = an.cp;
        an.phase = PH_DISC_DSC;
        if (ble_gattc_disc_all_dscs(an.conn, lo, an.s1, dsc_cb, nullptr)) { an.phase = PH_SUB; subscribe(0); }
    }
    return 0;
}
static int svc_cb(uint16_t conn, const struct ble_gatt_error* e, const struct ble_gatt_svc* s, void*) {
    if (e->status == 0 && s) { an.s0 = s->start_handle; an.s1 = s->end_handle; return 0; }
    if (an.s0) {
        an.phase = PH_DISC_CHR;
        ble_gattc_disc_all_chrs(an.conn, an.s0, an.s1, chr_cb, nullptr);
    } else {
        // Peer without ANCS (a Mac paired for the media remote): leave it to HID.
        printf("#EVT notify.noancs conn=%d\n", conn);
        an.non_ancs_conn = conn; an.conn = -1; an.phase = PH_IDLE; s_ver++;
    }
    return 0;
}
static void ancs_start(uint16_t conn) {
    if (an.conn >= 0 || conn == an.non_ancs_conn) return;
    an.conn = conn; an.phase = PH_DISC_SVC;
    an.s0 = an.s1 = an.ns = an.cp = an.ds = an.ns_cccd = an.ds_cccd = 0;
    an.qn = 0; an.inflight = false; an.bn = 0;
    ble_gattc_disc_svc_by_uuid(conn, &U_ANCS.u, svc_cb, nullptr);
}
void notify_gap_event(struct ble_gap_event* e) {
    if (!s_mx) return;
    switch (e->type) {
        case BLE_GAP_EVENT_ENC_CHANGE:
            if (e->enc_change.status == 0 && s_notify_on) ancs_start(e->enc_change.conn_handle);
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            if (e->disconnect.conn.conn_handle == an.conn) {
                an.conn = -1; an.phase = PH_IDLE; an.inflight = false; s_ver++;
                if (s_call_uid) { s_call_uid = 0; ui_post(call_end, nullptr); }
            }
            if (e->disconnect.conn.conn_handle == an.non_ancs_conn) an.non_ancs_conn = -1;
            break;
        case BLE_GAP_EVENT_NOTIFY_RX: {
            if (e->notify_rx.conn_handle != an.conn) break;
            static uint8_t b[256];   // NimBLE host task only (GAP callback): static keeps it off that stack
            uint16_t n = 0;
            ble_hs_mbuf_to_flat(e->notify_rx.om, b, sizeof b, &n);
            if (e->notify_rx.attr_handle == an.ns) ns_rx(b, n);
            else if (e->notify_rx.attr_handle == an.ds) ds_rx(b, n);
            break;
        }
        default: break;
    }
    (void)post_refresh;
}

// ---------------- background service ----------------
static bool s_svc_on = false;
static volatile bool s_restart_posted = false;
static esp_timer_handle_t s_wd;
static volatile bool s_paused = false;
static void svc_start(void* = nullptr) {
    s_restart_posted = false;
    if (!s_notify_on || s_paused) return;
    blec_set_battery(power_info().pct);
    if (blec_acquire(BLEC_NOTIFY)) { blec_periph_want(BLEC_NOTIFY, true); s_svc_on = true; }
    s_ver++;
}
static void svc_stop() {
    if (s_svc_on || (blec_owners() & BLEC_NOTIFY)) blec_release(BLEC_NOTIFY);
    s_svc_on = false; an.conn = -1; an.phase = PH_IDLE; s_ver++;
}
static void wd_cb(void*) {
    // Timer task. Wi-Fi apps take the radio (core ble_down); bring ANCS back once the radio is free again.
    if (s_notify_on && !s_paused && g_radio == R_NONE && !s_restart_posted) { s_restart_posted = true; ui_post(svc_start, nullptr); }
    fetch_kick();
}
void notify_pause(bool on) {
    if (on == s_paused) return;
    s_paused = on;
    if (on) svc_stop(); else svc_start();
}
static void wd_run(bool on) {   // the 2 s watchdog runs only while the service is on
    if (!s_wd) return;
    bool active = esp_timer_is_active(s_wd);
    if (on && !active) esp_timer_start_periodic(s_wd, 2000000);
    else if (!on && active) esp_timer_stop(s_wd);
}
static void set_on(bool on) {
    cfg_set_int("notify_on", on ? 1 : 0);
    s_notify_on = on;
    wd_run(on);
    if (on) svc_start(); else svc_stop();
    printf("#EVT notify.%s\n", on ? "on" : "off");
}
static const char* info() {
    if (!s_notify_on) return "--";
    static char b[6]; int u = 0;
    L(); for (int i = 0; i < s_n; i++) if (s_ring[i].unread) u++; U();
    snprintf(b, sizeof b, "%d", u > 99 ? 99 : u);
    return b;
}

// =====================================================================
// NOTIFY screen
// =====================================================================
static struct { lv_obj_t* body; int page; uint32_t ver; uint32_t page_uid; uint32_t drawn_s; uint32_t drawn_link; } nu;
// Pairing-window and link state the status page shows (countdown, CONNECTING, link count), packed for a compare.
static uint32_t nu_link_sig() {
    return (uint32_t)blec_pair_left_s() | ((uint32_t)(an.conn >= 0) << 8) | ((uint32_t)an.phase << 9) |
           ((uint32_t)blec_periph_links() << 12);
}

static void wrap_lines(const char* s, char out[4][19], int* nl) {
    BlLines Lw; Lw.wrap(s);
    *nl = Lw.n > 4 ? 4 : Lw.n;
    for (int i = 0; i < *nl; i++) strcpy(out[i], Lw.l[i]);
    if (Lw.n > 4) { int l = strlen(out[3]); if (l > 16) l = 16; out[3][l] = '.'; out[3][l + 1] = '.'; out[3][l + 2] = 0; }
}
static const char* age_str(uint32_t t) {
    uint32_t s = (now_ms() - t) / 1000;
    if (s < 60) return "NOW";
    if (s < 3600) return fmt("%uM", (unsigned)(s / 60));
    return fmt("%uH", (unsigned)(s / 3600));
}
static void nu_keys(bool status_page) {
    if (!s_notify_on) ui_keys("ON", false, "", false);
    else if (status_page) ui_keys(blec_pair_open_now() ? "" : "PAIR", false, s_n ? "NEXT" : "", false);
    else ui_keys("CLEAR", true, "NEXT", false);
}
static void render_status() {
    lv_obj_t* b = nu.body;
    if (!s_notify_on) {
        ui_title_sub("OFF");
        ui_text(b, 4, 8, "OFF", S22, P.ink);
        ui_text(b, 4, 38, "IPHONE ALERTS AND\nCALLS OVER BLE.\nKEEPS BLUETOOTH\nON IN BACKGROUND.", S11, P.soft);
        ui_dash(b, 4, 98, SCR_W - 8);
        ui_text(b, 4, 106, "TAP A: TURN ON", S11, P.ink);
        return;
    }
    int bonds = blec_bond_count();
    bool win = blec_pair_open_now();
    const char* stamp; const char* big;
    if (an.phase == PH_READY) { stamp = "LINKED"; big = "LINKED"; }
    else if (an.conn >= 0) { stamp = "CONNECTING"; big = "LINKING"; }
    else if (win) { stamp = "PAIRING"; big = "PAIR"; }
    else if (bonds > 0) { stamp = "WAITING"; big = "WAITING"; }
    else { stamp = "NOT PAIRED"; big = "PAIR"; }
    ui_title_sub(win ? fmt("PAIR %dS", blec_pair_left_s()) : (s_n ? fmt("%d/%d", s_n + 1, s_n + 1) : ""));
    ui_stamp(b, 4, 8, stamp, P.ink);
    ui_text(b, 4, 28, big, S22, P.ink);
    int y = 58;
    if (an.phase == PH_READY) {
        ui_text(b, 4, y, s_n ? "ALL ALERTS SEEN." : "NO ALERTS YET.", S11, P.ink); y += 13;
    } else if (win || bonds <= 0) {
        ui_text(b, 4, y, win ? "PAIR FROM IPHONE\nBLUETOOTH SETTINGS\nTHEN HOLD A HERE\nIF CODES MATCH." : "TAP A, THEN PAIR\nFROM IPHONE\nBLUETOOTH SETTINGS", S11, P.ink);
        y += win ? 52 : 39;
    } else {
        ui_text(b, 4, y, "IPHONE NOT IN\nRANGE OR BT OFF.", S11, P.ink); y += 26;
    }
    ui_text(b, 4, y + 4, "everyday-stick", S11, P.soft);
    ui_dash(b, 4, 128, SCR_W - 8);
    ui_text(b, 4, 136, "HOLD A: TURN OFF", S11, P.soft);
    if (bonds > 0) ui_text(b, 4, 149, fmt("%d BONDED", bonds), S11, P.soft);
}
static void render() {
    lv_obj_clean(nu.body);
    nu.drawn_s = now_ms() / 1000;
    nu.drawn_link = nu_link_sig();
    L();
    int n = s_n;
    // keep showing the same notification when the ring shifts
    if (nu.page_uid) { int i = find_uid(nu.page_uid); if (i >= 0) nu.page = i; }
    if (nu.page > n) nu.page = n;
    bool status = nu.page >= n;   // last page: service status / pairing (also shown when off)
    if (status) { U(); nu.page_uid = 0; render_status(); nu_keys(true); return; }
    Notif c = s_ring[nu.page];
    s_ring[nu.page].unread = false;
    Notif nx; bool has_next = nu.page + 1 < n; if (has_next) nx = s_ring[nu.page + 1];
    U();
    nu.page_uid = c.uid;
    ui_title_sub(fmt("%d/%d", nu.page + 1, n));
    lv_obj_t* b = nu.body;
    ui_stamp(b, 4, 8, c.app[0] ? c.app : k_cat[c.cat], P.ink);
    ui_text_r(b, SCR_W - 4, 8, age_str(c.t_ms), S11, P.soft);
    ui_text(b, 4, 28, bl_clip(c.fetched || c.local ? (c.title[0] ? c.title : c.app) : "...", 9), S22, P.ink);
    char lines[4][19]; int nl = 0;
    const char* body = c.msg[0] ? c.msg : c.sub;
    wrap_lines(body, lines, &nl);
    for (int i = 0; i < nl; i++) ui_text(b, 4, 58 + i * 13, lines[i], S11, P.ink);
    ui_dash(b, 4, 122, SCR_W - 8);
    if (has_next) {
        ui_text(b, 4, 130, bl_clip(fmt("NEXT: %s", nx.app[0] ? nx.app : k_cat[nx.cat]), 18), S11, P.soft);
        ui_text(b, 4, 143, bl_clip(nx.title[0] ? nx.title : nx.msg, 18), S11, P.soft);
    } else ui_text(b, 4, 130, "LAST ONE", S11, P.soft);
    nu_keys(false);
}
// Wi-Fi apps, glance, OTA and memo uploads take the radio from BLE and drop Wi-Fi when they finish.
// Without this, notifications stayed off until the NOTIFY screen was opened again.
void notify_keepalive(uint32_t now) {
    static uint32_t last = 0;
    if (!s_notify_on || s_paused || now - last < 3000) return;
    last = now;
    if (g_radio != R_NONE || netjob_busy()) return;
    const App* a = nav_current();
    if (a && (!strncmp(a->id, "wifi.", 5) || !strncmp(a->id, "glance.", 7) || !strcmp(a->id, "utils.system"))) return;
    printf("#EVT notify.resume\n");
    svc_start();
}
static void nu_enter(lv_obj_t* root) {
    ui_title(root, 2, "NOTIFY", "");
    nu.body = ui_body(root);
    nu.page = 0; nu.page_uid = 0;
    nu.ver = s_ver;
    if (s_notify_on && g_radio != R_BLE) svc_start();
    render();
}
static bool nu_key(Key k) {
    bool on = s_notify_on;
    L(); int n = s_n; U();
    bool status = nu.page >= n;
    if (status && !on) { if (k == K_A_TAP) { set_on(true); render(); return true; } return false; }
    if (k == K_B_TAP) { if (n) { nu.page = (nu.page + 1) % (n + 1); nu.page_uid = 0; render(); } return true; }
    if (status) {
        if (k == K_A_TAP && !blec_pair_open_now()) { if (blec_ready()) blec_pair_open(60); render(); return true; }
        if (k == K_A_HOLD) { set_on(false); render(); return true; }
        return false;
    }
    if (k == K_A_HOLD) {   // CLEAR: negative action on the phone (clears it there too) + drop locally
        L();
        int i = nu.page < s_n ? nu.page : -1;
        uint32_t uid = i >= 0 ? s_ring[i].uid : 0; bool local = i >= 0 && s_ring[i].local; bool neg = i >= 0 && (s_ring[i].flags & EF_NEGATIVE);
        if (i >= 0) ring_remove(i);
        U();
        if (uid && !local && neg) perform_action(uid, 1);
        printf("#EVT notify.clear uid=%u phone=%d\n", (unsigned)uid, !local && neg);
        nu.page_uid = 0; render();
        return true;
    }
    return false;
}
static void nu_tick(uint32_t) {
    // Redraw when the pairing countdown or link state changes (once a second while pairing), not every 500 ms
    // tick; this also catches the window closing.
    bool link = nu_link_sig() != nu.drawn_link;
    if (nu.ver != s_ver || now_ms() / 1000 - nu.drawn_s >= 30 || link) { nu.ver = s_ver; render(); }
}
static const App APP_NOTIFY = {"notify.list", "NOTIFY", 2, nu_enter, nullptr, nu_key, nu_tick, false, 500};

// =====================================================================
// CALL (modal): INCOMING, caller, ring meter. Tap any: silence. Hold A: answer. Hold B: reject.
// =====================================================================
static struct { lv_obj_t* body; lv_obj_t* l_time; lv_obj_t* bars[9]; uint32_t uid, t0, last_ring; bool silenced, spk, local; int phase; char sub[12]; } cl;
extern const App NOTIFY_CALL_APP;

static void cl_enter(lv_obj_t* root) {
    ui_title(root, 2, "CALL", "", true);
    cl.body = ui_body(root);
    Notif c = {};
    L(); int i = find_uid(s_call_uid); if (i >= 0) c = s_ring[i]; U();
    cl.uid = s_call_uid; cl.local = c.local; cl.t0 = c.t_ms ? c.t_ms : now_ms(); cl.silenced = false; cl.phase = 0; cl.last_ring = 0;
    ui_stamp(cl.body, 4, 8, "INCOMING", P.ink);
    ui_text(cl.body, 4, 28, bl_clip(c.title[0] ? c.title : "UNKNOWN", 9), S22, P.ink);
    snprintf(cl.sub, sizeof cl.sub, "%.10s", c.sub[0] ? c.sub : "CALL");
    for (char* p = cl.sub; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    cl.l_time = ui_text(cl.body, 4, 56, fmt("%s \xC2\xB7 0:00", cl.sub), S11, P.soft);
    static const int h[9] = {6, 10, 14, 18, 22, 18, 14, 10, 6};
    for (int k = 0; k < 9; k++) cl.bars[k] = ui_rect(cl.body, 4 + k * 12, 75 + 22 - h[k], 9, h[k], k == 4 ? P.orange : P.ink);
    ui_dash(cl.body, 4, 109, SCR_W - 8);
    ui_text(cl.body, 4, 117, "TAP ANY:", S11, P.soft); ui_text(cl.body, 4 + 9 * 7, 117, "SILENCE", S11, P.ink);
    ui_text(cl.body, 4, 130, "HOLD A:", S11, P.soft); ui_text(cl.body, 4 + 8 * 7, 130, "ANSWER", S11, P.ink);
    ui_text(cl.body, 4, 143, "HOLD B:", S11, P.soft); ui_text(cl.body, 4 + 8 * 7, 143, "REJECT", S11, P.ink);
    ui_keys("ANSWER", true, "REJECT", true);
    M5.Speaker.begin(); M5.Speaker.setVolume(160); cl.spk = true;
    power_activity();
}
static void cl_leave() {
    if (cl.spk) { M5.Speaker.stop(); M5.Speaker.end(); cl.spk = false; }
}
static void cl_answer(int action) {
    uint32_t uid = cl.uid;
    if (!cl.local) perform_action(uid, action);
    printf("#EVT notify.call %s uid=%u\n", action == 0 ? "answer" : "reject", (unsigned)uid);
    if (cl.local) { L(); int i = find_uid(uid); if (i >= 0) ring_remove(i); U(); }
    s_call_uid = 0;
    nav_back();
}
static bool cl_key(Key k) {
    if (k == K_A_TAP || k == K_B_TAP) { cl.silenced = true; if (cl.spk) M5.Speaker.stop(); printf("#EVT notify.call silence\n"); return true; }
    if (k == K_A_HOLD) { cl_answer(0); return true; }
    if (k == K_B_HOLD) { cl_answer(1); return true; }
    return true;   // modal: swallow everything else
}
static void cl_tick(uint32_t now) {
    uint32_t s = (now - cl.t0) / 1000;
    ui_set_textf(cl.l_time, "%s \xC2\xB7 %u:%02u", cl.sub, (unsigned)(s / 60), (unsigned)(s % 60));
    cl.phase = (cl.phase + 1) % 9;   // the live (orange) bar sweeps while it rings
    for (int k = 0; k < 9; k++) lv_obj_set_style_bg_color(cl.bars[k], k == cl.phase ? P.orange : P.ink, 0);
    if (!cl.silenced && cl.spk && now - cl.last_ring > 1500) {
        cl.last_ring = now;
        M5.Speaker.tone(1400, 300);
    }
}
extern const App NOTIFY_CALL_APP;
const App NOTIFY_CALL_APP = {"notify.call", "CALL", 2, cl_enter, cl_leave, cl_key, cl_tick, true, 250};

static void call_show(void*) {
    if (!s_call_uid) return;
    power_activity();
    if (nav_current() == &NOTIFY_CALL_APP) return;   // already ringing
    nav_push(&NOTIFY_CALL_APP);
}
static void call_end(void*) {
    if (nav_current() == &NOTIFY_CALL_APP) { printf("#EVT notify.call ended\n"); nav_back(); }
}

// =====================================================================
// CLI
// =====================================================================
static int cat_parse(const char* s) {
    if (s[0] >= '0' && s[0] <= '9') return atoi(s) % 12;
    static const struct { const char* n; int c; } a[] = {{"call", CAT_CALL}, {"missed", CAT_MISSED}, {"voicemail", CAT_VOICEMAIL},
        {"msg", CAT_SOCIAL}, {"social", CAT_SOCIAL}, {"sms", CAT_SOCIAL}, {"schedule", CAT_SCHEDULE}, {"cal", CAT_SCHEDULE},
        {"email", CAT_EMAIL}, {"mail", CAT_EMAIL}, {"news", CAT_NEWS}, {"health", CAT_HEALTH}, {"finance", CAT_FINANCE},
        {"location", CAT_LOCATION}, {"media", CAT_MEDIA}};
    for (auto& e : a) if (!strcasecmp(s, e.n)) return e.c;
    return CAT_OTHER;
}
// notify.inject <cat> <title, '_' = space> <message...>
static void c_inject(int argc, char** argv) {
    if (argc < 3) { printf("usage: notify.inject <call|msg|email|cal|news|other|0-11> <Title_With_Underscores> <message...>\n"); return; }
    static uint32_t seq = 0x80000000u;
    int cat = cat_parse(argv[1]);
    char title[40]; snprintf(title, sizeof title, "%s", argv[2]);
    for (char* p = title; *p; p++) if (*p == '_') *p = ' ';
    char msg[200] = ""; int n = 0;
    for (int i = 3; i < argc && n < (int)sizeof msg - 1; i++) n += snprintf(msg + n, sizeof msg - n, "%s%s", i > 3 ? " " : "", argv[i]);
    uint32_t uid = ++seq;
    L();
    Notif* x = ring_add(uid, cat, EF_POSITIVE | EF_NEGATIVE, true);
    static const char* applab[] = {"OTHER", "PHONE", "PHONE", "PHONE", "MESSAGES", "CALENDAR", "MAIL", "NEWS", "HEALTH", "FINANCE", "LOCATION", "MEDIA"};
    snprintf(x->app, sizeof x->app, "%s", applab[cat]);
    blec_ascii(x->title, title, sizeof x->title);
    blec_ascii(x->msg, msg, sizeof x->msg);
    if (cat == CAT_CALL) snprintf(x->sub, sizeof x->sub, "mobile");
    x->fetched = true;
    if (cat == CAT_CALL) s_call_uid = uid;
    U();
    printf("injected uid=%u cat=%s\n", (unsigned)uid, k_cat[cat]);
    if (cat == CAT_CALL) call_show(nullptr);
}
static void c_notify(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "on")) set_on(true);
    else if (!strcmp(sub, "off")) set_on(false);
    else if (!strcmp(sub, "pair")) { if (blec_ready()) blec_pair_open(argc > 2 ? atoi(argv[2]) : 60); else printf("ERR ble off\n"); }
    else if (!strcmp(sub, "clear")) { L(); s_n = 0; s_ver++; U(); }
    else if (!strcmp(sub, "end")) {   // simulate the phone removing the ringing call
        uint32_t u = s_call_uid;
        if (u) { L(); int i = find_uid(u); if (i >= 0) ring_remove(i); U(); s_call_uid = 0; call_end(nullptr); }
        printf("ended=%u\n", (unsigned)u);
        return;
    }
    static const char* ph[] = {"idle", "disc_svc", "disc_chr", "disc_dsc", "subscribe", "ready", "none"};
    L();
    printf("notify on=%d svc=%d ancs=%s conn=%d links=%d enc=%d bonds=%d pair_window=%ds count=%d call=%u queue=%d\n",
           (int)s_notify_on, s_svc_on, ph[an.phase], an.conn, blec_periph_links(), blec_periph_encrypted(),
           blec_bond_count(), blec_pair_left_s(), s_n, (unsigned)s_call_uid, an.qn);
    for (int i = 0; i < s_n; i++)
        printf("%d uid=%u cat=%s app=%s unread=%d local=%d title=\"%s\" msg=\"%s\"\n", i, (unsigned)s_ring[i].uid, k_cat[s_ring[i].cat],
               s_ring[i].app, s_ring[i].unread, s_ring[i].local, s_ring[i].title, s_ring[i].msg);
    U();
}

void notify_apps_register() {
    s_mx = xSemaphoreCreateMutex();
    s_qmx = xSemaphoreCreateRecursiveMutex();
    modules_add_child(2, &APP_NOTIFY);
    apps_register(&NOTIFY_CALL_APP);   // pushed on incoming calls, not listed in the module
    modules_set_info(2, info);
    cli_register("notify.inject", c_inject, "notify.inject <cat> <Title_Words> <message...>");
    cli_register("notify", c_notify, "notify [status|on|off|pair [s]|clear|end]");
    s_notify_on = cfg_get_int("notify_on", 0) != 0;   // the only NVS read; set_on() keeps it current
    esp_timer_create_args_t a = {}; a.callback = wd_cb; a.name = "notifywd";
    esp_timer_create(&a, &s_wd);
    wd_run(s_notify_on);
    if (s_notify_on) ui_post(svc_start, nullptr);   // boot: start once the UI loop runs
}
