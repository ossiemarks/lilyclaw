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

esp_err_t ble_central_connect(const uint8_t addr[6], uint8_t addr_type,
                               int *out_session_id);
esp_err_t ble_central_disconnect(int session_id);

typedef struct {
    char uuid[37];          /* canonical lowercase UUID string */
    uint16_t handle;
    uint16_t end_handle;
} ble_svc_descr_t;

typedef struct {
    char uuid[37];
    uint16_t val_handle;
    uint8_t  properties;    /* BLE_GATT_CHR_PROP_* bits */
} ble_chr_descr_t;

esp_err_t ble_central_list_services(int session_id,
                                     ble_svc_descr_t *out, int max, int *n);
esp_err_t ble_central_list_chars(int session_id,
                                  const char *svc_uuid,
                                  ble_chr_descr_t *out, int max, int *n);
esp_err_t ble_central_read(int session_id, const char *chr_uuid,
                            uint8_t *out, size_t out_sz, size_t *out_len);
esp_err_t ble_central_write(int session_id, const char *chr_uuid,
                             const uint8_t *data, size_t len);

/* Subscribe to notify on `chr_uuid`. Buffered notifs are read out via
 * ble_central_drain_notifs which returns a JSON-encoded string. */
esp_err_t ble_central_subscribe(int session_id, const char *chr_uuid);
esp_err_t ble_central_drain_notifs(int session_id,
                                    char *out_json, size_t out_sz);

/* ── Bond management ────────────────────────────────────────── */

typedef struct {
    char    addr_str[18];   /* "AA:BB:CC:DD:EE:FF" */
    uint8_t addr[6];        /* big-endian display order */
    uint8_t addr_type;
} ble_bond_info_t;

/* List currently-bonded peers. Caller passes a buffer of size `max`.
 * On return *n holds the number written (0..max). */
esp_err_t ble_security_list_bonds(ble_bond_info_t *out, int max, int *n);

/* Delete the bond for addr_str ("AA:BB:CC:DD:EE:FF"). Tries both
 * public and random address types. Returns ESP_ERR_NOT_FOUND if neither
 * matched. */
esp_err_t ble_security_delete_bond(const char *addr_str);

/* True while internal heap is under the safety threshold (~30 KB).
 * BLE rejects new incoming connections in this state. */
bool ble_subsys_heap_low(void);

#ifdef __cplusplus
}
#endif
