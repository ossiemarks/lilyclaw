#include <string.h>
#include <stdio.h>
#include <stdlib.h>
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
#include "cli/serial_cli.h"
#include "bus/message_bus.h"

static const char *TAG = "ble_gatts";

static int status_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg);
static int cli_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg);
static int agent_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg);

static uint16_t s_status_chr_handle = 0;
static uint16_t s_cli_chr_handle    = 0;
static uint16_t s_agent_chr_handle  = 0;

#define MAX_STATUS_SUBSCRIBERS 4
static uint16_t s_status_subs[MAX_STATUS_SUBSCRIBERS];

/* The LilyClaw service - Status (read-open) + CLI (bonded write/notify) +
 * Agent (bonded write/notify, Task 11). */
static const struct ble_gatt_chr_def s_lilyclaw_chars[] = {
    {
        .uuid       = &LILYCLAW_STATUS_CHR_UUID.u,
        .access_cb  = status_access_cb,
        .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_status_chr_handle,
    },
    {
        .uuid         = &LILYCLAW_CLI_CHR_UUID.u,
        .access_cb    = cli_access_cb,
        .flags        = BLE_GATT_CHR_F_WRITE_AUTHEN | BLE_GATT_CHR_F_WRITE_ENC
                      | BLE_GATT_CHR_F_NOTIFY,
        .val_handle   = &s_cli_chr_handle,
        .min_key_size = 16,
    },
    {
        .uuid         = &LILYCLAW_AGENT_CHR_UUID.u,
        .access_cb    = agent_access_cb,
        .flags        = BLE_GATT_CHR_F_WRITE_AUTHEN | BLE_GATT_CHR_F_WRITE_ENC
                      | BLE_GATT_CHR_F_NOTIFY,
        .val_handle   = &s_agent_chr_handle,
        .min_key_size = 16,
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

static int cli_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* NimBLE has already validated security level vs WRITE_AUTHEN|WRITE_ENC
     * flags before reaching us, so any inbound write is from an authenticated
     * bonded peer with min_key_size=16. */
    char line[513] = {0};
    uint16_t avail = OS_MBUF_PKTLEN(ctxt->om);
    if (avail >= sizeof(line)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint16_t copied = 0;
    int rc = ble_hs_mbuf_to_flat(ctxt->om, line, sizeof(line) - 1, &copied);
    if (rc != 0) return BLE_ATT_ERR_UNLIKELY;
    line[copied] = '\0';
    while (copied > 0 && (line[copied - 1] == '\n' || line[copied - 1] == '\r')) {
        line[--copied] = '\0';
    }
    if (copied == 0) {
        return 0; /* empty write, nothing to do */
    }

    ESP_LOGI(TAG, "CLI write conn=%u: %s", conn_handle, line);

    static char out[1024];
    out[0] = '\0';
    int run_rc = serial_cli_run_to_buf(line, out, sizeof(out));
    if (run_rc != 0) {
        size_t n = strlen(out);
        snprintf(out + n, sizeof(out) - n, "\n(cli rc=%d)\n", run_rc);
    }

    /* Stream output line-by-line as separate notifications. */
    char *p = out;
    while (*p) {
        char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        /* Trim trailing CR if present. */
        if (n > 0 && p[n - 1] == '\r') n--;
        if (n > 0) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(p, n);
            if (om) {
                int nrc = ble_gatts_notify_custom(conn_handle, s_cli_chr_handle, om);
                if (nrc != 0) ESP_LOGW(TAG, "CLI notify rc=%d", nrc);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    /* Final EOT byte signals end of response. */
    uint8_t eot = 0x04;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(&eot, 1);
    if (om) {
        int nrc = ble_gatts_notify_custom(conn_handle, s_cli_chr_handle, om);
        if (nrc != 0) ESP_LOGW(TAG, "CLI EOT notify rc=%d", nrc);
    }
    return 0;
}

/* Agent characteristic: bonded peer writes a prompt, we dispatch it through
 * the existing message bus (channel="ble", chat_id="<conn_handle>") so the
 * agent loop processes it exactly like a Telegram message. The reply comes
 * back via the outbound dispatcher in mimi.c, which calls ble_agent_stream()
 * + ble_agent_stream_end() to notify this characteristic. */
static int agent_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* NimBLE has already enforced WRITE_AUTHEN|WRITE_ENC + min_key_size=16
     * before this callback runs, so any reaching write is from a bonded peer. */
    uint16_t avail = OS_MBUF_PKTLEN(ctxt->om);
    if (avail == 0)   return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (avail >= 512) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    char *prompt = calloc(1, (size_t)avail + 1);
    if (!prompt) return BLE_ATT_ERR_INSUFFICIENT_RES;
    uint16_t copied = 0;
    int rc = ble_hs_mbuf_to_flat(ctxt->om, prompt, avail, &copied);
    if (rc != 0) {
        free(prompt);
        return BLE_ATT_ERR_UNLIKELY;
    }
    prompt[copied] = '\0';
    while (copied > 0 && (prompt[copied - 1] == '\n' || prompt[copied - 1] == '\r')) {
        prompt[--copied] = '\0';
    }
    if (copied == 0) {
        free(prompt);
        return 0; /* empty write — nothing to dispatch */
    }

    ESP_LOGI(TAG, "Agent write conn=%u: %u bytes", conn_handle, copied);

    /* Dispatch into the agent via the message bus. Channel="ble" routes the
     * eventual reply to ble_agent_stream() in mimi.c's outbound dispatcher. */
    mimi_msg_t in = {0};
    strncpy(in.channel, MIMI_CHAN_BLE, sizeof(in.channel) - 1);
    snprintf(in.chat_id, sizeof(in.chat_id), "%u", conn_handle);
    in.content = prompt; /* ownership transfers to the bus */

    if (message_bus_push_inbound(&in) != ESP_OK) {
        ESP_LOGW(TAG, "Inbound bus full, dropping BLE agent prompt");
        free(prompt);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

void ble_agent_stream(uint16_t conn_handle, const char *chunk)
{
    if (s_agent_chr_handle == 0 || !chunk) return;
    size_t len = strlen(chunk);
    while (len > 0) {
        size_t take = len > 240 ? 240 : len; /* MTU-3 ≈ 240B per notify */
        struct os_mbuf *om = ble_hs_mbuf_from_flat(chunk, take);
        if (!om) return;
        int rc = ble_gatts_notify_custom(conn_handle, s_agent_chr_handle, om);
        if (rc != 0) {
            ESP_LOGW(TAG, "agent notify rc=%d", rc);
            return;
        }
        chunk += take;
        len   -= take;
    }
}

void ble_agent_stream_end(uint16_t conn_handle)
{
    if (s_agent_chr_handle == 0) return;
    uint8_t eot = 0x04;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(&eot, 1);
    if (!om) return;
    int rc = ble_gatts_notify_custom(conn_handle, s_agent_chr_handle, om);
    if (rc != 0) ESP_LOGW(TAG, "agent EOT notify rc=%d", rc);
}

uint16_t ble_gatts_agent_handle(void)
{
    return s_agent_chr_handle;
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
    ESP_LOGI(TAG, "LilyClaw service registered (Status + CLI + Agent)");
}

uint16_t ble_gatts_cli_handle(void)
{
    return s_cli_chr_handle;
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
