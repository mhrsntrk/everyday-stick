// Module 03 WIFI > NET CHECK: is the network I just joined lying to me?
// Captive portal, DNS hijack (system DNS vs DoH 1.1.1.1), NXDOMAIN rewriting, TLS interception
// (chain must validate against the built-in bundle, issuer reported), gateway vendor, ARP spoof watch.
#include "wifi_core.h"
#include "wifi_net.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_tls.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/etharp.h"
#include "lwip/netif.h"

// Jobs run on core 1 in parallel with the UI: use the per-core formatter (see wf_fmt in wifi_core.h).
#define fmt wf_fmt

// ---------------- shared network helpers (wifi_net.h) ----------------
int wf_http_get(const char* url, const char* accept, char* buf, int len, int* status, int timeout_ms) {
    esp_http_client_config_t c = {};
    c.url = url;
    c.timeout_ms = timeout_ms;
    c.disable_auto_redirect = true;
    c.crt_bundle_attach = esp_crt_bundle_attach;
    c.buffer_size = 1024;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    if (accept) esp_http_client_set_header(h, "Accept", accept);
    esp_http_client_set_header(h, "User-Agent", "everyday-stick");
    int got = -1;
    if (esp_http_client_open(h, 0) == ESP_OK) {
        esp_http_client_fetch_headers(h);
        if (status) *status = esp_http_client_get_status_code(h);
        got = 0;
        while (buf && got < len - 1) {
            int r = esp_http_client_read(h, buf + got, len - 1 - got);
            if (r <= 0) break;
            got += r;
        }
        if (buf) buf[got] = 0;
    } else if (status) *status = 0;
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return got;
}
int wf_resolve(const char* name, uint32_t* out, int max) {
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(name, nullptr, &hints, &res) != 0 || !res) return 0;
    int n = 0;
    for (struct addrinfo* p = res; p && n < max; p = p->ai_next) {
        uint32_t a = ((struct sockaddr_in*)p->ai_addr)->sin_addr.s_addr;
        bool dup = false;
        for (int i = 0; i < n; i++) if (out[i] == a) dup = true;
        if (!dup) out[n++] = a;
    }
    freeaddrinfo(res);
    return n;
}
const char* wf_ip(uint32_t a) { return fmt("%u.%u.%u.%u", (unsigned)(a & 255), (unsigned)((a >> 8) & 255), (unsigned)((a >> 16) & 255), (unsigned)(a >> 24)); }

struct ArpCtx { uint32_t ip; int n; uint32_t ips[ARP_TABLE_SIZE]; uint8_t macs[ARP_TABLE_SIZE][6]; uint32_t req[8]; int nreq; };
static esp_err_t arp_req_cb(void* p) {
    ArpCtx* c = (ArpCtx*)p;
    if (!netif_default) return ESP_FAIL;
    for (int i = 0; i < c->nreq; i++) { ip4_addr_t a; a.addr = c->req[i]; etharp_request(netif_default, &a); }
    return ESP_OK;
}
static esp_err_t arp_read_cb(void* p) {
    ArpCtx* c = (ArpCtx*)p;
    c->n = 0;
    for (size_t i = 0; i < ARP_TABLE_SIZE; i++) {
        ip4_addr_t* ip; struct netif* nif; struct eth_addr* eth;
        if (etharp_get_entry(i, &ip, &nif, &eth) == 1) {
            c->ips[c->n] = ip->addr;
            memcpy(c->macs[c->n], eth->addr, 6);
            c->n++;
        }
    }
    return ESP_OK;
}
void wf_arp_request(const uint32_t* ips, int n) {
    ArpCtx c = {};
    for (int i = 0; i < n && i < 8; i++) c.req[c.nreq++] = ips[i];
    esp_netif_tcpip_exec(arp_req_cb, &c);
}
int wf_arp_table(uint32_t* ips, uint8_t (*macs)[6], int max) {
    ArpCtx c = {};
    esp_netif_tcpip_exec(arp_read_cb, &c);
    int n = c.n < max ? c.n : max;
    memcpy(ips, c.ips, n * 4);
    memcpy(macs, c.macs, n * 6);
    return n;
}
bool wf_arp_lookup(uint32_t ip, uint8_t* mac, int wait_ms, uint32_t gen) {
    wf_arp_request(&ip, 1);
    if (!wf_sleep(gen, wait_ms)) return false;
    uint32_t ips[ARP_TABLE_SIZE]; uint8_t macs[ARP_TABLE_SIZE][6];
    int n = wf_arp_table(ips, macs, ARP_TABLE_SIZE);
    for (int i = 0; i < n; i++) if (ips[i] == ip) { memcpy(mac, macs[i], 6); return true; }
    return false;
}
bool wf_ipinfo(uint32_t* ip, uint32_t* gw, uint32_t* mask) {
    esp_netif_t* n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t i;
    if (!n || esp_netif_get_ip_info(n, &i) != ESP_OK) return false;
    if (ip) *ip = i.ip.addr;
    if (gw) *gw = i.gw.addr;
    if (mask) *mask = i.netmask.addr;
    return i.ip.addr != 0;
}

// ---------------- NET CHECK ----------------
enum { R_LINK, R_PORTAL, R_DNS, R_NX, R_TLS, R_GW, R_ARP, R_N };
static const char* const CK_NAMES[R_N] = {"LINK", "PORTAL", "DNS", "NXDOMAIN", "TLS", "GATEWAY", "ARP WATCH"};
struct CkRow { uint8_t v; char det[19]; };
static CkRow ck_rows[R_N];
static char ck_info[32][19];
static int ck_ninfo = 0;
static volatile uint32_t ck_dirty = 0;
static uint32_t ck_seen = 0;
static lv_obj_t* ck_body;

static void ck_set(uint32_t gen, int r, int v, const char* det) {
    if (!wf_lock_alive(gen)) return;
    ck_rows[r].v = v;
    wf_sanitize(ck_rows[r].det, sizeof ck_rows[r].det, det);
    ck_dirty = ck_dirty + 1;
    printf("#EVT wifi.check %s %s %s\n", CK_NAMES[r], v == 1 ? "PASS" : v == 2 ? "WARN" : v == 3 ? "FAIL" : v == 4 ? "SKIP" : "RUN", ck_rows[r].det);
    wf_unlock();
}
static void ck_info_add(uint32_t gen, const char* line) {
    if (!wf_lock_alive(gen)) return;
    // split long lines over 18-char rows
    int len = strlen(line);
    for (int off = 0; off < len && ck_ninfo < 32; off += 18) wf_sanitize(ck_info[ck_ninfo++], 19, line + off, len - off < 18 ? len - off : 18);
    ck_dirty = ck_dirty + 1;
    wf_unlock();
}
static bool is_bogus(uint32_t a) {
    uint8_t b0 = a & 255, b1 = (a >> 8) & 255;
    return b0 == 0 || b0 == 10 || b0 == 127 || (b0 == 172 && (b1 & 0xF0) == 16) || (b0 == 192 && b1 == 168) || (b0 == 100 && (b1 & 0xC0) == 64);
}
static int doh_query(const char* name, uint32_t* out, int max, int* rcode) {
    static char buf[1536];
    int st = 0;
    const char* hosts[2] = {"1.1.1.1", "cloudflare-dns.com"};
    int got = -1;
    for (int h = 0; h < 2 && got < 0; h++) {
        got = wf_http_get(fmt("https://%s/dns-query?name=%s&type=A", hosts[h], name), "application/dns-json", buf, sizeof buf, &st, 6000);
        if (st != 200) got = -1;
    }
    if (got <= 0) return -1;
    cJSON* j = cJSON_Parse(buf);
    if (!j) return -1;
    int n = 0;
    cJSON* s = cJSON_GetObjectItem(j, "Status");
    if (rcode) *rcode = cJSON_IsNumber(s) ? s->valueint : -1;
    cJSON* ans = cJSON_GetObjectItem(j, "Answer");
    cJSON* it;
    cJSON_ArrayForEach(it, ans) {
        cJSON* t = cJSON_GetObjectItem(it, "type");
        cJSON* d = cJSON_GetObjectItem(it, "data");
        if (cJSON_IsNumber(t) && t->valueint == 1 && cJSON_IsString(d) && n < max) {
            ip4_addr_t a;
            if (ip4addr_aton(d->valuestring, &a)) out[n++] = a.addr;
        }
    }
    cJSON_Delete(j);
    return n;
}
static int ck_portal(uint32_t gen) {
    int st = 0;
    int r = wf_http_get("http://connectivitycheck.gstatic.com/generate_204", nullptr, nullptr, 0, &st, 6000);
    if (r < 0 && st == 0) { ck_set(gen, R_PORTAL, 3, "NO INTERNET"); return 3; }
    if (st == 204) { ck_set(gen, R_PORTAL, 1, "204 NO PORTAL"); return 1; }
    ck_set(gen, R_PORTAL, 3, fmt("CAPTIVE %d", st));
    return 3;
}
static int ck_dns(uint32_t gen) {
    struct { const char* name; uint32_t known[2]; } T[2] = {
        {"one.one.one.one", {0x01010101, 0x01000001}},   // 1.1.1.1, 1.0.0.1 (network order)
        {"dns.google", {0x08080808, 0x04040808}},        // 8.8.8.8, 8.8.4.4
    };
    int worst = 1;
    char det[24] = "SYS = DOH";
    bool doh_ok = false;
    for (auto& t : T) {
        uint32_t sys[4], doh[4];
        int ns = wf_resolve(t.name, sys, 4);
        int rc = 0;
        int nd = doh_query(t.name, doh, 4, &rc);
        if (nd >= 0) doh_ok = true;
        ck_info_add(gen, fmt("%s", t.name));
        for (int i = 0; i < ns; i++) ck_info_add(gen, fmt(" SYS %s", wf_ip(sys[i])));
        for (int i = 0; i < nd; i++) ck_info_add(gen, fmt(" DOH %s", wf_ip(doh[i])));
        if (ns == 0) { worst = 3; snprintf(det, sizeof det, "NO SYSTEM DNS"); continue; }
        for (int i = 0; i < ns; i++) {
            bool ok = sys[i] == t.known[0] || sys[i] == t.known[1];
            for (int k = 0; k < (nd > 0 ? nd : 0); k++) if (doh[k] == sys[i]) ok = true;
            if (ok) continue;
            if (is_bogus(sys[i])) { worst = 3; snprintf(det, sizeof det, "BOGUS %s", wf_ip(sys[i])); }
            else if (worst < 2) { worst = 2; snprintf(det, sizeof det, "MISMATCH"); }
        }
    }
    if (!doh_ok && worst == 1) { worst = 2; snprintf(det, sizeof det, "DOH BLOCKED"); }
    ck_set(gen, R_DNS, worst, det);
    return worst;
}
static int ck_nx(uint32_t gen) {
    char name[48];
    snprintf(name, sizeof name, "nx-%08lx.example.com", (unsigned long)esp_random());
    ck_info_add(gen, "NX TEST");
    ck_info_add(gen, name);
    uint32_t ip[2];
    int n = wf_resolve(name, ip, 2);
    if (n > 0) { ck_set(gen, R_NX, 3, fmt("REWRITE %s", wf_ip(ip[0]))); return 3; }
    ck_set(gen, R_NX, 1, "NXDOMAIN KEPT");
    return 1;
}
static const char* dn_field(const char* dn, const char* key, char* out, int len) {
    // dn like "C=US, O=Google Trust Services, CN=WR2"
    out[0] = 0;
    const char* p = dn;
    size_t kl = strlen(key);
    while ((p = strstr(p, key))) {
        if ((p == dn || p[-1] == ' ' || p[-1] == ',') && p[kl] == '=') {
            p += kl + 1;
            int i = 0;
            while (*p && *p != ',' && i < len - 1) out[i++] = *p++;
            out[i] = 0;
            return out;
        }
        p += kl;
    }
    return out;
}
static int ck_tls_host(uint32_t gen, const char* host, char* issuer_out, int ilen) {
    static const char* const KNOWN[] = {"Google Trust", "DigiCert", "Let's Encrypt", "Sectigo", "GlobalSign", "Amazon",
        "Cloudflare", "Microsoft", "Entrust", "GoDaddy", "Starfield", "Apple", "ISRG", "Baltimore", "COMODO",
        "Certainly", "SSL.com", "IdenTrust", "Buypass", "Actalis", "HARICA", "QuoVadis", "Telia", "SwissSign",
        "Certum", "Unizeto", "GEANT", "ZeroSSL", "Trustwave", "thawte", "VeriSign", "Symantec", "RapidSSL"};
    esp_tls_cfg_t cfg = {};
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 7000;
    esp_tls_t* tls = esp_tls_init();
    if (!tls) return 2;
    int r = esp_tls_conn_new_sync(host, strlen(host), 443, &cfg, tls);
    int v;
    if (r == 1) {
        mbedtls_ssl_context* ssl = (mbedtls_ssl_context*)esp_tls_get_ssl_context(tls);
        const mbedtls_x509_crt* crt = ssl ? mbedtls_ssl_get_peer_cert(ssl) : nullptr;
        char dn[160] = "", o[48], cn[48];
        if (crt) mbedtls_x509_dn_gets(dn, sizeof dn, &crt->issuer);
        wf_sanitize(dn, sizeof dn, dn);   // certificate text comes from the network
        dn_field(dn, "O", o, sizeof o);
        dn_field(dn, "CN", cn, sizeof cn);
        snprintf(issuer_out, ilen, "%.20s", cn[0] ? cn : o);
        v = 2;
        for (auto k : KNOWN) if (strstr(dn, k)) v = 1;
        ck_info_add(gen, host);
        ck_info_add(gen, fmt(" O=%s", o));
        ck_info_add(gen, fmt(" CN=%s", cn));
        if (crt) {
            unsigned char h[32];
            mbedtls_sha256(crt->raw.p, crt->raw.len, h, 0);
            ck_info_add(gen, fmt(" SHA256 %02X%02X%02X%02X%02X%02X", h[0], h[1], h[2], h[3], h[4], h[5]));
        }
    } else {
        esp_tls_error_handle_t eh = nullptr;
        int code = 0, flags = 0;
        if (esp_tls_get_error_handle(tls, &eh) == ESP_OK && eh) esp_tls_get_and_clear_last_error(eh, &code, &flags);
        ck_info_add(gen, host);
        ck_info_add(gen, fmt(" ERR %x FL %x", code, flags));
        if (flags) { v = 3; snprintf(issuer_out, ilen, "UNTRUSTED"); }
        else { v = 2; snprintf(issuer_out, ilen, "NO CONNECT"); }
    }
    esp_tls_conn_destroy(tls);
    return v;
}
static int ck_tls(uint32_t gen) {
    char cfgh[48] = "www.google.com";
    cfg_get("tls_host", cfgh, sizeof cfgh);
    const char* hosts[2] = {cfgh, "www.wikipedia.org"};
    int worst = 1;
    char det[40] = "", iss[32];
    for (auto h : hosts) {
        if (!wf_alive(gen)) return 0;
        int v = ck_tls_host(gen, h, iss, sizeof iss);
        if (v > worst || !det[0]) { snprintf(det, sizeof det, "%s", iss); }
        if (v > worst) worst = v;
    }
    ck_set(gen, R_TLS, worst, wf_clip(det, 18));
    return worst;
}
static uint8_t ck_gw_mac[6];
static int ck_gateway(uint32_t gen) {
    uint32_t ip, gw;
    if (!wf_ipinfo(&ip, &gw, nullptr) || !gw) { ck_set(gen, R_GW, 3, "NO GATEWAY"); return 3; }
    if (!wf_arp_lookup(gw, ck_gw_mac, 400, gen) && !wf_arp_lookup(gw, ck_gw_mac, 800, gen)) { if (!wf_alive(gen)) return 0; ck_set(gen, R_GW, 2, "NO ARP REPLY"); return 2; }
    const char* v = wf_vendor(ck_gw_mac);
    ck_info_add(gen, fmt("GW %s", wf_ip(gw)));
    ck_info_add(gen, wf_mac(ck_gw_mac));
    ck_info_add(gen, fmt(" VENDOR %s", v ? v : "?"));
    if (ck_gw_mac[0] & 2) { ck_set(gen, R_GW, 2, "RANDOM MAC"); return 2; }
    ck_set(gen, R_GW, 1, v ? v : fmt("OUI %02X%02X%02X", ck_gw_mac[0], ck_gw_mac[1], ck_gw_mac[2]));
    return 1;
}
// returns verdict; checks gateway MAC stability and duplicate MACs in the ARP table
static int ck_arp_sample(uint32_t gen, uint32_t gw, int* dup_out) {
    uint8_t mac[6];
    if (!wf_arp_lookup(gw, mac, 600, gen)) return 0;
    if (memcmp(mac, ck_gw_mac, 6)) {
        ck_info_add(gen, "GW MAC CHANGED");
        ck_info_add(gen, wf_mac(mac));
        printf("#EVT wifi.check arp_change %s -> %s\n", wf_mac(ck_gw_mac), wf_mac(mac));
        return 3;
    }
    uint32_t ips[ARP_TABLE_SIZE]; uint8_t macs[ARP_TABLE_SIZE][6];
    int n = wf_arp_table(ips, macs, ARP_TABLE_SIZE);
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (!memcmp(macs[i], macs[j], 6)) { *dup_out = ips[i] == gw ? ips[j] : ips[i]; return 2; }
    return 1;
}
static bool mac_zero(const uint8_t* m) { for (int i = 0; i < 6; i++) if (m[i]) return false; return true; }
// ARP watch: 8 quick samples, then keep watching every 3 s while the screen is open
static void ck_watch(uint32_t gen, uint32_t gw) {
    int verdict = 1, dup = 0;
    uint32_t t0 = now_ms();
    for (int i = 0; wf_alive(gen); i++) {
        int v = ck_arp_sample(gen, gw, &dup);
        if (v > verdict) verdict = v;
        int secs = (int)((now_ms() - t0) / 1000);
        if (verdict == 3) ck_set(gen, R_ARP, 3, "GW MAC CHANGED");
        else if (verdict == 2) ck_set(gen, R_ARP, 2, fmt("DUP MAC %s", wf_ip(dup)));
        else if (i >= 7) ck_set(gen, R_ARP, 1, fmt("STABLE %dS", secs));
        else ck_set(gen, R_ARP, 0, fmt("WATCHING %dS", secs));
        if (!wf_sleep(gen, i >= 7 ? 3000 : 400)) break;
    }
}
static void ck_job(uint32_t gen, void* arg) {
    if (arg) {   // resume the ARP watch only (returning from INFO)
        uint32_t gw = 0;
        if (wf_ipinfo(nullptr, &gw, nullptr) && gw && !mac_zero(ck_gw_mac)) ck_watch(gen, gw);
        return;
    }
    ck_set(gen, R_LINK, 0, "CONNECTING");
    if (!wf_connect(gen, 10000)) {
        ck_set(gen, R_LINK, 3, "NO SAVED NET");
        for (int r = R_PORTAL; r < R_N; r++) ck_set(gen, r, 4, "");
        return;
    }
    wifi_ap_record_t ap = {};
    esp_wifi_sta_get_ap_info(&ap);
    wf_sanitize((char*)ap.ssid, sizeof ap.ssid, (const char*)ap.ssid, strnlen((const char*)ap.ssid, 32));
    uint32_t ip = 0, gw = 0;
    wf_ipinfo(&ip, &gw, nullptr);
    ck_info_add(gen, fmt("SSID %s", wf_clip((const char*)ap.ssid, 32)));
    ck_info_add(gen, fmt("AUTH %s", wf_auth(ap.authmode)));
    ck_info_add(gen, fmt("IP %s", wf_ip(ip)));
    ck_set(gen, R_LINK, ap.authmode == WIFI_AUTH_OPEN ? 2 : 1, fmt("%s %d", wf_clip((const char*)ap.ssid, 10), ap.rssi));
    if (!wf_alive(gen)) return;
    ck_portal(gen);
    if (!wf_alive(gen)) return;
    ck_set(gen, R_DNS, 0, "RESOLVING");
    ck_dns(gen);
    if (!wf_alive(gen)) return;
    ck_nx(gen);
    if (!wf_alive(gen)) return;
    ck_set(gen, R_TLS, 0, "HANDSHAKE");
    ck_tls(gen);
    if (!wf_alive(gen)) return;
    ck_gateway(gen);
    if (mac_zero(ck_gw_mac)) { ck_set(gen, R_ARP, 4, "NO GATEWAY MAC"); return; }
    ck_watch(gen, gw);
}
static void ck_reset() {
    wf_lock();
    for (int r = 0; r < R_N; r++) { ck_rows[r].v = 0; ck_rows[r].det[0] = 0; }
    ck_ninfo = 0; memset(ck_gw_mac, 0, 6);
    ck_dirty = ck_dirty + 1;
    wf_unlock();
}
static void ck_render() {
    if (!ck_body) return;
    lv_obj_clean(ck_body);
    int worst = 1, done = 0;
    wf_lock();
    for (int r = 0; r < R_N; r++) {
        int y = r * 23;
        if (r) ui_hline(ck_body, 0, y, SCR_W, P.rule);
        ui_text(ck_body, 4, y + 2, CK_NAMES[r], S11, P.ink);
        wf_stamp_verdict(ck_body, SCR_W - 4, y + 2, ck_rows[r].v);
        ui_text(ck_body, 4, y + 12, ck_rows[r].det, S11, P.soft);
        if (ck_rows[r].v) done++;
        if (ck_rows[r].v == 3) worst = 3;
        else if (ck_rows[r].v == 2 && worst < 3) worst = 2;
    }
    bool linkfail = ck_rows[R_LINK].v == 3;
    wf_unlock();
    ui_dash(ck_body, 4, 164, SCR_W - 8);
    const char* w; lv_color_t c;
    if (linkfail) { w = "NO LINK"; c = P.soft; }
    else if (done < R_N) { w = "TESTING"; c = P.soft; }
    else if (worst == 3) { w = "RISKY"; c = P.redtext; }
    else if (worst == 2) { w = "CAUTION"; c = P.ink; }
    else { w = "CLEAN"; c = P.green; }
    ui_text(ck_body, 4, 168, w, S22, c);
}
static void ck_start() {
    wf_stop_activity();
    ck_reset();
    wf_run(ck_job, nullptr, "wf_check", 10240);
}
static void ck_dump() {
    wf_lock();
    for (int r = 0; r < R_N; r++) printf("#EVT wifi.check.row %s v=%d %s\n", CK_NAMES[r], ck_rows[r].v, ck_rows[r].det);
    for (int i = 0; i < ck_ninfo; i++) printf("#EVT wifi.check.info %s\n", ck_info[i]);
    wf_unlock();
}
static void ck_enter(lv_obj_t* root) {
    char ssid[8][33];
    int n = wifi_saved(ssid, 8);
    ui_title(root, WF_MOD, "NET CHECK", n ? wf_clip(ssid[0], 5) : "");
    ck_body = ui_body(root);
    ui_keys("RERUN", false, "INFO", false);
    g_wf_dump = ck_dump;
    if (!n) {
        ui_text(ck_body, 4, 8, "NO SAVED NETWORK", S11, P.ink);
        ui_text(ck_body, 4, 24, "SERIAL:", S11, P.soft);
        ui_text(ck_body, 4, 37, "wifi add SSID PASS", S11, P.soft);
        return;
    }
    if (!wf_up()) { ui_text(ck_body, 4, 8, "RADIO FAILED", S11, P.redtext); return; }
    // coming back from INFO with a finished run: keep the results, resume the ARP watch
    bool complete = wifi_connected();
    for (int r = 0; r < R_ARP; r++) if (ck_rows[r].v == 0 || ck_rows[r].v == 4) complete = false;
    if (complete) wf_run(ck_job, (void*)1, "wf_check", 6144);
    else ck_start();
    ck_seen = ck_dirty - 1;
}
static void ck_leave() { wf_leave(); ck_body = nullptr; g_wf_dump = nullptr; }
static void ck_tick(uint32_t) {
    if (ck_dirty != ck_seen) {
        ck_seen = ck_dirty;
        ck_render();
        wifi_ap_record_t ap;
        if (wifi_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ui_title_sub(wf_clip((const char*)ap.ssid, 5));
    }
}

// INFO sub-screen: raw strings gathered by the job
static int ci_top = 0;
static void ci_enter(lv_obj_t* root) {
    ui_title(root, WF_MOD, "CHECK INFO", "");
    lv_obj_t* b = ui_body(root);
    wf_lock();
    int n = ck_ninfo;
    if (ci_top >= n) ci_top = 0;
    for (int i = 0; i < 14 && ci_top + i < n; i++) ui_text(b, 4, 3 + i * 13, ck_info[ci_top + i], S11, ck_info[ci_top + i][0] == ' ' ? P.soft : P.ink);
    wf_unlock();
    if (!n) ui_text(b, 4, 3, "NOTHING YET", S11, P.soft);
    ui_title_sub(n ? fmt("%d/%d", ci_top / 14 + 1, (n + 13) / 14) : "");
    ui_keys("", false, "PAGE", false);
}
static bool ci_key(Key k) {
    if (k == K_B_TAP) { ci_top += 14; if (ci_top >= ck_ninfo) ci_top = 0; ui_clear_app(); ci_enter(ui_app_root()); return true; }
    return false;
}
static const App WF_CHECK_INFO = {"wifi.check.info", "CHECK INFO", WF_MOD, ci_enter, nullptr, ci_key, nullptr, false, 0};

static bool ck_key(Key k) {
    if (k == K_A_TAP && ck_body) { if (wf_up()) ck_start(); return true; }
    if (k == K_B_TAP) { ci_top = 0; wf_push(&WF_CHECK_INFO); return true; }
    return false;
}
const App WF_CHECK = {"wifi.check", "NET CHECK", WF_MOD, ck_enter, ck_leave, ck_key, ck_tick, false, 200};
