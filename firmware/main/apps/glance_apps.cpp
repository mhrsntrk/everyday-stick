#include "esp_attr.h"
// 06 GLANCE: planes overhead (adsb.lol), Wake-on-LAN, Home Assistant.
#include "app.h"
#include "ui.h"
#include "sys.h"
#include "cli.h"
#include "xmod.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <ctype.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static bool cfg_str(const char* k, char* out, size_t n) { return cfg_get(k, out, n) && out[0]; }

// ======================= PLANES =======================
struct Plane { char flight[10]; char reg[11]; char type[6]; float km; int alt_ft; bool ground; bool has_alt; };
enum PlaneSt : uint8_t { PS_NONE, PS_FETCH, PS_OK, PS_NOLOC, PS_NOWIFI, PS_HTTP, PS_PARSE };
#define MAX_PLANES 12
static Plane s_pl[MAX_PLANES];
static volatile int s_pl_n;
static volatile PlaneSt s_pl_st;
static volatile int s_pl_http;
static volatile uint32_t s_pl_at, s_pl_seq;
static volatile bool s_pl_queued;
static SemaphoreHandle_t s_pl_mx;

static double hav_km(double la1, double lo1, double la2, double lo2) {
    const double R = 6371.0088, d2r = M_PI / 180.0;
    double dla = (la2 - la1) * d2r, dlo = (lo2 - lo1) * d2r;
    double a = sin(dla / 2) * sin(dla / 2) + cos(la1 * d2r) * cos(la2 * d2r) * sin(dlo / 2) * sin(dlo / 2);
    return 2 * R * asin(sqrt(a > 1 ? 1 : a));
}

static void copy_trim(char* dst, size_t n, const char* src) {
    while (*src == ' ') src++;
    size_t l = strlen(src);
    while (l && src[l - 1] == ' ') l--;
    if (l > n - 1) l = n - 1;
    memcpy(dst, src, l); dst[l] = 0;
}

// Parse the "ac" array object by object, so a busy sky never builds one huge cJSON tree.
static int parse_planes(const char* js, size_t len, double lat, double lon, Plane* out, int max, bool gnd) {
    const char* p = strstr(js, "\"ac\"");
    if (!p) return -1;
    p = strchr(p, '[');
    if (!p) return -1;
    p++;
    const char* end = js + len;
    int n = 0;
    while (p < end) {
        while (p < end && *p != '{' && *p != ']') p++;
        if (p >= end || *p == ']') break;
        const char* s = p;
        int depth = 0; bool str = false;
        for (; p < end; p++) {
            char c = *p;
            if (str) { if (c == '\\') p++; else if (c == '"') str = false; continue; }
            if (c == '"') str = true;
            else if (c == '{') depth++;
            else if (c == '}') { if (--depth == 0) { p++; break; } }
        }
        if (depth) break;
        cJSON* o = cJSON_ParseWithLength(s, p - s);
        if (!o) continue;
        cJSON* jla = cJSON_GetObjectItem(o, "lat");
        cJSON* jlo = cJSON_GetObjectItem(o, "lon");
        if (cJSON_IsNumber(jla) && cJSON_IsNumber(jlo)) {
            Plane pl = {};
            pl.km = (float)hav_km(lat, lon, jla->valuedouble, jlo->valuedouble);
            cJSON* f = cJSON_GetObjectItem(o, "flight");
            cJSON* r = cJSON_GetObjectItem(o, "r");
            cJSON* t = cJSON_GetObjectItem(o, "t");
            cJSON* hx = cJSON_GetObjectItem(o, "hex");
            cJSON* alt = cJSON_GetObjectItem(o, "alt_baro");
            if (cJSON_IsString(f)) copy_trim(pl.flight, sizeof pl.flight, f->valuestring);
            if (cJSON_IsString(r)) copy_trim(pl.reg, sizeof pl.reg, r->valuestring);
            if (cJSON_IsString(t)) copy_trim(pl.type, sizeof pl.type, t->valuestring);
            if (!pl.flight[0]) {
                if (pl.reg[0]) strlcpy(pl.flight, pl.reg, sizeof pl.flight);
                else if (cJSON_IsString(hx)) { copy_trim(pl.flight, sizeof pl.flight, hx->valuestring); for (char* c = pl.flight; *c; c++) *c = toupper(*c); }
            }
            if (cJSON_IsNumber(alt)) { pl.alt_ft = alt->valueint; pl.has_alt = true; }
            else if (cJSON_IsString(alt) && !strcmp(alt->valuestring, "ground")) pl.ground = true;
            if (pl.ground && !gnd) { cJSON_Delete(o); continue; }   // "overhead": parked jets are noise
            // insert sorted by distance, keep the nearest `max`
            int i = n < max ? n++ : max;
            if (i == max && pl.km >= out[max - 1].km) { cJSON_Delete(o); continue; }
            if (i == max) i = max - 1;
            while (i > 0 && out[i - 1].km > pl.km) { out[i] = out[i - 1]; i--; }
            out[i] = pl;
        }
        cJSON_Delete(o);
    }
    return n;
}

static void planes_job(void*) {
    char la[24], lo[24];
    s_pl_st = PS_FETCH;
    if (!cfg_str("lat", la, sizeof la) || !cfg_str("lon", lo, sizeof lo)) {
        s_pl_st = PS_NOLOC; s_pl_seq = s_pl_seq + 1; s_pl_queued = false;
        printf("#EVT glance planes err=noloc\n");
        return;
    }
    double lat = atof(la), lon = atof(lo);
    int nm = cfg_num("radius", 15);
    if (nm < 1) nm = 1;
    if (nm > 250) nm = 250;
    bool had = wifi_connected();
    if (!wifi_connect_known(8000)) {
        if (!had && radio_owner_ok("glance.")) wifi_down();
        s_pl_st = PS_NOWIFI; s_pl_seq = s_pl_seq + 1; s_pl_queued = false;
        printf("#EVT glance planes err=nowifi\n");
        return;
    }
    char url[128];
    snprintf(url, sizeof url, "https://api.adsb.lol/v2/point/%.4f/%.4f/%d", lat, lon, nm);
    const size_t CAP = 256 * 1024;
    char* buf = (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM);
    size_t len = 0;
    int st = buf ? http_req("GET", url, nullptr, nullptr, nullptr, buf, CAP, &len, 12000) : -1;
    if (!had && radio_owner_ok("glance.")) wifi_down();   // Wi-Fi only during the fetch
    Plane tmp[MAX_PLANES];
    int n = -1;
    if (st == 200) n = parse_planes(buf, len, lat, lon, tmp, MAX_PLANES, cfg_num("planes_gnd", 0) != 0);
    heap_caps_free(buf);
    xSemaphoreTake(s_pl_mx, portMAX_DELAY);
    if (st != 200) { s_pl_st = PS_HTTP; s_pl_http = st; }
    else if (n < 0) s_pl_st = PS_PARSE;
    else { memcpy(s_pl, tmp, sizeof(Plane) * n); s_pl_n = n; s_pl_st = PS_OK; s_pl_at = now_ms(); }
    xSemaphoreGive(s_pl_mx);
    s_pl_seq = s_pl_seq + 1;
    if (s_pl_st == PS_OK) {
        if (n) printf("#EVT glance planes n=%d nearest=%s type=%s km=%.1f alt_ft=%d\n", n, s_pl[0].flight, s_pl[0].type, s_pl[0].km, s_pl[0].alt_ft);
        else printf("#EVT glance planes n=0\n");
    } else printf("#EVT glance planes err=%s http=%d\n", s_pl_st == PS_PARSE ? "parse" : "http", st);
    s_pl_queued = false;
}

static void planes_refresh() {
    if (s_pl_queued) return;
    s_pl_queued = true;
    if (!netjob_submit(planes_job, nullptr)) s_pl_queued = false;
}

static lv_obj_t *p_body;
static int p_sel;
static uint32_t p_seq_drawn;

static const char* age_str(uint32_t ms) {
    uint32_t s = ms / 1000;
    if (s < 60) return fmt("%uS", (unsigned)s);
    if (s < 3600) return fmt("%uM", (unsigned)(s / 60));
    return fmt("%uH", (unsigned)(s / 3600));
}
static const char* km_str(float km) { return km < 100 ? fmt("%.1f", km) : fmt("%.0f", km); }

static void planes_render() {
    lv_obj_clean(p_body);
    p_seq_drawn = s_pl_seq;
    xSemaphoreTake(s_pl_mx, portMAX_DELAY);
    int n = s_pl_n;
    Plane pl[MAX_PLANES];
    memcpy(pl, s_pl, sizeof pl);
    PlaneSt st = s_pl_st;
    xSemaphoreGive(s_pl_mx);
    bool have = n > 0 && s_pl_at;
    ui_title_sub(st == PS_FETCH ? "WI-FI" : have || st == PS_OK ? age_str(now_ms() - s_pl_at) : "");
    ui_keys("REFRESH", false, "NEXT", false);
    if (!have || st == PS_NOLOC || st == PS_NOWIFI) {
        const char* l[7] = {};
        switch (st) {
            case PS_NOLOC: l[0] = "NO LOCATION"; l[1] = "SET VIA CLI:"; l[2] = "cfg set lat 40.41"; l[3] = "cfg set lon -3.70"; l[4] = "cfg set radius 15"; break;
            case PS_NOWIFI: l[0] = "NO KNOWN WI-FI"; l[1] = "ADD ONE VIA CLI:"; l[2] = "wifi add <ssid>"; l[3] = "  <password>"; break;
            case PS_HTTP: l[0] = s_pl_http > 0 ? fmt("HTTP %d", s_pl_http) : "NET ERROR"; l[1] = "ADSB.LOL FAILED"; l[2] = "A: TRY AGAIN"; break;
            case PS_PARSE: l[0] = "BAD RESPONSE"; l[1] = "A: TRY AGAIN"; break;
            case PS_OK: l[0] = "NO PLANES"; l[1] = fmt("WITHIN %d NM", cfg_num("radius", 15)); break;
            default: l[0] = "FETCHING"; l[1] = "ADSB.LOL"; break;
        }
        ui_icon(p_body, 4, 9, IC_PLANE, P.soft);
        ui_text(p_body, 15, 7, l[0], S11, P.ink);
        for (int i = 1; i < 7 && l[i]; i++) ui_text(p_body, 4, 12 + i * 15, l[i], S11, P.soft);
        return;
    }
    if (p_sel >= n) p_sel = 0;
    Plane& a = pl[p_sel];
    ui_icon(p_body, 4, 9, IC_PLANE, P.soft);
    ui_text(p_body, 15, 7, p_sel == 0 ? "NEAREST" : fmt("%d OF %d", p_sel + 1, n), S11, P.soft);
    ui_text(p_body, 4, 24, a.flight, S22, P.ink);
    // No free route source works today (adsb.lol routeset returns nothing), so type + reg.
    char line[24];
    snprintf(line, sizeof line, "%s%s%s", a.type[0] ? a.type : "----", a.reg[0] && strcmp(a.reg, a.flight) ? "  " : "",
             a.reg[0] && strcmp(a.reg, a.flight) ? a.reg : "");
    ui_text(p_body, 4, 51, line, S11, P.ink);
    ui_text(p_body, 4, 70, "DIST", S11, P.soft);
    ui_text(p_body, 68, 70, "ALT", S11, P.soft);
    ui_text(p_body, 4, 85, km_str(a.km), S22, P.ink);
    ui_text(p_body, 4, 111, "KM", S11, P.ink);
    if (a.ground) ui_text(p_body, 68, 85, "GND", S22, P.ink);
    else if (a.has_alt) {
        ui_text(p_body, 68, 85, fmt("%.1f", a.alt_ft * 0.0003048f), S22, P.ink);
        ui_text(p_body, 68, 111, "KM", S11, P.ink);
    } else ui_text(p_body, 68, 85, "--", S22, P.ink);
    ui_dash(p_body, 4, 131, SCR_W - 8);
    int y = 138;
    for (int i = 0, shown = 0; i < n && shown < 3; i++) {
        if (i == p_sel) continue;
        ui_text(p_body, 4, y, pl[i].flight, S11, P.ink);
        ui_text(p_body, 67, y, pl[i].type, S11, P.soft);
        ui_text_r(p_body, SCR_W - 4, y, km_str(pl[i].km), S11, P.ink);
        y += 17; shown++;
    }
}

static void planes_enter(lv_obj_t* root) {
    ui_title(root, 6, "OVERHEAD", "");
    p_body = ui_body(root);
    p_sel = 0;
    planes_refresh();       // wake -> fetch -> show
    planes_render();
}
static void planes_leave() {
    // The job turns Wi-Fi off itself; if a fetch is still running it will see another app.
    if (!s_pl_queued && g_radio == R_WIFI && wifi_connected()) wifi_down();
}
static void planes_tick(uint32_t) {
    if (s_pl_seq != p_seq_drawn) { planes_render(); return; }
    if (s_pl_at && s_pl_st != PS_FETCH) ui_title_sub(age_str(now_ms() - s_pl_at));
}
static bool planes_key(Key k) {
    if (k == K_A_TAP) { planes_refresh(); s_pl_st = PS_FETCH; planes_render(); return true; }
    if (k == K_B_TAP) { if (s_pl_n) { p_sel = (p_sel + 1) % s_pl_n; planes_render(); } return true; }
    return false;
}
static const App GLANCE_PLANES = {"glance.planes", "OVERHEAD", 6, planes_enter, planes_leave, planes_key, planes_tick, false, 1000};

static bool on_app(const char* id);

// ---- idle Wi-Fi drop for WAKE LAN / HOME ----
// The jobs leave Wi-Fi associated while their app stays open (the next press is instant). Drop it
// 60 s after the last job, or as soon as the screen goes off. Runs as a netjob, so it is ordered
// after any running or queued job (a memo upload, a HOME refresh) and re-checks before acting.
#define GL_WIFI_IDLE_MS 60000
static volatile uint32_t s_net_last;    // now_ms() when a WAKE LAN / HOME job last finished
static volatile bool s_drop_q;
static void net_touch() { s_net_last = now_ms() | 1; }
static void drop_job(void*) {
    s_drop_q = false;
    if (g_radio != R_WIFI || !radio_owner_ok("glance.")) return;
    if (!power_screen_off() && now_ms() - s_net_last < GL_WIFI_IDLE_MS) return;
    wifi_down();
    printf("#EVT glance wifi off\n");
}
static void wifi_idle_check() {   // from the WAKE LAN / HOME tick
    if (s_drop_q || g_radio != R_WIFI || netjob_busy()) return;
    if (!power_screen_off() && now_ms() - s_net_last < GL_WIFI_IDLE_MS) return;
    s_drop_q = true;
    if (!netjob_submit(drop_job, nullptr)) s_drop_q = false;
}

// ======================= WAKE-ON-LAN =======================
struct WolT { char name[16]; uint8_t mac[6]; uint8_t st; };   // st: 0 idle, 1 sending, 2 sent, 3 no wifi, 4 error
#define MAX_WOL 8
static WolT s_wol[MAX_WOL];
static int s_wol_n;

static bool parse_mac(const char* s, uint8_t* mac) {
    int k = 0, nib = -1;
    for (; *s && k < 6; s++) {
        int v = isdigit((unsigned char)*s) ? *s - '0' : isxdigit((unsigned char)*s) ? (toupper(*s) - 'A' + 10) : -1;
        if (v < 0) { if (*s == ':' || *s == '-' || *s == '.') continue; return false; }
        if (nib < 0) nib = v; else { mac[k++] = (uint8_t)(nib << 4 | v); nib = -1; }
    }
    return k == 6;
}
static int wol_load() {
    char b[256];
    s_wol_n = 0;
    if (!cfg_str("wol", b, sizeof b)) return 0;
    for (char* tok = strtok(b, ";"); tok && s_wol_n < MAX_WOL; tok = strtok(nullptr, ";")) {
        char* eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        WolT& t = s_wol[s_wol_n];
        copy_trim(t.name, sizeof t.name, tok);
        if (t.name[0] && parse_mac(eq + 1, t.mac)) { t.st = 0; s_wol_n++; }
    }
    return s_wol_n;
}

static bool wol_send(const uint8_t* mac) {
    uint8_t pkt[102];
    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++) memcpy(pkt + 6 + i * 6, mac, 6);
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return false;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    uint32_t dests[2] = {0xFFFFFFFFu, 0};
    esp_netif_ip_info_t ip;
    esp_netif_t* nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (nif && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr) dests[1] = ip.ip.addr | ~ip.netmask.addr;
    int sent = 0;
    for (int rep = 0; rep < 3; rep++)
        for (int d = 0; d < 2; d++) {
            if (!dests[d]) continue;
            static const int PORTS[2] = {9, 7};
            for (int port : PORTS) {
                struct sockaddr_in to = {};
                to.sin_family = AF_INET; to.sin_port = htons(port); to.sin_addr.s_addr = dests[d];
                if (sendto(s, pkt, sizeof pkt, 0, (struct sockaddr*)&to, sizeof to) == sizeof pkt) sent++;
            }
        }
    close(s);
    return sent > 0;
}

static void wol_job(void* arg) {
    int i = (int)(intptr_t)arg;
    if (i < 0 || i >= s_wol_n) return;
    net_touch();
    if (!wifi_connect_known(8000)) {
        net_touch();
        s_wol[i].st = 3;
        printf("#EVT glance wol %s err=nowifi\n", s_wol[i].name);
        if (!on_app("glance.wol") && radio_owner_ok("glance.")) wifi_down();
        return;
    }
    bool ok = wol_send(s_wol[i].mac);
    s_wol[i].st = ok ? 2 : 4;
    const uint8_t* m = s_wol[i].mac;
    printf("#EVT glance wol %s %02X:%02X:%02X:%02X:%02X:%02X %s\n", s_wol[i].name, m[0], m[1], m[2], m[3], m[4], m[5], ok ? "sent" : "err");
    net_touch();
    if (!on_app("glance.wol") && radio_owner_ok("glance.")) wifi_down();   // CLI use, or the user left
}

static lv_obj_t* w_body;
static int w_sel, w_top;
static uint8_t w_drawn[MAX_WOL];

static void wol_render() {
    lv_obj_clean(w_body);
    ui_title_sub(fmt("%d", s_wol_n));
    if (!s_wol_n) {
        const char* l[] = {"NO TARGETS", "SET VIA CLI:", "cfg set wol", " pc=AA:BB:CC:", "    DD:EE:FF", "MORE: SEPARATE", "WITH ;"};
        for (int i = 0; i < 7; i++) ui_text(w_body, 4, 8 + i * 15, l[i], S11, i ? P.soft : P.ink);
        ui_keys("", false, "", false);
        return;
    }
    const int ROWS = 7;
    if (w_sel < w_top) w_top = w_sel;
    if (w_sel >= w_top + ROWS) w_top = w_sel - ROWS + 1;
    for (int i = 0; i < ROWS && w_top + i < s_wol_n; i++) {
        int idx = w_top + i;
        WolT& t = s_wol[idx];
        bool sel = idx == w_sel;
        lv_obj_t* r = ui_rect(w_body, 0, i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        ui_text(r, 4, 1, t.name, S11, ink);
        const uint8_t* m = t.mac;
        ui_text(r, 4, 12, fmt("%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]), S11, soft);
        const char* stamp = t.st == 1 ? "WI-FI" : t.st == 2 ? "SENT" : t.st == 3 ? "NO WI-FI" : t.st == 4 ? "ERROR" : nullptr;
        if (stamp) ui_stamp(r, SCR_W - 4, 1, stamp, sel ? P.onOrange : (t.st == 2 ? P.green : t.st >= 3 ? P.redtext : P.ink), true);
        w_drawn[idx] = t.st;
    }
    ui_keys("WAKE", false, "NEXT", false);
}
static void wol_enter(lv_obj_t* root) {
    ui_title(root, 6, "WAKE LAN", "");
    w_body = ui_body(root);
    wol_load();
    w_sel = 0; w_top = 0;
    wol_render();
}
static void wol_leave() { if (!netjob_busy() && g_radio == R_WIFI) wifi_down(); }
static void wol_tick(uint32_t) {
    wifi_idle_check();
    for (int i = 0; i < s_wol_n; i++) if (w_drawn[i] != s_wol[i].st) { wol_render(); return; }
}
static bool wol_key(Key k) {
    if (!s_wol_n) return false;
    if (k == K_A_TAP) {
        if (s_wol[w_sel].st != 1) {
            s_wol[w_sel].st = 1;
            if (!netjob_submit(wol_job, (void*)(intptr_t)w_sel)) s_wol[w_sel].st = 4;
            wol_render();
        }
        return true;
    }
    if (k == K_B_TAP) { w_sel = (w_sel + 1) % s_wol_n; wol_render(); return true; }
    return false;
}
static const App GLANCE_WOL = {"glance.wol", "WAKE LAN", 6, wol_enter, wol_leave, wol_key, wol_tick, false, 200};

// ======================= HOME ASSISTANT =======================
struct HaItem { char name[9]; char id[48]; char state[10]; uint8_t st; };   // 8 + 1 + 9 chars = one 18-char row   // st: 0 unknown, 1 busy, 2 ok, 3 error
#define MAX_HA 12
static HaItem s_ha[MAX_HA];
static int s_ha_n;
static volatile int s_ha_err;       // last transport/HTTP error for the banner (0 = none, -1 = no wifi)
static volatile uint32_t s_ha_seq;

static int ha_load() {
    char b[256];
    s_ha_n = 0;
    if (!cfg_str("ha_items", b, sizeof b)) return 0;
    for (char* tok = strtok(b, ";"); tok && s_ha_n < MAX_HA; tok = strtok(nullptr, ";")) {
        char* eq = strchr(tok, '=');
        HaItem& it = s_ha[s_ha_n];
        memset(&it, 0, sizeof it);
        if (eq) { *eq = 0; copy_trim(it.name, sizeof it.name, tok); copy_trim(it.id, sizeof it.id, eq + 1); }
        else { copy_trim(it.id, sizeof it.id, tok); const char* d = strchr(it.id, '.'); copy_trim(it.name, sizeof it.name, d ? d + 1 : it.id); }
        if (strchr(it.id, '.')) s_ha_n++;
    }
    return s_ha_n;
}
static bool ha_configured() {
    char b[8];
    return cfg_str("ha_url", b, sizeof b) && cfg_str("ha_token", b, sizeof b) && cfg_str("ha_items", b, sizeof b);
}
static bool ha_toggleable(const char* id) {
    static const char* D[] = {"light.", "switch.", "fan.", "input_boolean.", "automation.", "cover.", "script.",
                              "siren.", "humidifier.", "media_player."};
    for (auto d : D) if (!strncmp(id, d, strlen(d))) return true;
    return false;
}

// One keep-alive client per HOME job: a refresh pass reuses the TCP/TLS session instead of a
// handshake per entity. GET with the body truncated to `cap` (the rest is drained so the
// connection stays usable). A GET is retried once on a fresh connection, and only when it failed
// on a reused one (the server may have closed it); a failure on a fresh connection is final.
static bool s_ha_open;   // the client holds a connection left open by the previous request
static esp_http_client_handle_t ha_client(const char* url, const char* tok) {
    esp_http_client_config_t c = {};
    c.url = url;
    c.timeout_ms = 6000;
    c.crt_bundle_attach = esp_crt_bundle_attach;
    c.user_agent = "everyday-stick";
    c.buffer_size = 2048;
    c.buffer_size_tx = 1024;
    c.method = HTTP_METHOD_GET;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    s_ha_open = false;
    if (!h) return nullptr;
    static char auth[300];
    snprintf(auth, sizeof auth, "Bearer %s", tok);
    esp_http_client_set_header(h, "Authorization", auth);
    return h;
}
static int ha_get(esp_http_client_handle_t h, const char* url, char* out, size_t cap) {
    out[0] = 0;
    esp_http_client_set_method(h, HTTP_METHOD_GET);
    esp_http_client_delete_header(h, "Content-Type");
    if (esp_http_client_set_url(h, url) != ESP_OK) return -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        bool reused = s_ha_open;
        s_ha_open = false;
        int st = -2;
        if (esp_http_client_open(h, 0) != ESP_OK || esp_http_client_fetch_headers(h) < 0 ||
            (st = esp_http_client_get_status_code(h)) <= 0) {
            esp_http_client_close(h);
            if (reused) continue;
            return -2;
        }
        size_t n = 0;
        while (n < cap - 1) {
            int r = esp_http_client_read(h, out + n, cap - 1 - n);
            if (r <= 0) break;
            n += r;
        }
        out[n] = 0;
        if (esp_http_client_flush_response(h, nullptr) != ESP_OK || !esp_http_client_is_persistent_connection(h))
            esp_http_client_close(h);
        else s_ha_open = true;
        return st;
    }
    return -2;
}
static int ha_post(esp_http_client_handle_t h, const char* url, const char* body) {
    esp_http_client_set_method(h, HTTP_METHOD_POST);
    esp_http_client_set_header(h, "Content-Type", "application/json");
    if (esp_http_client_set_url(h, url) != ESP_OK) return -1;
    int bl = (int)strlen(body);
    // Never retried: a toggle sent twice flips the entity back. It is the first request on a
    // fresh client, so there is no stale connection to recover from.
    s_ha_open = false;
    int st = -2;
    if (esp_http_client_open(h, bl) != ESP_OK || esp_http_client_write(h, body, bl) != bl ||
        esp_http_client_fetch_headers(h) < 0 || (st = esp_http_client_get_status_code(h)) <= 0) {
        esp_http_client_close(h);
        return -2;
    }
    if (esp_http_client_flush_response(h, nullptr) != ESP_OK || !esp_http_client_is_persistent_connection(h))
        esp_http_client_close(h);
    else s_ha_open = true;
    return st;
}

static void ha_get_state(esp_http_client_handle_t h, int i, const char* base) {
    char url[200];
    snprintf(url, sizeof url, "%s/api/states/%s", base, s_ha[i].id);
    EXT_RAM_BSS_ATTR static char resp[3072];
    int st = h ? ha_get(h, url, resp, sizeof resp) : -1;
    HaItem& it = s_ha[i];
    if (st == 200) {
        // the state is near the top; a truncated body still has it, so scan rather than parse
        const char* p = strstr(resp, "\"state\"");
        char v[24] = "?";
        if (p && (p = strchr(p + 7, '"'))) { p++; int k = 0; while (*p && *p != '"' && k < 23) v[k++] = *p++; v[k] = 0; }
        const char* u = strstr(resp, "\"unit_of_measurement\"");
        char unit[8] = "";
        if (u && (u = strchr(u + 21, '"'))) { u++; int k = 0; while (*u && *u != '"' && k < 7) unit[k++] = *u++; unit[k] = 0; }
        for (char* c = v; *c; c++) *c = toupper(*c);
        char full[40];
        if (unit[0]) snprintf(full, sizeof full, "%s %s", v, unit); else snprintf(full, sizeof full, "%s", v);
        strlcpy(it.state, full, sizeof it.state);
        it.st = 2;
    } else {
        snprintf(it.state, sizeof it.state, st > 0 ? "HTTP %d" : "ERR", st);
        it.st = 3;
        s_ha_err = st;
    }
}

static void ha_job(void* arg) {
    int which = (int)(intptr_t)arg;   // -1 refresh all, else toggle item
    static char base[128], tok[256];
    if (!cfg_str("ha_url", base, sizeof base) || !cfg_str("ha_token", tok, sizeof tok)) return;
    size_t bl = strlen(base);
    while (bl && base[bl - 1] == '/') base[--bl] = 0;
    s_ha_err = 0;
    net_touch();
    if (!wifi_connect_known(8000)) {
        net_touch();
        s_ha_err = -1;
        for (int i = 0; i < s_ha_n; i++) if (s_ha[i].st == 1) s_ha[i].st = 0;
        s_ha_seq = s_ha_seq + 1;
        printf("#EVT glance ha err=nowifi\n");
        if (!on_app("glance.ha") && radio_owner_ok("glance.")) wifi_down();
        return;
    }
    char url0[200];
    snprintf(url0, sizeof url0, "%s/api/", base);
    esp_http_client_handle_t h = ha_client(url0, tok);
    if (which >= 0 && which < s_ha_n) {
        HaItem& it = s_ha[which];
        char dom[24], url[200], body[96];
        const char* dot = strchr(it.id, '.');
        size_t dl = dot - it.id < (int)sizeof dom - 1 ? dot - it.id : sizeof dom - 1;
        memcpy(dom, it.id, dl); dom[dl] = 0;
        snprintf(url, sizeof url, "%s/api/services/%s/toggle", base, dom);
        snprintf(body, sizeof body, "{\"entity_id\":\"%s\"}", it.id);
        int st = h ? ha_post(h, url, body) : -1;
        printf("#EVT glance ha toggle %s http=%d\n", it.id, st);
        if (st != 200) { snprintf(it.state, sizeof it.state, st > 0 ? "HTTP %d" : "ERR", st); it.st = 3; s_ha_err = st; }
        else { vTaskDelay(pdMS_TO_TICKS(400)); ha_get_state(h, which, base); }
    } else {
        for (int i = 0; i < s_ha_n; i++) { ha_get_state(h, i, base); s_ha_seq = s_ha_seq + 1; }
        for (int i = 0; i < s_ha_n; i++) printf("#EVT glance ha %s=%s\n", s_ha[i].id, s_ha[i].state);
    }
    if (h) { esp_http_client_close(h); esp_http_client_cleanup(h); }
    net_touch();
    s_ha_seq = s_ha_seq + 1;
    if (!on_app("glance.ha") && radio_owner_ok("glance.")) wifi_down();
}

static Menu h_menu;
static lv_obj_t* h_body;
static uint32_t h_seq_drawn;

static void ha_render() {
    lv_obj_clean(h_body);
    h_seq_drawn = s_ha_seq;
    if (!ha_configured() || !s_ha_n) {
        const char* l[] = {"NOT SET UP", "SET VIA CLI:", "cfg set ha_url", " http://IP:8123", "cfg set ha_token", " <long-lived>", "cfg set ha_items", " Name=light.x;..."};
        for (int i = 0; i < 8; i++) ui_text(h_body, 4, 8 + i * 15, l[i], S11, i ? P.soft : P.ink);
        ui_title_sub("");
        ui_keys("", false, "", false);
        return;
    }
    ui_title_sub(s_ha_err == -1 ? "NO WI-FI" : s_ha_err ? (s_ha_err > 0 ? fmt("HTTP %d", s_ha_err) : "NET ERR") : fmt("%d", s_ha_n));
    int sel = h_menu.sel;
    h_menu = Menu();
    menu_build(h_menu, h_body, 0, 190, 19);
    for (int i = 0; i < s_ha_n; i++) menu_set(h_menu, i, s_ha[i].name, s_ha[i].st == 1 ? "..." : s_ha[i].st ? s_ha[i].state : "--");
    h_menu.sel = sel < s_ha_n ? sel : 0;
    menu_render(h_menu);
    ui_keys(ha_toggleable(s_ha[h_menu.sel].id) ? "TOGGLE" : "REFRESH", false, "NEXT", false);
}
static void ha_enter(lv_obj_t* root) {
    ui_title(root, 6, "HOME", "");
    h_body = ui_body(root);
    h_menu = Menu();
    ha_load();
    if (ha_configured() && s_ha_n) {
        for (int i = 0; i < s_ha_n; i++) s_ha[i].st = 1;
        netjob_submit(ha_job, (void*)(intptr_t)-1);
    }
    ha_render();
}
static void ha_leave() { if (!netjob_busy() && g_radio == R_WIFI) wifi_down(); }
static void ha_tick(uint32_t) {
    wifi_idle_check();
    if (s_ha_seq != h_seq_drawn) ha_render();
}
static bool ha_key(Key k) {
    if (!s_ha_n || !ha_configured()) return false;
    if (k == K_A_TAP) {
        int i = h_menu.sel;
        if (netjob_busy()) return true;
        if (ha_toggleable(s_ha[i].id)) { s_ha[i].st = 1; netjob_submit(ha_job, (void*)(intptr_t)i); }
        else { for (int j = 0; j < s_ha_n; j++) s_ha[j].st = 1; netjob_submit(ha_job, (void*)(intptr_t)-1); }
        ha_render();
        return true;
    }
    if (k == K_B_TAP) { menu_next(h_menu); ui_keys(ha_toggleable(s_ha[h_menu.sel].id) ? "TOGGLE" : "REFRESH", false, "NEXT", false); return true; }
    return false;
}
static const App GLANCE_HA = {"glance.ha", "HOME", 6, ha_enter, ha_leave, ha_key, ha_tick, false, 200};

// ======================= info + CLI =======================
// Count "a=b;c=d" entries containing `must` without touching the live app state.
static int count_items(const char* key, char must) {
    char b[256];
    if (!cfg_str(key, b, sizeof b)) return 0;
    int n = 0;
    for (char* tok = strtok(b, ";"); tok; tok = strtok(nullptr, ";")) if (strchr(tok, must)) n++;
    return n;
}
static bool on_app(const char* id) { const App* a = nav_current(); return a && !strcmp(a->id, id); }

static const char* glance_info() {
    static char b[6];
    static uint32_t at = 0;
    uint32_t now = now_ms();
    if (!at || now - at > 10000) {
        at = now;
        char la[24], lo[24];
        int n = (cfg_str("lat", la, sizeof la) && cfg_str("lon", lo, sizeof lo)) ? 1 : 0;
        n += count_items("wol", '=');
        if (ha_configured()) n += count_items("ha_items", '.');
        snprintf(b, sizeof b, "%d", n > 99 ? 99 : n);
    }
    return b;
}

static void c_fetch(int, char**) { planes_refresh(); printf("fetch queued (wait for #EVT glance planes)\n"); }
static void c_wol(int argc, char** argv) {
    wol_load();
    for (int i = 0; i < s_wol_n; i++)
        if (argc > 1 && !strcasecmp(argv[1], s_wol[i].name)) { s_wol[i].st = 1; netjob_submit(wol_job, (void*)(intptr_t)i); printf("queued %s\n", s_wol[i].name); return; }
    printf("targets:");
    for (int i = 0; i < s_wol_n; i++) printf(" %s", s_wol[i].name);
    printf("\nusage: glance.wol <name>\n");
}
static void c_ha(int, char**) {
    ha_load();
    if (!ha_configured() || !s_ha_n) { printf("ERR set ha_url, ha_token, ha_items\n"); return; }
    netjob_submit(ha_job, (void*)(intptr_t)-1);
    printf("refresh queued (wait for #EVT glance ha)\n");
}

void glance_apps_register() {
    s_pl_mx = xSemaphoreCreateMutex();
    modules_add_child(6, &GLANCE_PLANES);
    modules_add_child(6, &GLANCE_WOL);
    modules_add_child(6, &GLANCE_HA);
    modules_set_info(6, glance_info);
    cli_register("glance.fetch", c_fetch, "fetch planes overhead now");
    cli_register("glance.wol", c_wol, "glance.wol <name>: send magic packet");
    cli_register("glance.ha", c_ha, "refresh Home Assistant states");
}
