// Helpers shared by the MEMO, GLANCE and GROVE modules (not core).
#pragma once
#include <stdint.h>
#include <stddef.h>

// One network worker (started on demand, exits after 30 s idle). Jobs run one at a time, in order, so
// wifi_connect_known() (blocking, static scan buffer) never runs concurrently
// from these modules. Never call wifi_connect_known from enter/key/tick.
typedef void (*netjob_fn)(void* arg);
bool netjob_submit(netjob_fn fn, void* arg);   // false if the queue is full
bool netjob_busy();                            // a job is queued or running

// Read a numeric setting stored either as an int (cfg seti) or a string (cfg set).
int cfg_num(const char* key, int def);

// Simple HTTP(S) helper used by jobs. Body may be null. Response (if out != null)
// is NUL-terminated and truncated to cap-1 bytes. Returns HTTP status, or a
// negative esp_err_t-ish value on transport failure.
int http_req(const char* method, const char* url, const char* auth_bearer, const char* ctype,
             const char* body, char* out, size_t cap, size_t* out_len = nullptr, int timeout_ms = 10000);

// True when the app on screen is the launcher, a module menu, or an app whose id
// starts with `prefix` (e.g. "glance."): then a background job may turn Wi-Fi off.
bool radio_owner_ok(const char* prefix);
