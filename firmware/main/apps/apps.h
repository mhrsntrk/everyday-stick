#pragma once
#include <stdint.h>
#define FW_VERSION FW_PROJECT_VER   // firmware/version.txt, via main/CMakeLists.txt
void apps_init();
// Main loop: bring iPhone notifications (BLE) back once no app or job holds the radio for Wi-Fi.
void notify_keepalive(uint32_t now);
void notify_pause(bool on);   // power A/B runs: BLE down without touching the user setting
