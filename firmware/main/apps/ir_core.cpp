#include "esp_attr.h"
// IR hardware layer: RMT TX (G46, carrier per protocol) and RX (G42, glitch filter, 30 ms idle),
// background receive task, newest-capture store and #EVT output for the CLI.
#include "ir_core.h"
#include "app.h"
#include "sys.h"
#include <M5Unified.h>
#include <stdio.h>
#include <string.h>
#include <new>
#include "driver/rmt_tx.h"
#include "driver/rmt_rx.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char* TAG = "ir";
volatile bool g_ir_capture = false;

#define IR_TX_GPIO GPIO_NUM_46
#define IR_RX_GPIO GPIO_NUM_42
#define IR_RES_HZ 1000000          // 1 tick = 1 us

// ---------------- TX ----------------
static rmt_channel_handle_t s_tx;
static rmt_encoder_handle_t s_copy;
static int s_tx_holds;
static uint16_t s_tx_khz;
static rmt_symbol_word_t s_sym[IR_MAX_DUR / 2 + 64];   // must outlive the transmission

static bool tx_open() {
    if (s_tx) return true;
    rmt_tx_channel_config_t cfg = {};
    cfg.gpio_num = IR_TX_GPIO;
    cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    cfg.resolution_hz = IR_RES_HZ;
    cfg.mem_block_symbols = 48;
    cfg.trans_queue_depth = 2;
    if (rmt_new_tx_channel(&cfg, &s_tx) != ESP_OK) { ESP_LOGE(TAG, "tx channel"); s_tx = nullptr; return false; }
    rmt_copy_encoder_config_t ec = {};
    if (rmt_new_copy_encoder(&ec, &s_copy) != ESP_OK) { rmt_del_channel(s_tx); s_tx = nullptr; return false; }
    s_tx_khz = 0;
    rmt_enable(s_tx);
    return true;
}
static void tx_close() {
    if (!s_tx) return;
    rmt_tx_wait_all_done(s_tx, 1000);
    rmt_disable(s_tx);
    rmt_del_channel(s_tx);
    if (s_copy) rmt_del_encoder(s_copy);
    s_tx = nullptr; s_copy = nullptr;
}
void ir_tx_hold(bool hold) {
    if (hold) { s_tx_holds++; tx_open(); return; }
    if (s_tx_holds > 0) s_tx_holds--;
    if (!s_tx_holds) tx_close();
}
void ir_tx_flush() { if (s_tx) rmt_tx_wait_all_done(s_tx, 1000); }

bool ir_send_frame(const IrFrame& f) {
    if (!f.n) return false;
    bool temp = !s_tx;
    if (!tx_open()) return false;
    rmt_tx_wait_all_done(s_tx, 1000);   // s_sym is still being read until the previous frame ends
    uint16_t khz = f.khz ? f.khz : 38;
    if (khz != s_tx_khz) {
        rmt_carrier_config_t cc = {};
        cc.frequency_hz = khz * 1000;
        cc.duty_cycle = 0.33f;
        esp_err_t ce = rmt_apply_carrier(s_tx, &cc);
        if (ce != ESP_OK) { ESP_LOGE(TAG, "carrier %u kHz: %s", khz, esp_err_to_name(ce)); if (temp) tx_close(); return false; }
        s_tx_khz = khz;
    }
    // durations -> symbol halves (split > 32767 us), pack two halves per symbol
    int ns = 0, half = 0;
    auto put = [&](int level, uint32_t dur) {
        if (ns >= (int)(sizeof s_sym / sizeof s_sym[0])) return;
        if (!half) { s_sym[ns].level0 = level; s_sym[ns].duration0 = dur; half = 1; }
        else { s_sym[ns].level1 = level; s_sym[ns].duration1 = dur; half = 0; ns++; }
    };
    for (int i = 0; i < f.n; i++) {
        int level = f.d[i] > 0;
        uint32_t dur = (uint32_t)(f.d[i] > 0 ? f.d[i] : -f.d[i]);
        while (dur > 32767) { put(level, 32767); dur -= 32767; }
        if (dur) put(level, dur);
    }
    put(0, 200);                // trailing space closes the last mark
    if (half) put(0, 1);
    rmt_transmit_config_t tc = {};
    tc.loop_count = 0;
    esp_err_t e = rmt_transmit(s_tx, s_copy, s_sym, ns * sizeof(rmt_symbol_word_t), &tc);
    if (temp) tx_close();       // CLI send with no app holding the channel: wait + release
    return e == ESP_OK;
}
bool ir_send_code(const IrCode& c) {
    static IrFrame f;
    if (!ir_encode(c, f)) return false;
    return ir_send_frame(f);
}

// ---------------- RX ----------------
#define RX_SYMS 512
struct RxEvt { uint8_t buf; uint16_t n; };
static rmt_channel_handle_t s_rx;
static QueueHandle_t s_rxq;
static TaskHandle_t s_rx_task;
static SemaphoreHandle_t s_rx_done, s_cap_mx;
static volatile bool s_rx_stop;
static int s_rx_owners;
// Ping-pong receive buffers (4 KB): internal RAM, because the RMT interrupt re-arms and fills them.
// Allocated in ir_rx_start and freed in ir_rx_stop, so they cost nothing while IR receive is off.
// The pointer itself is read in the ISR, so it lives in DRAM too (not the PSRAM .bss mapping).
#define RX_BUF_BYTES (sizeof(rmt_symbol_word_t) * RX_SYMS)
static DRAM_ATTR rmt_symbol_word_t (*s_rxbuf)[RX_SYMS] = nullptr;
static volatile uint8_t s_rx_cur;
static rmt_receive_config_t s_rcfg;
static IrCapture* s_cap;
static volatile uint32_t s_cli_until;
static volatile bool s_cli_raw;

IrCapture* ir_capture_alloc() {
    void* p = heap_caps_malloc(sizeof(IrCapture), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = malloc(sizeof(IrCapture));
    return p ? new (p) IrCapture() : nullptr;
}

static bool rx_done_cb(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t* ed, void*) {
    BaseType_t woke = pdFALSE;
    RxEvt ev{s_rx_cur, (uint16_t)ed->num_symbols};
    xQueueSendFromISR(s_rxq, &ev, &woke);
    if (!s_rx_stop) {
        s_rx_cur ^= 1;
        rmt_receive(ch, s_rxbuf[s_rx_cur], RX_BUF_BYTES, &s_rcfg);   // ISR-safe re-arm
    }
    return woke == pdTRUE;
}

const char* ir_dec_text(const IrDecoded& d, int n) {
    static char b[160];
    if (d.nec_repeat) { snprintf(b, sizeof b, "NEC_REPEAT rep=%u", d.repeats); return b; }
    if (d.proto == IRP_RAW) { snprintf(b, sizeof b, "RAW n=%d", n); return b; }
    if (d.proto == IRP_PDIST) {
        int k = snprintf(b, sizeof b, "PDIST bits=%u rep=%u bytes=", d.bits, d.repeats);
        for (int i = 0; i < d.nbytes && k < (int)sizeof b - 3; i++) k += snprintf(b + k, sizeof b - k, "%02X", d.bytes[i]);
        return b;
    }
    snprintf(b, sizeof b, "%s addr=0x%lX cmd=0x%lX bits=%u rep=%u", ir_proto_name(d.proto),
             (unsigned long)d.addr, (unsigned long)d.cmd, d.bits, d.repeats);
    return b;
}

static void cli_expire(void*) { ir_rx_stop(IR_OWN_CLI); printf("#EVT IR RX_DONE\n"); }

static void rx_task(void*) {
    static int32_t d[IR_MAX_DUR];
    RxEvt ev;
    while (!s_rx_stop) {
        if (s_cli_until && (int32_t)(now_ms() - s_cli_until) >= 0) { s_cli_until = 0; ui_post(cli_expire, nullptr); }
        if (xQueueReceive(s_rxq, &ev, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        const rmt_symbol_word_t* sy = s_rxbuf[ev.buf];
        if (ev.n < 2) continue;
        // receiver idles high: the first level seen is the mark level
        int mark = sy[0].level0;
        int n = 0;
        for (int i = 0; i < ev.n && n < IR_MAX_DUR - 1; i++) {
            if (!sy[i].duration0) break;
            d[n++] = sy[i].level0 == mark ? (int32_t)sy[i].duration0 : -(int32_t)sy[i].duration0;
            if (!sy[i].duration1) break;
            d[n++] = sy[i].level1 == mark ? (int32_t)sy[i].duration1 : -(int32_t)sy[i].duration1;
        }
        n = ir_clean(d, n, 150);
        // plausibility: at least 3 marks, a leading mark of >= 300 us, > 2 ms in total
        int32_t tot = 0; int marks = 0;
        for (int i = 0; i < n; i++) { tot += d[i] > 0 ? d[i] : -d[i]; if (d[i] > 0) marks++; }
        if (marks < 3 || d[0] < 300 || tot < 2000) {
            // a lone NEC repeat frame (2 marks) is still worth reporting
            if (!(n >= 3 && d[0] > 7000)) continue;
        }
        IrDecoded dec;
        bool ok = ir_decode(d, n, dec);
        xSemaphoreTake(s_cap_mx, portMAX_DELAY);
        s_cap->n = (uint16_t)n;
        memcpy(s_cap->d, d, n * sizeof(int32_t));
        s_cap->dec = dec;
        s_cap->ok = ok;
        s_cap->t_ms = now_ms();
        s_cap->seq++;
        xSemaphoreGive(s_cap_mx);
        if (s_cli_until) {
            printf("#EVT IR %s\n", ir_dec_text(dec, n));
            if (s_cli_raw) {
                printf("#EVT IRRAW ");
                for (int i = 0; i < n; i++) printf(i ? ",%ld" : "%ld", (long)d[i]);
                printf("\n");
            }
        }
    }
    s_rx_task = nullptr;          // before the give: ir_rx_stop frees the buffers once it sees null
    xSemaphoreGive(s_rx_done);
    vTaskDelete(nullptr);
}

bool ir_rx_active() { return s_rx != nullptr; }

bool ir_rx_start(int owner) {
    s_rx_owners |= owner;
    if (s_rx) return true;
    if (!s_cap_mx) s_cap_mx = xSemaphoreCreateMutex();
    if (!s_rx_done) s_rx_done = xSemaphoreCreateBinary();
    if (!s_rxq) s_rxq = xQueueCreate(4, sizeof(RxEvt));
    if (!s_cap) s_cap = ir_capture_alloc();
    if (!s_cap || !s_cap_mx || !s_rx_done || !s_rxq) { s_rx_owners &= ~owner; return false; }
    if (!s_rxbuf) {   // may survive from a stop whose task did not exit in time
        s_rxbuf = (rmt_symbol_word_t(*)[RX_SYMS])heap_caps_malloc(2 * RX_BUF_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_rxbuf) { ESP_LOGE(TAG, "rx buffer"); s_rx_owners &= ~owner; return false; }
    }
    M5.Speaker.end();           // StickS3: IR receive needs the speaker amp off
    rmt_rx_channel_config_t cfg = {};
    cfg.gpio_num = IR_RX_GPIO;
    cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    cfg.resolution_hz = IR_RES_HZ;
    cfg.mem_block_symbols = 48;  // ping-pong into the 512-symbol user buffer
    if (rmt_new_rx_channel(&cfg, &s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "rx channel"); s_rx = nullptr; s_rx_owners &= ~owner;
        if (!s_rx_task) { heap_caps_free(s_rxbuf); s_rxbuf = nullptr; }
        return false;
    }
    rmt_rx_event_callbacks_t cbs = {};
    cbs.on_recv_done = rx_done_cb;
    rmt_rx_register_event_callbacks(s_rx, &cbs, nullptr);
    rmt_enable(s_rx);
    memset(&s_rcfg, 0, sizeof s_rcfg);
    s_rcfg.signal_range_min_ns = 2000;          // hardware glitch filter
    s_rcfg.signal_range_max_ns = 30000000;      // 30 ms idle ends a frame (AC section gaps fit inside)
    xQueueReset(s_rxq);
    xSemaphoreTake(s_rx_done, 0);   // drop a stale give from an earlier stop
    s_rx_stop = false;
    s_rx_cur = 0;
    g_ir_capture = true;
    if (rmt_receive(s_rx, s_rxbuf[0], RX_BUF_BYTES, &s_rcfg) != ESP_OK) {
        ESP_LOGE(TAG, "rmt_receive");
    }
    xTaskCreate(rx_task, "ir_rx", 6144, nullptr, 5, &s_rx_task);
    return true;
}

void ir_rx_stop(int owner) {
    s_rx_owners &= ~owner;
    if (owner & IR_OWN_CLI) s_cli_until = 0;
    if (s_rx_owners || !s_rx) return;
    s_rx_stop = true;
    if (s_rx_task) xSemaphoreTake(s_rx_done, pdMS_TO_TICKS(300));
    rmt_disable(s_rx);
    rmt_del_channel(s_rx);
    s_rx = nullptr;
    g_ir_capture = false;
    // The channel is gone (no more ISR writes); free once the task has stopped reading too.
    if (!s_rx_task && s_rxbuf) { heap_caps_free(s_rxbuf); s_rxbuf = nullptr; }
}

void ir_rx_cli_for(uint32_t ms, bool raw) {
    s_cli_raw = raw;
    if (!ir_rx_start(IR_OWN_CLI)) { printf("ERR rx start\n"); return; }
    uint32_t until = now_ms() + ms;
    s_cli_until = until ? until : 1;
}

uint32_t ir_rx_seq() { return s_cap ? s_cap->seq : 0; }
bool ir_rx_copy(IrCapture& out) {
    if (!s_cap || !s_cap->seq || !s_cap_mx) return false;
    xSemaphoreTake(s_cap_mx, portMAX_DELAY);
    out.seq = s_cap->seq; out.t_ms = s_cap->t_ms; out.n = s_cap->n; out.ok = s_cap->ok; out.dec = s_cap->dec;
    memcpy(out.d, s_cap->d, s_cap->n * sizeof(int32_t));
    xSemaphoreGive(s_cap_mx);
    return true;
}
