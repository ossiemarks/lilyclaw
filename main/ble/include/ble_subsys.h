#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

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

/* Tell BLE clients that device status has changed. Safe to call from any task.
 * No-op if no subscribers. The `event` string is informational (logged) and
 * doesn't appear in the JSON payload — the JSON is rebuilt fresh each call. */
void ble_status_notify(const char *event);

/* Stream a UTF-8 text chunk over the Agent characteristic to the given
 * connection. The function splits the chunk into MTU-sized notifies if needed.
 * Safe no-op if the Agent characteristic isn't registered yet. */
void ble_agent_stream(uint16_t conn_handle, const char *chunk);

/* Send the 0x04 end-of-transmission marker over the Agent characteristic. */
void ble_agent_stream_end(uint16_t conn_handle);

#define BLE_CENTRAL_MAX_SCAN_RESULTS 32
#define BLE_CENTRAL_MAX_SESSIONS     3

typedef struct {
    uint8_t addr[6];        /* little-endian (NimBLE-native order) */
    uint8_t addr_type;
    int8_t  rssi;
    char    name[31];       /* empty if not advertised */
    bool    connectable;
    /* services advertised in scan response (canonical lower-case UUID strs) */
    char    svc_uuids[4][37];
    int     n_svc_uuids;
} ble_scan_result_t;

/* Run an active scan for up to timeout_ms. Optionally filter results by
 * substring match on the advertised name. Caller provides the result array.
 * Returns ESP_OK on success (even if no devices were found). */
esp_err_t ble_central_scan(uint32_t timeout_ms,
                            const char *name_filter,
                            ble_scan_result_t *out,
                            int max,
                            int *n_results);

/* Stub bodies in this task — real implementations land in Task 13. */
esp_err_t ble_central_connect(const uint8_t addr[6], uint8_t addr_type,
                               int *out_session_id);
esp_err_t ble_central_disconnect(int session_id);

#ifdef __cplusplus
}
#endif
