#pragma once
#include "esp_err.h"

/* Start the defensive Wi-Fi monitor. Call once from app_main after Wi-Fi
 * is connected. Runs continuously in the background, alerts via Telegram
 * on deauth attacks or rogue-AP detections.
 *
 * Read-only — never transmits 802.11 attack frames. */
esp_err_t wifi_audit_start(void);
esp_err_t wifi_audit_stop(void);
