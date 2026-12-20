// 04 BLE > TRACKERS: unwanted-tracker detector (Find My, Tile, SmartTag, Chipolo, Google FMDN, DULT).
// A tracker is FOLLOWING when it is seen in >= 3 ten-minute buckets spanning >= 30 min, or in >= 2 of the
// places the user marked (tap A = "new place") at least 10 min apart. Tracker history lives in RAM and
// survives leaving the app; it is only collected while this app (or the finder) is on screen.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "ble_core.h"
#include "ble_ui.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

enum TKind : uint8_t { TK_NONE, TK_FINDMY, TK_TILE, TK_SMARTTAG, TK_CHIPOLO, TK_FMDN, TK_DULT };
static const char* tk_name(int k) {
    static const char* n[] = {"", "FINDMY", "TILE", "SMARTTAG", "CHIPOLO", "GOOGLE TAG", "DULT TAG"};
    return n[k];
}
enum Owner : uint8_t { OW_UNKNOWN, OW_NEAR, OW_AWAY };

#define TRK_MAX 24
#define SIGHT_MAX 12
struct Sight { uint32_t t; uint8_t place; };
struct Trk {
    bool used;
    uint8_t kind, owner;
    uint8_t key[6];
    ble_addr_t addr;
    int8_t rssi;
    uint32_t first_s, last_s;
    Sight s[SIGHT_MAX];
    uint8_t ns;
};
static Trk s_trk[TRK_MAX];
static uint8_t s_place = 1;          // current place id (tap A increments)
static uint32_t s_place_t[16];       // when each place was marked

// ---------------- ignore list (cfg "ble_ign": 12-hex keys, comma separated, max 10) ----------------
static uint8_t s_ign[10][6];
static int s_nign = -1;
static void ign_load() {
    if (s_nign >= 0) return;
    s_nign = 0;
    char b[140];
    if (!cfg_get("ble_ign", b, sizeof b)) return;
    for (char* t = strtok(b, ","); t && s_nign < 10; t = strtok(nullptr, ","))
        if (blec_hex(t, s_ign[s_nign], 6) == 6) s_nign++;
}
static void ign_save() {
    char b[140]; int n = 0; b[0] = 0;
    for (int i = 0; i < s_nign; i++) n += snprintf(b + n, sizeof b - n, "%s%02X%02X%02X%02X%02X%02X", i ? "," : "",
                                                   s_ign[i][0], s_ign[i][1], s_ign[i][2], s_ign[i][3], s_ign[i][4], s_ign[i][5]);
    cfg_set("ble_ign", b);
}
static bool ign_has(const uint8_t* k) { ign_load(); for (int i = 0; i < s_nign; i++) if (!memcmp(s_ign[i], k, 6)) return true; return false; }
static void ign_add(const uint8_t* k) {
    ign_load();
    if (ign_has(k)) return;
    if (s_nign == 10) { memmove(s_ign[0], s_ign[1], 9 * 6); s_nign = 9; }
    memcpy(s_ign[s_nign++], k, 6);
    ign_save();
}

// ---------------- classification ----------------
static int classify(const BleDev& v, uint8_t* key, uint8_t* owner) {
    memcpy(key, v.addr.val, 6);
    *owner = OW_UNKNOWN;
    uint16_t c; int l; const uint8_t* m = dev_manuf(v, &c, &l);
    if (m && c == 0x004C && l >= 2 && m[0] == 0x12) {
        // Find My offline finding. Length 0x19: separated from owner (full key, address+key stable ~24 h).
        // Length 0x02: near owner (address rotates every ~15 min, no key in payload).
        if (m[1] == 0x19 && l >= 9) { *owner = OW_AWAY; memcpy(key, m + 3, 6); }   // public-key bytes 6..11
        else *owner = OW_NEAR;
        return TK_FINDMY;
    }
    const uint8_t* e = dev_svc_data16(v, 0xFEAA, &l);
    if (e && l >= 7 && (e[0] == 0x40 || e[0] == 0x41)) {   // Google Find My Device network frame
        memcpy(key, e + 1, 6);                              // ephemeral id prefix
        *owner = e[0] == 0x41 ? OW_AWAY : OW_NEAR;          // 0x41: unwanted-tracking-protection mode
        return TK_FMDN;
    }
    if (dev_has_uuid16(v, 0xFEED) || dev_has_uuid16(v, 0xFEEC) || dev_has_uuid16(v, 0xFD84)) return TK_TILE;
    if (dev_svc_data16(v, 0xFD5A, &l)) return TK_SMARTTAG;
    if (dev_has_uuid16(v, 0xFE33)) return TK_CHIPOLO;
    if (dev_svc_data16(v, 0xFCB2, &l)) { *owner = OW_AWAY; return TK_DULT; }   // DULT: only sent when separated
    return TK_NONE;
}

static int nbuckets(const Trk& t) {
    int n = 0; uint32_t last = 0xFFFFFFFF;
    for (int i = 0; i < t.ns; i++) { uint32_t b = t.s[i].t / 600; if (b != last) { n++; last = b; } }
    return n;
}
static int nplaces(const Trk& t) {
    uint32_t mask = 0;
    for (int i = 0; i < t.ns; i++) mask |= 1u << (t.s[i].place & 31);
    return __builtin_popcount(mask);
}
static bool following(const Trk& t) {
    // A tracker still near its owner moves with that person (a partner, a colleague, your own kit);
    // like Apple's and Google's alerts, only trackers separated from their owner can be "following".
    if (t.owner == OW_NEAR) return false;
    uint32_t span = t.last_s - t.first_s;
    if (nbuckets(t) >= 3 && span >= 30 * 60) return true;
    if (nplaces(t) >= 2 && span >= 10 * 60) return true;
    return false;
}
static void record(Trk& t, uint32_t now) {
    if (t.ns) {
        Sight& l = t.s[t.ns - 1];
        if (l.t / 600 == now / 600 && l.place == s_place) return;
    }
    if (t.ns == SIGHT_MAX) { memmove(&t.s[1], &t.s[2], (SIGHT_MAX - 2) * sizeof(Sight)); t.ns--; }   // keep the first
    t.s[t.ns++] = {now, s_place};
}
static void ingest() {
    BleDev* s = bl_snapbuf();
    int n = blec_snapshot_unsorted(s, BLEC_MAX_DEVS, 3000);   // only devices heard in the last 3 s matter
    uint32_t now = blec_clock_s(), ms = now_ms();
    for (int i = 0; i < n; i++) {
        if (ms - s[i].last_ms > 3000) continue;
        uint8_t key[6], owner;
        int k = classify(s[i], key, &owner);
        if (!k) continue;
        int idx = -1, freei = -1;
        for (int j = 0; j < TRK_MAX; j++) {
            if (s_trk[j].used && s_trk[j].kind == k && !memcmp(s_trk[j].key, key, 6)) { idx = j; break; }
            if (!s_trk[j].used && freei < 0) freei = j;
        }
        if (idx < 0) {
            if (freei < 0) {   // evict the stalest non-following entry
                for (int j = 0; j < TRK_MAX; j++)
                    if (!following(s_trk[j]) && (freei < 0 || s_trk[j].last_s < s_trk[freei].last_s)) freei = j;
                if (freei < 0) freei = 0;
            }
            idx = freei;
            memset(&s_trk[idx], 0, sizeof(Trk));
            s_trk[idx].used = true; s_trk[idx].kind = k; memcpy(s_trk[idx].key, key, 6); s_trk[idx].first_s = now;
            printf("#EVT ble.tracker new %s %s\n", tk_name(k), blec_addr_str(s[i].addr));
        }
        Trk& t = s_trk[idx];
        bool was = following(t);
        t.addr = s[i].addr; t.rssi = s[i].rssi_avg; t.owner = owner; t.last_s = now;
        record(t, now);
        if (!was && following(t) && !ign_has(t.key)) printf("#EVT ble.tracker following %s %s\n", tk_name(k), blec_addr_str(t.addr));
    }
    for (auto& t : s_trk) if (t.used && now - t.last_s > 3 * 3600) t.used = false;   // forget after 3 h unseen
}

// ---------------- UI ----------------
static struct { lv_obj_t* body; bool ok; int focus; int order[TRK_MAX]; int n; uint32_t flash_until; uint32_t sig; BlScreen scr; } tr;

static void build_order() {
    // active (seen in the last 5 min), not ignored; following first, then most recent
    tr.n = 0;
    uint32_t now = blec_clock_s();
    for (int i = 0; i < TRK_MAX; i++)
        if (s_trk[i].used && now - s_trk[i].last_s < 300 && !ign_has(s_trk[i].key)) tr.order[tr.n++] = i;
    for (int i = 1; i < tr.n; i++) {
        int x = tr.order[i], j = i - 1;
        auto rank = [](int a) { return (following(s_trk[a]) ? 1000000000u : 0u) + s_trk[a].first_s / 2; };
        while (j >= 0 && rank(tr.order[j]) < rank(x)) { tr.order[j + 1] = tr.order[j]; j--; }
        tr.order[j + 1] = x;
    }
    if (tr.focus > tr.n) tr.focus = 0;   // focus == n is the NEW PLACE page
}
static void keys() {
    if (tr.focus < tr.n) ui_keys("FIND", false, "NEXT", false);
    else ui_keys("PLACE", false, tr.n ? "NEXT" : "", false);
}
// Everything render() shows, so a tick rebuilds only when something on screen would change.
static uint32_t signature() {
    BlSig g;
    g.i(tr.n); g.i(tr.focus); g.i(s_place); g.i(now_ms() > tr.flash_until); g.i(time_valid());
    g.i((int)(blec_clock_s() - now_ms() / 1000));   // test-clock skew moves the timeline labels
    if (!tr.n) { ign_load(); g.i(s_nign); return g.h; }
    if (tr.focus >= tr.n) return g.h;
    const Trk& t = s_trk[tr.order[tr.focus]];
    g.i(tr.order[tr.focus]); g.i(t.kind); g.addr(t.addr); g.rssi(t.rssi); g.i(t.owner); g.i(following(t));
    g.i((t.last_s - t.first_s) / 60); g.i(nplaces(t)); g.i(nbuckets(t)); g.i(t.ns);
    if (t.ns) { g.i(t.s[0].t / 60); g.i(t.s[t.ns / 2].t / 60); g.i(t.s[t.ns - 1].t / 60); }
    int ofol = 0;
    for (int i = 0; i < tr.n; i++) if (i != tr.focus && following(s_trk[tr.order[i]])) ofol++;
    g.i(ofol);
    return g.h;
}
static void render(bool force = true) {
    if (!tr.ok) { if (force) { lv_obj_clean(tr.body); bl_empty(tr.body, 30, "BLE FAIL", nullptr); } return; }
    build_order();
    uint32_t sig = signature();
    if (!force && sig == tr.sig) return;
    tr.sig = sig;
    keys();   // the strip depends on the page (tracker or NEW PLACE), which moves as trackers come and go
    lv_obj_clean(tr.body);
    if (now_ms() > tr.flash_until) ui_title_sub(s_place > 1 ? fmt("P%d", s_place) : "");
    if (tr.focus >= tr.n) {   // no trackers, or the NEW PLACE page at the end of the B cycle
        ui_text(tr.body, 4, 5, tr.n ? "NEW PLACE" : "CLEAR", S22, P.ink);
        ui_text(tr.body, 4, 33, tr.n ? fmt("%d NEARBY \xC2\xB7 P%d", tr.n, s_place)
                                     : s_place > 1 ? fmt("NO TRACKERS \xC2\xB7 P%d", s_place) : "NO TRACKERS NEARBY", S11, P.soft);
        ui_hline(tr.body, 0, 46, SCR_W, P.ink);
        ui_text(tr.body, 4, 56, "TAP A: NEW PLACE", S11, P.ink);
        ui_text(tr.body, 4, 70, "WHEN YOU MOVE ON.", S11, P.soft);
        ui_dash(tr.body, 4, 90, SCR_W - 8);
        ui_text(tr.body, 4, 98, "FOLLOWING = SEEN\n3X OVER 30 MIN, OR\nAT 2 PLACES.", S11, P.soft);
        int ign = 0; ign_load(); ign = s_nign;
        if (ign) ui_text(tr.body, 4, 148, fmt("%d IGNORED", ign), S11, P.soft);
        return;
    }
    Trk& t = s_trk[tr.order[tr.focus]];
    bool fol = following(t);
    uint32_t mins = (t.last_s - t.first_s) / 60;
    int pl = nplaces(t);
    const char* detail = pl > 1 ? fmt("%u MIN \xC2\xB7 %d PLACES", (unsigned)mins, pl)
                                : fmt("%u MIN \xC2\xB7 SEEN %dX", (unsigned)mins, nbuckets(t));
    if (fol) {
        lv_obj_t* band = ui_rect(tr.body, 0, 0, SCR_W, 46, P.red);
        ui_text(band, 4, 5, "FOLLOWING", S22, P.key);
        ui_text(band, 4, 33, detail, S11, P.key);
    } else {
        ui_text(tr.body, 4, 5, "WATCHING", S22, P.ink);
        ui_text(tr.body, 4, 33, detail, S11, P.soft);
        ui_hline(tr.body, 0, 46, SCR_W, P.ink);
    }
    ui_text(tr.body, 4, 52, tk_name(t.kind), S11, P.ink);
    ui_text_r(tr.body, SCR_W - 4, 52, blec_addr_short(t.addr), S11, P.ink);
    ui_text(tr.body, 4, 69, "RSSI", S11, P.soft);
    ui_text_r(tr.body, SCR_W - 4, 69, fmt("%d dBm", t.rssi), S11, P.ink);
    ui_text(tr.body, 4, 85, "OWNER", S11, P.soft);
    ui_text_r(tr.body, SCR_W - 4, 85, t.owner == OW_AWAY ? "AWAY" : t.owner == OW_NEAR ? "NEAR" : "?", S11, P.ink);
    // timeline: first, middle, last sighting (pos 0 = left, 1 = middle, 2 = right)
    int sidx[3], spos[3], np = 0;
    if (t.ns >= 3) { sidx[0] = 0; sidx[1] = t.ns / 2; sidx[2] = t.ns - 1; spos[0] = 0; spos[1] = 1; spos[2] = 2; np = 3; }
    else if (t.ns == 2) { sidx[0] = 0; sidx[1] = 1; spos[0] = 0; spos[1] = 2; np = 2; }
    else if (t.ns == 1) { sidx[0] = 0; spos[0] = 0; np = 1; }
    lv_color_t dot = fol ? P.red : P.ink, line = fol ? P.redtext : P.soft;
    ui_rect(tr.body, 7, 107, SCR_W - 14, 1, line);
    for (int i = 0; i < np; i++) {
        const char* hm = blec_clock_hhmm(t.s[sidx[i]].t);
        if (spos[i] == 0) { ui_rect(tr.body, 4, 104, 7, 7, dot); ui_text(tr.body, 4, 115, hm, S11, P.ink); }
        else if (spos[i] == 1) { ui_rect(tr.body, 64, 104, 7, 7, dot); ui_text(tr.body, 68 - (int)strlen(hm) * 7 / 2, 115, hm, S11, P.ink); }
        else { ui_rect(tr.body, SCR_W - 11, 104, 7, 7, dot); ui_text_r(tr.body, SCR_W - 4, 115, hm, S11, P.ink); }
    }
    ui_dash(tr.body, 4, 135, SCR_W - 8);
    int others = tr.n - 1, ofol = 0;
    for (int i = 0; i < tr.n; i++) if (i != tr.focus && following(s_trk[tr.order[i]])) ofol++;
    ui_text(tr.body, 4, 142, others ? fmt("+%d NEARBY", others) : "NO OTHERS", S11, P.soft);
    if (others) {
        if (ofol) ui_stamp(tr.body, SCR_W - 4, 142, fmt("%d FOLLOW", ofol), P.redtext, true);
        else ui_stamp(tr.body, SCR_W - 4, 142, "PASSING", P.green, true);
    }
    ui_text(tr.body, 4, 160, fmt("HOLD A IGNORE %d/%d", tr.focus + 1, tr.n), S11, P.soft);
}
static void enter(lv_obj_t* root) {
    ui_title(root, 4, "TRACKERS", "");
    tr.body = ui_body(root);
    tr.focus = 0;
    ign_load();
    if (!s_place_t[1]) s_place_t[1] = blec_clock_s();
    tr.scr.reset();
    // Active: classify() accepts Tile's FEED/FEEC/FD84 from the scan response too, and nothing here proves
    // every tracker puts its marker in the advert itself. A missed tracker is the costly error.
    tr.ok = blec_acquire(BLEC_SCAN) && blec_scan_start(true, BLEC_DUTY_LIST);
    render(); keys();
}
static void leave() { blec_release(BLEC_SCAN); }
static void mark_place() {
    if (s_place < 31) s_place++;
    if (s_place < 16) s_place_t[s_place] = blec_clock_s();
    ui_title_sub(fmt("P%d NEW", s_place));
    tr.flash_until = now_ms() + 2000;
    printf("#EVT ble.place %d\n", s_place);
}
static bool key(Key k) {
    if (k == K_A_TAP && tr.focus >= tr.n) { mark_place(); render(); return true; }
    if (k == K_A_TAP) { Trk& t = s_trk[tr.order[tr.focus]]; ble_find_open(t.addr, tk_name(t.kind)); return true; }
    if (k == K_A_HOLD && tr.focus < tr.n) {
        Trk& t = s_trk[tr.order[tr.focus]];
        ign_add(t.key);
        printf("#EVT ble.tracker ignored %s\n", blec_addr_str(t.addr));
        ui_title_sub("HIDDEN"); tr.flash_until = now_ms() + 2000;
        render(); keys();
        return true;
    }
    if (k == K_B_TAP && tr.n) { tr.focus = (tr.focus + 1) % (tr.n + 1); render(); keys(); return true; }
    return false;
}
static void tick(uint32_t) {
    if (!tr.ok) return;
    // Keep watching with the screen off (ingest + #EVT alerts), at ~2 % scan duty; only drawing stops.
    int e = tr.scr.poll();
    if (e > 0) blec_scan_start(true, BLEC_DUTY_LOW);
    else if (e < 0) blec_scan_start(true, BLEC_DUTY_LIST);
    int was = tr.n;
    ingest();
    if (tr.scr.off) { build_order(); return; }
    if (e < 0) { render(true); keys(); return; }
    render(false);
    if ((was == 0) != (tr.n == 0)) keys();
}
static const App APP = {"ble.trackers", "TRACKERS", 4, enter, leave, key, tick, false, 1000};

static void c_trk(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "place")) { if (s_place < 31) s_place++; printf("place=%d\n", s_place); return; }
    if (argc > 1 && !strcmp(argv[1], "unignore")) { s_nign = 0; ign_save(); printf("ignore list cleared\n"); return; }
    if (argc > 1 && !strcmp(argv[1], "reset")) { memset(s_trk, 0, sizeof s_trk); s_place = 1; printf("reset\n"); return; }
    ign_load();
    printf("place=%d ignored=%d clock=%u\n", s_place, s_nign, (unsigned)blec_clock_s());
    for (auto& t : s_trk) if (t.used)
        printf("%s %s key=%02X%02X%02X%02X%02X%02X rssi=%d owner=%d span=%um sights=%d buckets=%d places=%d following=%d ignored=%d\n",
               tk_name(t.kind), blec_addr_str(t.addr), t.key[0], t.key[1], t.key[2], t.key[3], t.key[4], t.key[5], t.rssi, t.owner,
               (unsigned)((t.last_s - t.first_s) / 60), t.ns, nbuckets(t), nplaces(t), following(t), ign_has(t.key));
}

void ble_trackers_register() {
    modules_add_child(4, &APP);
    cli_register("ble.trk", c_trk, "ble.trk [place|reset|unignore]: tracker table");
}
