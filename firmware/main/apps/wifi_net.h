// Module 03 WIFI: network helpers for connected apps (NET CHECK, LAN SCAN, NET TOOLS). Call from jobs only.
#pragma once
#include <stdint.h>

// HTTP(S) GET (cert bundle, no redirects). Returns body bytes read (0..len-1, NUL terminated) or -1.
int wf_http_get(const char* url, const char* accept, char* buf, int len, int* status, int timeout_ms);
int wf_resolve(const char* name, uint32_t* out, int max);          // system DNS, IPv4 (network order)
const char* wf_ip(uint32_t a);                                     // network-order IPv4 to text
bool wf_ipinfo(uint32_t* ip, uint32_t* gw, uint32_t* mask);
void wf_arp_request(const uint32_t* ips, int n);                   // up to 8 per call
int wf_arp_table(uint32_t* ips, uint8_t (*macs)[6], int max);      // stable lwIP ARP entries (table holds 10)
// Waits wait_ms for the reply in generation-checked slices; returns false early if gen goes stale.
bool wf_arp_lookup(uint32_t ip, uint8_t* mac, int wait_ms, uint32_t gen);
