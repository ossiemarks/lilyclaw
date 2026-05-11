#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise the BLE subsystem. Call once from app_main, after telegram_init()
 * (so SMP passkey display can use the Telegram client) and before tool
 * registration (so ble_tools_register can add ble_* tools to the registry).
 *
 * Returns ESP_OK on success. On failure no BLE state is left dangling and
 * Wi-Fi/Telegram are unaffected. */
esp_err_t ble_subsys_init(void);

/* Stop the BLE subsystem (deinit NimBLE host, disable controller, free heap).
 * Safe to call before OTA. Wi-Fi unaffected. */
esp_err_t ble_subsys_stop(void);

/* True after ble_subsys_init has completed successfully and the NimBLE host
 * has signalled sync. */
bool ble_subsys_is_ready(void);

#ifdef __cplusplus
}
#endif
