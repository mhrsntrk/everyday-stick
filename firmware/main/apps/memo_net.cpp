#include "esp_attr.h"
// MEMO upload: POST each pending take to cfg memo_url (see docs/MEMO_UPLOAD.md).
#include "memo.h"
#include "sys.h"
#include "app.h"
#include "xmod.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

SyncStatus g_sync;
static volatile bool s_queued;

bool memo_url_set() { char u[8]; return cfg_get("memo_url", u, sizeof u) && u[0]; }
bool memo_sync_active() { return s_queued; }

// Uploads may continue while the user is on the launcher, a module menu or a
// MEMO screen. Any other app may own the radio, so stop and leave Wi-Fi alone.
static bool net_allowed() {
    const App* a = nav_current();
    if (!a) return true;
    return !strchr(a->id, '.') || !strncmp(a->id, "memo.", 5);
}

// Returns HTTP status (or negative on transport failure).
static int upload_one(const TakeInfo& ti, const char* url, const char* token, bool as_pcm) {
    FILE* f = fopen(memo_path(ti.num, "wav"), "rb");
    if (!f) return -10;
    uint8_t hdr[160];
    size_t hn = fread(hdr, 1, sizeof hdr, f);
    WavInfo wi;
    if (!memo_wav_parse(hdr, hn, wi)) { fclose(f); return -11; }
    if (wi.format != 0x11) as_pcm = false;
    uint32_t body_len = as_pcm ? 44 + wi.samples * 2 : ti.bytes;

    esp_http_client_config_t c = {};
    c.url = url;
    c.method = HTTP_METHOD_POST;
    c.timeout_ms = 15000;
    c.crt_bundle_attach = esp_crt_bundle_attach;
    c.user_agent = "everyday-stick";
    c.buffer_size = 1024;
    c.buffer_size_tx = 1024;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) { fclose(f); return -12; }
    char auth[300], name[16], ms[16];
    if (token[0]) { snprintf(auth, sizeof auth, "Bearer %s", token); esp_http_client_set_header(h, "Authorization", auth); }
    snprintf(name, sizeof name, "%03d", ti.num);
    snprintf(ms, sizeof ms, "%u", (unsigned)ti.ms);
    esp_http_client_set_header(h, "Content-Type", "audio/wav");
    esp_http_client_set_header(h, "X-Take-Name", name);
    esp_http_client_set_header(h, "X-Take-Duration-Ms", ms);
    esp_http_client_set_header(h, "X-Take-Format", as_pcm ? "pcm16" : "ima-adpcm");
    if (ti.created[0]) esp_http_client_set_header(h, "X-Take-Created", ti.created);
    esp_http_client_set_header(h, "X-Device", "everyday-stick");

    int status = -13;
    if (esp_http_client_open(h, (int)body_len) == ESP_OK) {
        bool ok = true;
        // 4 KB writes (was 512 B): fewer TLS records and fewer socket round trips per take.
        // PSRAM is fine here: mbedTLS copies into its own record buffer.
        EXT_RAM_BSS_ATTR static uint8_t wbuf[4096];
        EXT_RAM_BSS_ATTR static uint8_t blk[MEMO_BLOCK];
        EXT_RAM_BSS_ATTR static int16_t pcm[MEMO_SPB * 2];   // two decoded blocks per write (~4 KB)
        if (!as_pcm) {
            fseek(f, 0, SEEK_SET);
            uint32_t left = body_len;
            while (ok && left) {
                size_t n = fread(wbuf, 1, left < sizeof wbuf ? left : sizeof wbuf, f);
                if (!n) { ok = false; break; }
                ok = esp_http_client_write(h, (const char*)wbuf, (int)n) == (int)n;
                left -= n;
            }
        } else {
            uint8_t ph[44];
            memo_pcm_header(ph, wi.samples, wi.rate);
            ok = esp_http_client_write(h, (const char*)ph, 44) == 44;
            fseek(f, wi.data_off, SEEK_SET);
            uint32_t left = wi.samples;
            int filled = 0;   // samples waiting in pcm[]
            while (ok && left && fread(blk, 1, MEMO_BLOCK, f) == MEMO_BLOCK) {
                adpcm_decode_block(blk, pcm + filled);
                uint32_t n = left < MEMO_SPB ? left : MEMO_SPB;
                filled += (int)n; left -= n;
                if (filled > MEMO_SPB || !left) {   // buffer holds two blocks: flush
                    ok = esp_http_client_write(h, (const char*)pcm, filled * 2) == filled * 2;
                    filled = 0;
                }
            }
            if (ok && filled) ok = esp_http_client_write(h, (const char*)pcm, filled * 2) == filled * 2;
            if (left) ok = false;
        }
        if (ok) {
            esp_http_client_fetch_headers(h);
            status = esp_http_client_get_status_code(h);
        } else status = -14;
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    fclose(f);
    return status;
}

static void sync_job(void*) {
    static char url[200], token[256], fmtv[8];
    g_sync.done = 0; g_sync.total = 0; g_sync.http = 0; g_sync.ok = 0; g_sync.fail = 0;
    if (!cfg_get("memo_url", url, sizeof url) || !url[0]) {
        g_sync.st = SY_NOURL; s_queued = false;
        printf("#EVT memo sync nourl\n");
        return;
    }
    if (!cfg_get("memo_token", token, sizeof token)) token[0] = 0;
    if (!cfg_get("memo_fmt", fmtv, sizeof fmtv)) fmtv[0] = 0;
    bool as_pcm = !strcmp(fmtv, "pcm");
    bool keep = cfg_num("memo_keep", 1) != 0;

    EXT_RAM_BSS_ATTR static TakeInfo takes[64];
    int n = memo_list(takes, 64), pending = 0;
    for (int i = 0; i < n; i++) if (!takes[i].uploaded) takes[pending++] = takes[i];
    g_sync.total = pending;
    if (!pending) { g_sync.st = SY_DONE; s_queued = false; printf("#EVT memo sync done ok=0 fail=0\n"); return; }
    // Another app may be using BLE; wifi_connect_known would tear it down.
    if (!net_allowed() || g_radio == R_BLE) { g_sync.st = SY_IDLE; s_queued = false; return; }

    g_sync.st = SY_CONNECT;
    bool had_wifi = wifi_connected();
    if (!wifi_connect_known(8000)) {
        g_sync.st = SY_NOWIFI; s_queued = false;
        if (net_allowed() && !had_wifi) wifi_down();
        printf("#EVT memo sync nowifi\n");
        return;
    }
    g_sync.st = SY_SEND;
    for (int i = 0; i < pending; i++) {
        if (!net_allowed() || !wifi_connected()) break;
        int st = upload_one(takes[i], url, token, as_pcm);
        g_sync.http = st;
        printf("#EVT memo upload %03d http=%d\n", takes[i].num, st);
        if (st >= 200 && st < 300) {
            g_sync.ok = g_sync.ok + 1;
            if (keep) memo_mark_uploaded(takes[i].num); else memo_delete(takes[i].num);
        } else {
            g_sync.fail = g_sync.fail + 1;
            if (st == 401 || st == 403 || st == 404 || st < 0) break;   // same answer for the rest
        }
        g_sync.done = i + 1;
    }
    g_sync.st = (g_sync.fail || g_sync.done < pending) ? SY_FAIL : SY_DONE;
    if (net_allowed() && !had_wifi) wifi_down();
    printf("#EVT memo sync done ok=%d fail=%d\n", g_sync.ok, g_sync.fail);
    s_queued = false;
}

void memo_sync_submit() {
    if (s_queued) return;
    s_queued = true;
    if (!netjob_submit(sync_job, nullptr)) s_queued = false;
}
