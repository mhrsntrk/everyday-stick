// Network job worker + small HTTP helper shared by MEMO and GLANCE.
#include "xmod.h"
#include "sys.h"
#include "app.h"
#include <string.h>
#include <atomic>
#include <stdlib.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

struct Job { netjob_fn fn; void* arg; };
static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;          // guards s_alive against the worker's idle exit
static volatile bool s_alive;            // a worker task exists (or is being created)
static std::atomic<int> s_pending{0};
#define XNET_IDLE_MS 30000

// The worker holds a 10 KB internal-RAM stack (TLS needs it), so it exits after 30 s with an
// empty queue and netjob_submit() starts a new one on demand.
static void worker(void*) {
    Job j;
    for (;;) {
        if (xQueueReceive(s_q, &j, pdMS_TO_TICKS(XNET_IDLE_MS)) == pdTRUE) {
            j.fn(j.arg);
            s_pending--;
            continue;
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        bool idle = uxQueueMessagesWaiting(s_q) == 0;
        if (idle) s_alive = false;   // a submit after this point creates a fresh worker
        xSemaphoreGive(s_mx);
        if (idle) break;
    }
    vTaskDelete(nullptr);
}

bool netjob_submit(netjob_fn fn, void* arg) {
    if (!s_q) s_q = xQueueCreate(8, sizeof(Job));
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    if (!s_q || !s_mx) return false;
    Job j{fn, arg};
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_pending++;
    bool ok = xQueueSend(s_q, &j, 0) == pdTRUE;
    if (ok && !s_alive) {
        // TLS handshakes need a deep stack; keep it in internal RAM.
        s_alive = xTaskCreatePinnedToCore(worker, "xnet", 10240, nullptr, 4, nullptr, 0) == pdPASS;
        if (!s_alive) { Job drop; xQueueReceive(s_q, &drop, 0); ok = false; }   // undo (queue held only this job)
    }
    if (!ok) s_pending--;
    xSemaphoreGive(s_mx);
    return ok;
}
bool netjob_busy() { return s_pending > 0; }

int cfg_num(const char* key, int def) {
    char b[24];
    if (cfg_get(key, b, sizeof b)) {
        char* end = nullptr;
        long v = strtol(b, &end, 10);
        if (end != b) return (int)v;
    }
    return cfg_get_int(key, def);
}

int http_req(const char* method, const char* url, const char* bearer, const char* ctype,
             const char* body, char* out, size_t cap, size_t* out_len, int timeout_ms) {
    esp_http_client_config_t c = {};
    c.url = url;
    c.timeout_ms = timeout_ms;
    c.crt_bundle_attach = esp_crt_bundle_attach;
    c.user_agent = "everyday-stick";
    c.buffer_size = 2048;
    c.buffer_size_tx = 1024;
    esp_http_client_method_t m = HTTP_METHOD_GET;
    if (!strcmp(method, "POST")) m = HTTP_METHOD_POST;
    c.method = m;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    char auth[300];
    if (bearer && *bearer) { snprintf(auth, sizeof auth, "Bearer %s", bearer); esp_http_client_set_header(h, "Authorization", auth); }
    if (ctype) esp_http_client_set_header(h, "Content-Type", ctype);
    int blen = body ? (int)strlen(body) : 0;
    int status = -2;
    if (esp_http_client_open(h, blen) == ESP_OK) {
        if (blen) esp_http_client_write(h, body, blen);
        esp_http_client_fetch_headers(h);
        status = esp_http_client_get_status_code(h);
        size_t n = 0;
        if (out && cap) {
            for (;;) {
                if (n >= cap - 1) break;
                int r = esp_http_client_read(h, out + n, cap - 1 - n);
                if (r <= 0) break;
                n += r;
            }
            out[n] = 0;
        }
        if (out_len) *out_len = n;
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return status;
}

bool radio_owner_ok(const char* prefix) {
    const App* a = nav_current();
    if (!a) return true;
    return !strchr(a->id, '.') || !strncmp(a->id, prefix, strlen(prefix));
}
