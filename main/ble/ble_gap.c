#include <string.h>
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_store.h"
#include "services/gap/ble_svc_gap.h"
#include "ble_uuids.h"
#include "ble_subsys.h"

static const char *TAG = "ble_gap";
static uint8_t s_own_addr_type;

static int gap_event_cb(struct ble_gap_event *event, void *arg);

void ble_gap_register(void)
{
    /* No-op at register time; everything happens on host sync. */
}

void ble_gap_start_advertising(void)
{
    if (ble_gap_adv_active()) {
        return;
    }

    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto: %d", rc);
        return;
    }

    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    const char *name = ble_svc_gap_device_name();
    fields.name = (uint8_t *)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields: %d", rc);
        return;
    }

    /* Scan response carries the 128-bit service UUID (too big for primary adv). */
    struct ble_hs_adv_fields rsp = {0};
    rsp.uuids128 = (ble_uuid128_t *)&LILYCLAW_SVC_UUID;
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_rsp_set_fields: %d", rc);
        return;
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN; /* 30 ms */
    params.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX; /* 60 ms */

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &params, gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_start: %d", rc);
        return;
    }
    ESP_LOGI(TAG, "advertising started");
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "connect: status=%d conn_handle=%d",
                 event->connect.status, event->connect.conn_handle);
        if (event->connect.status == 0 && ble_subsys_heap_low()) {
            ESP_LOGW(TAG, "rejecting connect due to heap-low");
            ble_gap_terminate(event->connect.conn_handle,
                              BLE_ERR_REM_USER_CONN_TERM);
            /* Don't restart adv here — we're already advertising, and a
             * disconnect from this rejected conn will trigger adv restart
             * via the DISCONNECT branch. */
            return 0;
        }
        if (event->connect.status != 0) {
            ble_gap_start_advertising();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT: {
        ESP_LOGI(TAG, "disconnect: reason=%d", event->disconnect.reason);
        extern void ble_gatts_status_set_sub(uint16_t, bool);
        ble_gatts_status_set_sub(event->disconnect.conn.conn_handle, false);
        ble_gap_start_advertising();
        return 0;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI(TAG, "adv complete; restarting");
        ble_gap_start_advertising();
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE: {
        extern uint16_t ble_gatts_status_handle(void);
        extern void ble_gatts_status_set_sub(uint16_t, bool);
        ESP_LOGI(TAG, "subscribe: conn=%u attr=%u cur_notify=%d",
                 event->subscribe.conn_handle,
                 event->subscribe.attr_handle,
                 event->subscribe.cur_notify);
        if (event->subscribe.attr_handle == ble_gatts_status_handle()) {
            ble_gatts_status_set_sub(event->subscribe.conn_handle,
                                      event->subscribe.cur_notify);
        }
        return 0;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        extern int ble_security_on_passkey_action(struct ble_gap_event *);
        return ble_security_on_passkey_action(event);
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "encryption %s status=%d conn=%u",
                 event->enc_change.status == 0 ? "ON" : "FAIL",
                 event->enc_change.status,
                 event->enc_change.conn_handle);
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* Bonded peer is requesting re-pairing — delete the old bond and
         * accept the fresh pairing. */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        return 0;
    }
}
