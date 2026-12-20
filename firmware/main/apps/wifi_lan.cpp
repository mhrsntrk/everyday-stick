// Module 03 WIFI > LAN SCAN (ARP sweep + mDNS browse + TCP port check) and NET TOOLS
// (ping, DNS lookup, public IP / ASN, download speed). Both join a saved network first.
#include "wifi_core.h"
#include "wifi_net.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include "esp_netif.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/etharp.h"
#include "ping/ping_sock.h"
#include "mdns.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "trace_parse.h"

// Jobs run on core 1 in parallel with the UI: use the per-core formatter (see wf_fmt in wifi_core.h).
#define fmt wf_fmt

// =====================================================================
// LAN SCAN
// =====================================================================
struct Host { uint32_t ip; uint8_t mac[6]; bool has_mac, self; char name[20]; char svc[20]; };
#define LAN_MAX 64
static Host ln_hosts[LAN_MAX];
static int ln_n = 0, ln_sel = 0, ln_top = 0;
static char ln_status[19] = "";
static volatile uint32_t ln_dirty = 0;
static uint32_t ln_seen = 0;
static bool ln_done = false;
static lv_obj_t* ln_body;

static Host* ln_find(uint32_t ip) { for (int i = 0; i < ln_n; i++) if (ln_hosts[i].ip == ip) return &ln_hosts[i]; return nullptr; }
static Host* ln_add(uint32_t ip) {
    Host* h = ln_find(ip);
    if (h || ln_n >= LAN_MAX) return h;
    // keep sorted by last octet (same /24)
    int pos = ln_n;
    while (pos > 0 && ntohl(ln_hosts[pos - 1].ip) > ntohl(ip)) { ln_hosts[pos] = ln_hosts[pos - 1]; pos--; }
    memset(&ln_hosts[pos], 0, sizeof(Host));
    ln_hosts[pos].ip = ip;
    ln_n++;
    return &ln_hosts[pos];
}
static void ln_status_set(uint32_t gen, const char* s) {
    if (!wf_lock_alive(gen)) return;
    wf_sanitize(ln_status, sizeof ln_status, s);
    ln_dirty = ln_dirty + 1;
    wf_unlock();
}
static void ln_harvest(uint32_t gen, uint32_t net, uint32_t mask) {
    uint32_t ips[ARP_TABLE_SIZE]; uint8_t macs[ARP_TABLE_SIZE][6];
    int n = wf_arp_table(ips, macs, ARP_TABLE_SIZE);
    if (!wf_lock_alive(gen)) return;
    for (int i = 0; i < n; i++) {
        if ((ips[i] & mask) != net) continue;
        Host* h = ln_add(ips[i]);
        if (!h) continue;
        if (!h->has_mac) { memcpy(h->mac, macs[i], 6); h->has_mac = true; printf("#EVT wifi.lan host %s %s\n", wf_ip(ips[i]), wf_mac(macs[i])); }
    }
    ln_dirty = ln_dirty + 1;
    wf_unlock();
}
static const char* const MDNS_SVC[][2] = {
    {"_http", "http"}, {"_ssh", "ssh"}, {"_airplay", "airplay"}, {"_raop", "raop"}, {"_googlecast", "cast"},
    {"_ipp", "ipp"}, {"_printer", "lpd"}, {"_smb", "smb"}, {"_hap", "homekit"}, {"_spotify-connect", "spotify"},
    {"_companion-link", "apple"}, {"_device-info", "info"}, {"_workstation", "ws"}, {"_home-assistant", "ha"},
    {"_esphomelib", "esphome"},
};
static void ln_mdns(uint32_t gen) {
    if (mdns_init() != ESP_OK) return;
    wf_sleep(gen, 300);
    for (auto& s : MDNS_SVC) {
        if (!wf_alive(gen)) break;
        ln_status_set(gen, fmt("MDNS %s", s[1]));
        mdns_result_t* res = nullptr;
        // Async query polled in 100 ms slices so leaving the screen never waits out the 1.2 s query.
        mdns_search_once_t* q = mdns_query_async_new(nullptr, s[0], "_tcp", MDNS_TYPE_PTR, 1200, 16, nullptr);
        if (!q) continue;
        bool fin = false;
        while (!(fin = mdns_query_async_get_results(q, 100, &res, nullptr)) && wf_alive(gen)) {}
        if (!fin) {   // stale: a finished search is deleted here, a running one is freed by mdns_free()
            mdns_query_async_delete(q);
            break;
        }
        mdns_query_async_delete(q);
        if (!res) continue;
        if (wf_lock_alive(gen)) {
            for (mdns_result_t* r = res; r; r = r->next) {
                for (mdns_ip_addr_t* a = r->addr; a; a = a->next) {
                    if (a->addr.type != ESP_IPADDR_TYPE_V4) continue;
                    Host* h = ln_add(a->addr.u_addr.ip4.addr);
                    if (!h) continue;
                    if (!h->name[0]) wf_sanitize(h->name, sizeof h->name, r->hostname ? r->hostname : r->instance_name ? r->instance_name : "");
                    if (!strstr(h->svc, s[1]) && strlen(h->svc) + strlen(s[1]) + 1 < sizeof h->svc)
                        snprintf(h->svc + strlen(h->svc), sizeof h->svc - strlen(h->svc), "%s%s", h->svc[0] ? " " : "", s[1]);
                    printf("#EVT wifi.lan mdns %s %s %s\n", wf_ip(h->ip), s[1], h->name);
                }
            }
            ln_dirty = ln_dirty + 1;
            wf_unlock();
        }
        mdns_query_results_free(res);
    }
    mdns_free();
}
static void ln_job(uint32_t gen, void*) {
    ln_status_set(gen, "CONNECTING");
    if (!wf_connect(gen, 10000)) { ln_status_set(gen, "NO SAVED NET"); return; }
    uint32_t ip, gw, mask;
    if (!wf_ipinfo(&ip, &gw, &mask)) { ln_status_set(gen, "NO IP"); return; }
    mask = htonl(0xFFFFFF00) | mask;        // never sweep more than the local /24
    uint32_t net = ip & mask;
    if (wf_lock_alive(gen)) {
        Host* me = ln_add(ip);
        if (me) { esp_wifi_get_mac(WIFI_IF_STA, me->mac); me->has_mac = true; me->self = true; snprintf(me->name, sizeof me->name, "THIS STICK"); }
        wf_unlock();
    }
    uint32_t base = ntohl(net);
    for (int h = 1; h < 255 && wf_alive(gen); h += 8) {
        uint32_t batch[8]; int nb = 0;
        for (int k = h; k < h + 8 && k < 255; k++) { uint32_t a = htonl(base + k); if (a != ip) batch[nb++] = a; }
        wf_arp_request(batch, nb);
        if (!wf_sleep(gen, 300)) break;
        ln_harvest(gen, net, mask);
        ln_status_set(gen, fmt("ARP SWEEP %d%%", h * 100 / 254));
    }
    if (!wf_alive(gen)) return;
    ln_mdns(gen);
    if (!wf_lock_alive(gen)) return;
    ln_done = true;
    snprintf(ln_status, sizeof ln_status, "%d HOSTS", ln_n);
    ln_dirty = ln_dirty + 1;
    wf_unlock();
    printf("#EVT wifi.lan done %d\n", ln_n);
}
static void ln_render() {
    if (!ln_body) return;
    lv_obj_clean(ln_body);
    wf_lock();
    ui_title_sub(fmt("%d UP", ln_n));
    ui_text(ln_body, 4, 3, ln_status, S11, P.soft);
    ui_hline(ln_body, 0, 17, SCR_W, P.ink);
    if (ln_sel >= ln_n) ln_sel = ln_n ? ln_n - 1 : 0;
    if (ln_sel < ln_top) ln_top = ln_sel;
    if (ln_sel >= ln_top + 7) ln_top = ln_sel - 6;
    for (int i = 0; i < 7 && ln_top + i < ln_n; i++) {
        const Host& h = ln_hosts[ln_top + i];
        bool sel = ln_top + i == ln_sel;
        lv_obj_t* r = ui_rect(ln_body, 0, 18 + i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        const char* v = h.has_mac ? wf_vendor(h.mac) : nullptr;
        const char* label = h.name[0] ? h.name : v ? v : "";
        ui_text(r, 4, 2, fmt(".%-3u %s", (unsigned)(ntohl(h.ip) & 255), wf_clip(label, 13)), S11, ink);
        ui_text(r, 4, 13, h.has_mac ? wf_mac(h.mac) : (h.svc[0] ? wf_clip(h.svc, 18) : "NO ARP"), S11, soft);
    }
    if (ln_n > 7) {
        int hh = 7 * 24, th = hh * 7 / ln_n; if (th < 6) th = 6;
        ui_rect(ln_body, SCR_W - 2, 18 + (hh - th) * ln_top / (ln_n - 7), 2, th, P.ink);
    }
    wf_unlock();
}
static void ln_dump() {
    wf_lock();
    printf("#EVT wifi.lan status %s\n", ln_status);
    for (int i = 0; i < ln_n; i++) {
        const Host& h = ln_hosts[i];
        const char* v = h.has_mac ? wf_vendor(h.mac) : nullptr;
        printf("#EVT wifi.lan.host %s %s %s name=%s svc=%s\n", wf_ip(h.ip), h.has_mac ? wf_mac(h.mac) : "-", v ? v : "-", h.name, h.svc);
    }
    wf_unlock();
}
static void ln_start() {
    wf_stop_activity();
    wf_lock(); ln_n = 0; ln_sel = ln_top = 0; ln_done = false; ln_status[0] = 0; ln_dirty = ln_dirty + 1; wf_unlock();
    wf_run(ln_job, nullptr, "wf_lan", 8192);
}
static void ln_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "LAN SCAN", "");
    ln_body = ui_body(root);
    ui_keys("PORTS", false, "NEXT", false);
    g_wf_dump = ln_dump;
    char s[8][33];
    if (!wifi_saved(s, 8)) {
        ui_text(ln_body, 4, 8, "NO SAVED NETWORK", S11, P.ink);
        ui_text(ln_body, 4, 24, "wifi add SSID PASS", S11, P.soft);
        return;
    }
    if (!wf_up()) { ui_text(ln_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    if (!(ln_done && wifi_connected())) ln_start();   // returning from PORTS keeps the list
    ln_seen = ln_dirty - 1;
}
static void ln_leave() { wf_leave(); ln_body = nullptr; g_wf_dump = nullptr; }
static void ln_tick(uint32_t) { if (ln_dirty != ln_seen) { ln_seen = ln_dirty; ln_render(); } }

// ---------- PORTS sub-screen ----------
static const struct { uint16_t port; const char* name; } PORTS[] = {
    {21, "FTP"}, {22, "SSH"}, {23, "TELNET"}, {53, "DNS"}, {80, "HTTP"}, {139, "NBT"}, {443, "HTTPS"},
    {445, "SMB"}, {554, "RTSP"}, {631, "IPP"}, {1883, "MQTT"}, {3389, "RDP"}, {5000, "UPNP"}, {5900, "VNC"},
    {8000, "HTTP2"}, {8080, "PROXY"}, {8443, "HTTPS2"}, {8883, "MQTTS"}, {9100, "PRINT"}, {62078, "IOS"},
};
#define NPORTS (int)(sizeof(PORTS) / sizeof(PORTS[0]))
static Host lp_host;
static int8_t lp_state[NPORTS];      // 0 pending, 1 open, 2 closed
static volatile uint32_t lp_dirty = 0;
static uint32_t lp_seen = 0;
static lv_obj_t* lp_body;

static int tcp_probe(uint32_t gen, uint32_t ip, uint16_t port, int timeout_ms) {
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) return 2;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = ip;
    int r = connect(s, (struct sockaddr*)&a, sizeof a);
    int res = 2;
    if (r == 0) res = 1;
    else if (errno == EINPROGRESS) {
        for (int left = timeout_ms; left > 0 && wf_alive(gen); left -= 150) {   // 150 ms slices
            int d = left > 150 ? 150 : left;
            fd_set w; FD_ZERO(&w); FD_SET(s, &w);
            struct timeval tv = {0, d * 1000};
            int sr = select(s + 1, nullptr, &w, nullptr, &tv);
            if (sr < 0) break;
            if (sr == 0) continue;
            int err = 0; socklen_t l = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &l);
            res = err == 0 ? 1 : 2;
            break;
        }
    }
    close(s);
    return res;
}
static void lp_job(uint32_t gen, void*) {
    for (int i = 0; i < NPORTS && wf_alive(gen); i++) {
        int v = tcp_probe(gen, lp_host.ip, PORTS[i].port, 450);
        if (!wf_lock_alive(gen)) return;
        lp_state[i] = v; lp_dirty = lp_dirty + 1;
        wf_unlock();
        if (v == 1) printf("#EVT wifi.lan port %s %u open\n", wf_ip(lp_host.ip), PORTS[i].port);
    }
    printf("#EVT wifi.lan ports_done %s\n", wf_ip(lp_host.ip));
}
static void lp_render() {
    if (!lp_body) return;
    lv_obj_clean(lp_body);
    const Host& h = lp_host;
    ui_text(lp_body, 4, 3, wf_ip(h.ip), S11, P.ink);
    const char* v = h.has_mac ? wf_vendor(h.mac) : nullptr;
    ui_text(lp_body, 4, 16, h.has_mac ? wf_mac(h.mac) : "NO ARP REPLY", S11, P.soft);
    ui_text(lp_body, 4, 29, wf_clip(h.name[0] ? h.name : (v ? v : "UNKNOWN"), 18), S11, P.soft);
    ui_text(lp_body, 4, 42, h.svc[0] ? wf_clip(h.svc, 18) : "NO MDNS SERVICES", S11, P.soft);
    ui_dash(lp_body, 4, 57, SCR_W - 8);
    int y = 62, open = 0, done = 0;
    wf_lock();
    for (int i = 0; i < NPORTS; i++) {
        if (lp_state[i]) done++;
        if (lp_state[i] != 1) continue;
        open++;
        if (y > 166) continue;
        ui_text(lp_body, 4, y, fmt("%u", PORTS[i].port), S11, P.ink);
        ui_text(lp_body, 46, y, PORTS[i].name, S11, P.ink);
        ui_stamp(lp_body, SCR_W - 4, y, "OPEN", P.ink, true);
        y += 14;
    }
    wf_unlock();
    if (done < NPORTS) ui_text(lp_body, 4, 178, fmt("PROBING %d/%d", done, NPORTS), S11, P.soft);
    else ui_text(lp_body, 4, 178, fmt("%d OPEN %d CLOSED", open, NPORTS - open), S11, P.soft);
    if (done == NPORTS && !open) ui_text(lp_body, 4, y, "NO COMMON PORTS", S11, P.soft);
}
static void lp_dump() {
    printf("#EVT wifi.lan.ports %s", wf_ip(lp_host.ip));
    for (int i = 0; i < NPORTS; i++) if (lp_state[i] == 1) printf(" %u", PORTS[i].port);
    printf("\n");
}
static void lp_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "PORTS", fmt(".%u", (unsigned)(ntohl(lp_host.ip) & 255)));
    lp_body = ui_body(root);
    ui_keys("RESCAN", false, "", false);
    g_wf_dump = lp_dump;
    memset(lp_state, 0, sizeof lp_state);
    lp_seen = lp_dirty - 1;
    wf_run(lp_job, nullptr, "wf_ports", 4096);
}
static void lp_leave() { wf_stop_activity(); lp_body = nullptr; }   // parent owns the radio
static void lp_tick(uint32_t) { if (lp_dirty != lp_seen) { lp_seen = lp_dirty; lp_render(); } }
static bool lp_key(Key k) {
    if (k == K_A_TAP) { wf_stop_activity(); memset(lp_state, 0, sizeof lp_state); lp_dirty = lp_dirty + 1; wf_run(lp_job, nullptr, "wf_ports", 4096); return true; }
    return false;
}
static const App WF_LAN_PORTS = {"wifi.lan.ports", "PORTS", WF_MOD, lp_enter, lp_leave, lp_key, lp_tick, false, 200};

static bool ln_key(Key k) {
    if ((k == K_B_TAP) && ln_n) { ln_sel = (ln_sel + 1) % ln_n; ln_render(); return true; }
    if (k == K_A_TAP && ln_n && wifi_connected()) {
        wf_lock(); lp_host = ln_hosts[ln_sel]; wf_unlock();
        wf_push(&WF_LAN_PORTS);
        return true;
    }
    return false;
}
const App WF_LAN = {"wifi.lan", "LAN SCAN", WF_MOD, ln_enter, ln_leave, ln_key, ln_tick, false, 200};

// =====================================================================
// TRACEROUTE (NET TOOLS sub-screen): UDP probes to 33434+ with TTL 1..16, ICMP replies on a raw socket.
// =====================================================================
#define TR_MAX 16
enum TrKind : uint8_t { TK_PENDING, TK_HOP, TK_REACHED, TK_TIMEOUT, TK_UNREACH };
struct TrHop { uint32_t ip; int ms; TrKind kind; };
static TrHop tr_hops[TR_MAX];
static int tr_n, tr_sel, tr_top;
static bool tr_follow = true, tr_done;
static char tr_status[19] = "", tr_dest[19] = "";
static volatile uint32_t tr_dirty = 0;
static uint32_t tr_seen = 0;
static lv_obj_t* tr_body;

static void tr_status_set(uint32_t gen, const char* s) {
    if (!wf_lock_alive(gen)) return;
    wf_sanitize(tr_status, sizeof tr_status, s);
    tr_dirty = tr_dirty + 1;
    wf_unlock();
}
static void tr_job(uint32_t gen, void*) {
    if (!wifi_connected()) {
        tr_status_set(gen, "CONNECTING");
        if (!wf_connect(gen, 10000)) { tr_status_set(gen, "NO SAVED NET"); printf("#EVT wifi.trace fail nonet\n"); return; }
    }
    char host[64] = "1.1.1.1";
    cfg_get("trace_host", host, sizeof host);
    uint32_t dst = 0;
    struct in_addr ia;
    if (inet_aton(host, &ia)) dst = ia.s_addr;
    else { tr_status_set(gen, "RESOLVING"); uint32_t ips[1]; if (wf_resolve(host, ips, 1)) dst = ips[0]; }
    if (!dst) { tr_status_set(gen, "NO ADDRESS"); printf("#EVT wifi.trace fail resolve\n"); return; }
    if (wf_lock_alive(gen)) { snprintf(tr_dest, sizeof tr_dest, "%s", wf_ip(dst)); wf_unlock(); }
    int icmp = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    int udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (icmp < 0 || udp < 0) {
        if (icmp >= 0) close(icmp);
        if (udp >= 0) close(udp);
        tr_status_set(gen, "NO RAW SOCKET");
        printf("#EVT wifi.trace fail socket\n");
        return;
    }
    tr_status_set(gen, fmt("TO %s", wf_ip(dst)));
    static uint8_t buf[256];
    const char probe[12] = {'e', 'v', 'e', 'r', 'y', 'd', 'a', 'y', '-', 's', 't', 'k'};
    const char* end = "max";
    int hop = 0;
    for (int ttl = 1; ttl <= TR_MAX; ttl++) {
        if (!wf_alive(gen)) { end = "stopped"; break; }
        hop = ttl;
        uint16_t port = (uint16_t)(33434 + ttl - 1);
        setsockopt(udp, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl);
        struct sockaddr_in to = {};
        to.sin_family = AF_INET; to.sin_port = htons(port); to.sin_addr.s_addr = dst;
        int64_t t0 = esp_timer_get_time(), deadline = t0 + 1000000;
        TrHop h = {0, -1, TK_TIMEOUT};
        if (sendto(udp, probe, sizeof probe, 0, (struct sockaddr*)&to, sizeof to) >= 0) {
            for (;;) {
                int64_t left = deadline - esp_timer_get_time();
                if (left <= 0 || !wf_alive(gen)) break;
                fd_set rf; FD_ZERO(&rf); FD_SET(icmp, &rf);
                if (left > 200000) left = 200000;   // re-check the generation every 200 ms
                struct timeval tv = {(long)(left / 1000000), (long)(left % 1000000)};
                if (select(icmp + 1, &rf, nullptr, nullptr, &tv) <= 0) break;
                struct sockaddr_in from = {}; socklen_t fl = sizeof from;
                int n = recvfrom(icmp, buf, sizeof buf, 0, (struct sockaddr*)&from, &fl);
                if (n <= 0) continue;
                uint32_t src = 0; uint8_t type = 0, code = 0;
                if (!tr_match(buf, n, dst, port, &src, &type, &code)) continue;   // stale or unrelated ICMP
                h.ip = src ? src : from.sin_addr.s_addr;
                h.ms = (int)((esp_timer_get_time() - t0) / 1000);
                h.kind = type == 11 ? TK_HOP : code == 3 ? TK_REACHED : TK_UNREACH;
                break;
            }
        }
        if (!wf_lock_alive(gen)) { end = "stopped"; break; }
        tr_hops[ttl - 1] = h;
        tr_n = ttl;
        tr_dirty = tr_dirty + 1;
        wf_unlock();
        if (h.kind == TK_TIMEOUT) printf("#EVT wifi.trace %d * -\n", ttl);
        else printf("#EVT wifi.trace %d %s %d\n", ttl, wf_ip(h.ip), h.ms);
        if (h.kind == TK_REACHED) { end = "reached"; break; }
        if (h.kind == TK_UNREACH) { end = "unreachable"; break; }
    }
    close(udp);
    close(icmp);
    if (wf_lock_alive(gen)) {
        tr_done = true;
        if (!strcmp(end, "reached")) snprintf(tr_status, sizeof tr_status, "REACHED IN %d", hop);
        else if (!strcmp(end, "max")) snprintf(tr_status, sizeof tr_status, "NO END IN %d HOPS", TR_MAX);
        else if (!strcmp(end, "unreachable")) snprintf(tr_status, sizeof tr_status, "UNREACHABLE");
        else snprintf(tr_status, sizeof tr_status, "STOPPED");
        tr_dirty = tr_dirty + 1;
        wf_unlock();
    }
    printf("#EVT wifi.trace done %d %s\n", hop, end);
}
static void tr_render() {
    if (!tr_body) return;
    lv_obj_clean(tr_body);
    wf_lock();
    ui_title_sub(tr_done ? "DONE" : fmt("%d", tr_n));   // "TRACEROUTE" leaves room for 4 chars
    ui_text(tr_body, 4, 3, tr_status, S11, P.soft);
    ui_hline(tr_body, 0, 17, SCR_W, P.ink);
    int n = tr_n;
    if (tr_follow && n) tr_sel = n - 1;
    if (tr_sel >= n) tr_sel = n ? n - 1 : 0;
    if (tr_sel < tr_top) tr_top = tr_sel;
    if (tr_sel >= tr_top + 7) tr_top = tr_sel - 6;
    for (int i = 0; i < 7 && tr_top + i < n; i++) {
        const TrHop& h = tr_hops[tr_top + i];
        bool sel = tr_top + i == tr_sel;
        lv_obj_t* r = ui_rect(tr_body, 0, 18 + i * 24, SCR_W, 24, sel ? P.orange : P.paper);
        if (!sel) ui_hline(r, 0, 23, SCR_W, P.rule);
        lv_color_t ink = sel ? P.onOrange : P.ink, soft = sel ? P.onOrange : P.soft;
        int num = tr_top + i + 1;
        if (h.kind == TK_TIMEOUT) {
            ui_text(r, 4, 2, fmt("%2d *", num), S11, ink);
            ui_text(r, 4, 13, "NO REPLY 1 S", S11, soft);
        } else {
            ui_text(r, 4, 2, fmt("%2d %s", num, wf_ip(h.ip)), S11, ink);
            ui_text(r, 4, 13, fmt("   %d MS%s", h.ms, h.kind == TK_REACHED ? "  REACHED" : h.kind == TK_UNREACH ? "  UNREACH" : ""), S11, soft);
        }
    }
    if (n > 7) {
        int hh = 7 * 24, th = hh * 7 / n; if (th < 6) th = 6;
        ui_rect(tr_body, SCR_W - 2, 18 + (hh - th) * tr_top / (n - 7), 2, th, P.ink);
    }
    if (!n) ui_text(tr_body, 4, 26, tr_dest[0] ? "WAITING FOR HOP 1" : "", S11, P.soft);
    wf_unlock();
}
static void tr_dump() {
    wf_lock();
    printf("#EVT wifi.trace.status %s\n", tr_status);
    for (int i = 0; i < tr_n; i++) {
        const TrHop& h = tr_hops[i];
        if (h.kind == TK_TIMEOUT) printf("#EVT wifi.trace.hop %d * -\n", i + 1);
        else printf("#EVT wifi.trace.hop %d %s %d\n", i + 1, wf_ip(h.ip), h.ms);
    }
    wf_unlock();
}
static void tr_start() {
    wf_stop_activity();
    wf_lock(); tr_n = 0; tr_sel = tr_top = 0; tr_follow = true; tr_done = false; tr_status[0] = 0; tr_dest[0] = 0; tr_dirty = tr_dirty + 1; wf_unlock();
    wf_run(tr_job, nullptr, "wf_trace", 6144);
}
static void tr_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "TRACEROUTE", "");
    tr_body = ui_body(root);
    ui_keys("AGAIN", false, "NEXT", false);
    g_wf_dump = tr_dump;
    tr_seen = tr_dirty - 1;
    tr_start();
}
static void tr_leave() { wf_stop_activity(); tr_body = nullptr; }   // parent (NET TOOLS) owns the radio
static void tr_tick(uint32_t) { if (tr_dirty != tr_seen) { tr_seen = tr_dirty; tr_render(); } }
static bool tr_key(Key k) {
    if (k == K_A_TAP) { tr_start(); return true; }
    int n = tr_n;
    if ((k == K_B_TAP) && n) { tr_follow = false; tr_sel = (tr_sel + 1) % n; tr_render(); return true; }
    return false;
}
static const App WF_TRACE = {"wifi.trace", "TRACEROUTE", WF_MOD, tr_enter, tr_leave, tr_key, tr_tick, false, 200};

// =====================================================================
// NET TOOLS
// =====================================================================
static const char* const TL_ITEMS[] = {"PING GATEWAY", "PING 1.1.1.1", "TRACEROUTE", "DNS LOOKUP", "PUBLIC IP", "SPEED TEST"};
#define TL_N 6
#define TL_TRACE 2
static Menu tl_menu;
static lv_obj_t *tl_body, *tl_out_c;
static char tl_out[7][19];
static volatile uint32_t tl_dirty = 0;
static uint32_t tl_seen = 0;
static int tl_sel = 0;

static void tl_line(uint32_t gen, int i, const char* s) {
    if (!wf_lock_alive(gen)) return;
    wf_sanitize(tl_out[i], sizeof tl_out[i], s);   // may carry HTTP/JSON text from the network
    tl_dirty = tl_dirty + 1;
    printf("#EVT wifi.tools %d %s\n", i, tl_out[i]);
    wf_unlock();
}
static void tl_clear() { wf_lock(); for (auto& l : tl_out) l[0] = 0; tl_dirty = tl_dirty + 1; wf_unlock(); }

// The ping thread finishes its current probe after esp_ping_stop() and then still calls back with cb_args,
// so the result lives in statics (never on this job's stack) and cb_args carries a session id: callbacks
// from a session this job has abandoned (left the screen mid-ping) are ignored.
struct PingRes { int ok, lost; uint32_t mn, mx, sum; };
static PingRes s_ping;
static SemaphoreHandle_t s_ping_done;
static volatile uint32_t s_ping_sess = 0;
static bool ping_cur(void* a) { return (uint32_t)(uintptr_t)a == s_ping_sess; }
static void ping_ok(esp_ping_handle_t h, void* a) {
    if (!ping_cur(a)) return;
    PingRes* r = &s_ping; uint32_t t = 0;
    esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof t);
    r->ok++; r->sum += t; if (t < r->mn) r->mn = t; if (t > r->mx) r->mx = t;
}
static void ping_to(esp_ping_handle_t, void* a) { if (ping_cur(a)) s_ping.lost++; }
static void ping_end(esp_ping_handle_t, void* a) { if (ping_cur(a)) xSemaphoreGive(s_ping_done); }
static void tl_ping(uint32_t gen, uint32_t ip) {
    tl_line(gen, 0, fmt("PING %s", wf_ip(ip)));
    if (!s_ping_done) s_ping_done = xSemaphoreCreateBinary();   // created once, never deleted
    if (!s_ping_done) { tl_line(gen, 1, "PING FAILED"); return; }
    uint32_t sess = s_ping_sess + 1;
    s_ping_sess = sess;
    xSemaphoreTake(s_ping_done, 0);                               // drop a stale give
    s_ping = {0, 0, 0xFFFFFFFF, 0, 0};
    esp_ping_config_t pc = ESP_PING_DEFAULT_CONFIG();
    pc.count = 5; pc.interval_ms = 300; pc.timeout_ms = 1000;
    pc.target_addr.type = IPADDR_TYPE_V4;
    pc.target_addr.u_addr.ip4.addr = ip;
    esp_ping_callbacks_t cb = {};
    cb.cb_args = (void*)(uintptr_t)sess; cb.on_ping_success = ping_ok; cb.on_ping_timeout = ping_to; cb.on_ping_end = ping_end;
    esp_ping_handle_t h;
    if (esp_ping_new_session(&pc, &cb, &h) != ESP_OK) { tl_line(gen, 1, "PING FAILED"); return; }
    esp_ping_start(h);
    bool done = false;
    for (int w = 0; w < 10000 && wf_alive(gen); w += 200) if (xSemaphoreTake(s_ping_done, pdMS_TO_TICKS(200)) == pdTRUE) { done = true; break; }
    esp_ping_stop(h);
    esp_ping_delete_session(h);   // the ping thread frees the session itself once its current probe ends
    if (!done) s_ping_sess = sess + 1;   // abandon: late callbacks of this session are ignored
    PingRes r = s_ping;
    tl_line(gen, 1, fmt("%d/5 REPLIES", r.ok));
    if (r.ok) {
        tl_line(gen, 2, fmt("AVG %lu MS", (unsigned long)(r.sum / r.ok)));
        tl_line(gen, 3, fmt("MIN %lu MAX %lu", (unsigned long)r.mn, (unsigned long)r.mx));
    }
    if (r.lost) tl_line(gen, 4, fmt("LOST %d", r.lost));
}
static void tl_dns(uint32_t gen) {
    char host[64] = "example.com";
    cfg_get("dns_host", host, sizeof host);
    tl_line(gen, 0, wf_clip(host, 18));
    uint32_t t0 = now_ms();
    uint32_t ips[4];
    int n = wf_resolve(host, ips, 4);
    uint32_t dt = now_ms() - t0;
    if (!n) { tl_line(gen, 1, "NO ANSWER"); return; }
    for (int i = 0; i < n; i++) tl_line(gen, 1 + i, wf_ip(ips[i]));
    tl_line(gen, 1 + n, fmt("IN %lu MS", (unsigned long)dt));
}
static void tl_pubip(uint32_t gen) {
    static char buf[1024];
    int st = 0;
    tl_line(gen, 0, "IPINFO.IO");
    if (wf_http_get("https://ipinfo.io/json", "application/json", buf, sizeof buf, &st, 8000) <= 0 || st != 200) { tl_line(gen, 1, fmt("FAILED %d", st)); return; }
    cJSON* j = cJSON_Parse(buf);
    if (!j) { tl_line(gen, 1, "BAD REPLY"); return; }
    auto str = [&](const char* k) { cJSON* v = cJSON_GetObjectItem(j, k); return cJSON_IsString(v) ? v->valuestring : ""; };
    tl_line(gen, 1, str("ip"));
    const char* org = str("org");     // "AS3352 Telefonica de Espana"
    const char* sp = strchr(org, ' ');
    char asn[19] = "";
    snprintf(asn, sizeof asn, "%.*s", sp ? (int)(sp - org) : 18, org);
    tl_line(gen, 2, asn);
    if (sp) tl_line(gen, 3, wf_clip(sp + 1, 18));
    tl_line(gen, 4, fmt("%s %s", wf_clip(str("city"), 14), str("country")));
    cJSON_Delete(j);
}
static void tl_speed(uint32_t gen) {
    char url[128] = "https://speed.cloudflare.com/__down?bytes=3000000";
    cfg_get("speed_url", url, sizeof url);
    tl_line(gen, 0, "DOWNLOADING");
    esp_http_client_config_t c = {};
    c.url = url; c.timeout_ms = 8000; c.crt_bundle_attach = esp_crt_bundle_attach; c.buffer_size = 4096;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return;
    static char buf[4096];
    int64_t total = 0;
    uint32_t t0 = now_ms(), last = t0;
    if (esp_http_client_open(h, 0) == ESP_OK) {
        int64_t len = esp_http_client_fetch_headers(h);
        int st = esp_http_client_get_status_code(h);
        if (st != 200) tl_line(gen, 1, fmt("HTTP %d", st));
        else {
            while (wf_alive(gen) && now_ms() - t0 < 20000) {
                int r = esp_http_client_read(h, buf, sizeof buf);
                if (r <= 0) break;
                total += r;
                if (now_ms() - last > 300) {
                    last = now_ms();
                    float s = (last - t0) / 1000.0f;
                    tl_line(gen, 1, fmt("%.1f MB %.1f S", total / 1e6, s));
                    tl_line(gen, 2, fmt("%.1f MBIT/S", total * 8 / 1e6 / s));
                }
            }
            (void)len;
        }
    } else tl_line(gen, 1, "CONNECT FAILED");
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    if (total > 0) {
        float s = (now_ms() - t0) / 1000.0f;
        tl_line(gen, 0, "DONE");
        tl_line(gen, 1, fmt("%.1f MB %.1f S", total / 1e6, s));
        tl_line(gen, 2, fmt("%.1f MBIT/S", total * 8 / 1e6 / s));
    }
}
static void tl_job(uint32_t gen, void* arg) {
    int t = (int)(intptr_t)arg;
    if (!wifi_connected()) {
        tl_line(gen, 0, "CONNECTING");
        if (!wf_connect(gen, 10000)) { tl_line(gen, 0, "NO SAVED NET"); tl_line(gen, 1, "wifi add SSID PASS"); return; }
        tl_line(gen, 0, "");
    }
    switch (t) {
        case 0: { uint32_t gw = 0; wf_ipinfo(nullptr, &gw, nullptr); if (gw) tl_ping(gen, gw); else tl_line(gen, 0, "NO GATEWAY"); break; }
        case 1: tl_ping(gen, 0x01010101); break;
        case 3: tl_dns(gen); break;
        case 4: tl_pubip(gen); break;
        case 5: tl_speed(gen); break;
    }
    printf("#EVT wifi.tools done %d\n", t);
}
static void tl_render_out() {
    if (!tl_out_c) return;
    lv_obj_clean(tl_out_c);
    wf_lock();
    for (int i = 0; i < 7; i++) ui_text(tl_out_c, 4, i * 13, tl_out[i], S11, i == 0 ? P.soft : P.ink);
    wf_unlock();
}
static void tl_dump() { wf_lock(); for (int i = 0; i < 7; i++) printf("#EVT wifi.tools.out %d %s\n", i, tl_out[i]); wf_unlock(); }
static void tl_tick(uint32_t);
static void tl_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "NET TOOLS", "");
    tl_body = ui_body(root);
    ui_keys("RUN", false, "NEXT", false);
    g_wf_dump = tl_dump;
    tl_menu = Menu();
    menu_build(tl_menu, tl_body, 0, 5 * 18, 18);
    for (int i = 0; i < TL_N; i++) menu_set(tl_menu, i, TL_ITEMS[i], nullptr);
    tl_menu.sel = tl_sel;
    menu_render(tl_menu);
    ui_dash(tl_body, 4, 94, SCR_W - 8);
    tl_out_c = ui_rect(tl_body, 0, 99, SCR_W, 92, P.paper);
    if (!wf_up()) { ui_text(tl_out_c, 4, 0, "RADIO FAILED", S11, P.redtext); return; }
    tl_seen = tl_dirty - 1;
    tl_tick(0);
}
static void tl_leave() { wf_leave(); tl_body = tl_out_c = nullptr; g_wf_dump = nullptr; }
static void tl_tick(uint32_t) {
    if (tl_dirty != tl_seen) { tl_seen = tl_dirty; tl_render_out(); }
    static int shown = -1;
    int c = wifi_connected();
    if (tl_body && c != shown) { shown = c; ui_title_sub(c ? "UP" : ""); }
}
static bool tl_key(Key k) {
    if (k == K_B_TAP) { menu_next(tl_menu); tl_sel = tl_menu.sel; return true; }
    if (k == K_A_TAP) {
        char s[8][33];
        wf_stop_activity();
        tl_clear();
        if (!wifi_saved(s, 8)) { snprintf(tl_out[0], 19, "NO SAVED NETWORK"); snprintf(tl_out[1], 19, "wifi add SSID PASS"); tl_dirty = tl_dirty + 1; return true; }
        if (tl_menu.sel == TL_TRACE) { wf_push(&WF_TRACE); return true; }   // own screen: 16 hops need rows
        wf_run(tl_job, (void*)(intptr_t)tl_menu.sel, "wf_tool", 10240);
        return true;
    }
    return false;
}
const App WF_TOOLS = {"wifi.tools", "NET TOOLS", WF_MOD, tl_enter, tl_leave, tl_key, tl_tick, false, 200};
