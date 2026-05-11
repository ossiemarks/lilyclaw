#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "host/ble_hs.h"
#include "host/ble_gatt.h"
#include "cJSON.h"
#include "ble_uuids.h"
#include "ble_subsys.h"

static const char *TAG = "ble_gatts";

static int status_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg);

static uint16_t s_status_chr_handle = 0;

#define MAX_STATUS_SUBSCRIBERS 4
static uint16_t s_status_subs[MAX_STATUS_SUBSCRIBERS];

/* The LilyClaw service - only Status here; CLI and Agent added in
 * Tasks 10 and 11. */
static const struct ble_gatt_chr_def s_lilyclaw_chars[] = {
    {
        .uuid       = &LILYCLAW_STATUS_CHR_UUID.u,
        .access_cb  = status_access_cb,
        .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_status_chr_handle,
    },
    { 0 } /* terminator */
};

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = &LILYCLAW_SVC_UUID.u,
        .characteristics = s_lilyclaw_chars,
    },
    { 0 }
};

static int build_status_json(char *out, size_t out_sz)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;

    const esp_app_desc_t *desc = esp_app_get_description();
    cJSON_AddStringToObject(root, "fw", desc ? desc->version : "?");

    wifi_ap_record_t ap;
    bool wifi_up = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
    cJSON_AddStringToObject(root, "wifi", wifi_up ? "connected" : "disconnected");

    if (wifi_up) {
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip;
        if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK) {
            char ip_str[16];
            snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ip.ip));
            cJSON_AddStringToObject(root, "ip", ip_str);
        }
    }

    cJSON_AddNumberToObject(root, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddStringToObject(root, "agent", "idle");

    char *rendered = cJSON_PrintUnformatted(root);
    int len = -1;
    if (rendered) {
        len = snprintf(out, out_sz, "%s", rendered);
        free(rendered);
    }
    cJSON_Delete(root);
    return len;
}

static int status_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    char buf[256];
    int len = build_status_json(buf, sizeof(buf));
    if (len <= 0) return BLE_ATT_ERR_UNLIKELY;
    if (os_mbuf_append(ctxt->om, buf, len) != 0) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

void ble_gatts_register(void)
{
    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg: %d", rc);
        return;
    }
    rc = ble_gatts_add_svcs(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs: %d", rc);
        return;
    }
    ESP_LOGI(TAG, "LilyClaw service registered (Status only)");
}

/* Used by ble_gap.c for CCCD subscription routing (added in Task 8). */
uint16_t ble_gatts_status_handle(void)
{
    return s_status_chr_handle;
}

void ble_gatts_status_set_sub(uint16_t conn_handle, bool subscribed)
{
    /* Remove existing entry if unsubscribing or to dedupe. */
    for (int i = 0; i < MAX_STATUS_SUBSCRIBERS; i++) {
        if (s_status_subs[i] == conn_handle) {
            s_status_subs[i] = 0;
        }
    }
    if (subscribed) {
        for (int i = 0; i < MAX_STATUS_SUBSCRIBERS; i++) {
            if (s_status_subs[i] == 0) { s_status_subs[i] = conn_handle; return; }
        }
        ESP_LOGW(TAG, "status subscriber table full");
    }
}

void ble_status_notify(const char *event)
{
    if (s_status_chr_handle == 0) return;
    char buf[256];
    int len = build_status_json(buf, sizeof(buf));
    if (len <= 0) return;
    int sent = 0;
    for (int i = 0; i < MAX_STATUS_SUBSCRIBERS; i++) {
        uint16_t h = s_status_subs[i];
        if (h == 0) continue;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(buf, len);
        if (!om) continue;
        int rc = ble_gatts_notify_custom(h, s_status_chr_handle, om);
        if (rc == 0) sent++;
        else ESP_LOGW(TAG, "notify handle=%u rc=%d", h, rc);
    }
    if (sent > 0) ESP_LOGI(TAG, "status notify (%s) → %d subscriber(s)", event ? event : "?", sent);
}
