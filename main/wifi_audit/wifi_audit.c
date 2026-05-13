#include "wifi_audit.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_wifi_types.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "telegram/telegram_bot.h"

static const char *TAG = "wifi_audit";

#define DEAUTH_RATE_LIMIT_MS   60000   /* 1 alert per minute max */
#define ROGUE_SCAN_INTERVAL_MS 300000  /* 5 min */
#define ROGUE_RATE_LIMIT_MS    600000  /* 10 min between alerts for same rogue */

static volatile bool s_running = false;
static TaskHandle_t s_rogue_task = NULL;
static uint8_t s_our_bssid[6] = {0};
static char    s_our_ssid[33] = {0};
static int64_t s_last_deauth_alert_us = 0;
static int64_t s_last_rogue_alert_us = 0;
static uint32_t s_deauth_count = 0;

/* 802.11 frame header (minimal — type/subtype + addrs). */
typedef struct __attribute__((packed)) {
    uint16_t frame_ctrl;
    uint16_t duration_id;
    uint8_t  addr1[6];  /* dest */
    uint8_t  addr2[6];  /* src */
    uint8_t  addr3[6];  /* bssid */
    uint16_t seq_ctrl;
} ieee80211_hdr_t;

#define FC_TYPE(fc)     (((fc) >> 2) & 0x3)
#define FC_SUBTYPE(fc)  (((fc) >> 4) & 0xF)
#define FC_TYPE_MGMT    0
#define FC_SUB_DEAUTH   12  /* 0x0C */
#define FC_SUB_DISASSOC 10  /* 0x0A */

static void send_alert(const char *text)
{
    char chat[64] = {0};
    if (!telegram_get_owner_chat_id(chat, sizeof(chat)) || !chat[0]) {
        ESP_LOGW(TAG, "alert (no chat): %s", text);
        return;
    }
    telegram_send_message(chat, text);
    ESP_LOGW(TAG, "alert sent: %s", text);
}

static void promisc_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *p = (const wifi_promiscuous_pkt_t *)buf;
    if (p->rx_ctrl.sig_len < (int)sizeof(ieee80211_hdr_t)) return;
    const ieee80211_hdr_t *h = (const ieee80211_hdr_t *)p->payload;
    uint8_t st = FC_SUBTYPE(h->frame_ctrl);
    if (FC_TYPE(h->frame_ctrl) != FC_TYPE_MGMT) return;
    if (st != FC_SUB_DEAUTH && st != FC_SUB_DISASSOC) return;

    /* We only care about deauths targeting OUR AP (BSSID match) or coming
     * from our AP (some attackers spoof the AP's address to kick clients). */
    bool touches_us = (memcmp(h->addr3, s_our_bssid, 6) == 0) ||
                      (memcmp(h->addr2, s_our_bssid, 6) == 0);
    if (!touches_us) return;

    s_deauth_count++;
    int64_t now = esp_timer_get_time();
    if (now - s_last_deauth_alert_us < (int64_t)DEAUTH_RATE_LIMIT_MS * 1000) {
        return;  /* still in cool-down */
    }
    s_last_deauth_alert_us = now;

    char msg[160];
    snprintf(msg, sizeof(msg),
             "⚠️ Wi-Fi: %s frames detected on %s "
             "(count=%lu in last min). Possible deauth attack.",
             st == FC_SUB_DEAUTH ? "DEAUTH" : "DISASSOC",
             s_our_ssid, (unsigned long)s_deauth_count);
    send_alert(msg);
    s_deauth_count = 0;
}

static void rogue_scan_task(void *arg)
{
    (void)arg;
    while (s_running) {
        vTaskDelay(pdMS_TO_TICKS(ROGUE_SCAN_INTERVAL_MS));
        if (!s_running) break;
        if (!s_our_ssid[0]) continue;  /* not yet locked on */

        wifi_scan_config_t cfg = {
            .ssid = (uint8_t *)s_our_ssid,  /* only scan for our SSID */
            .scan_type = WIFI_SCAN_TYPE_ACTIVE,
            .scan_time = { .active = { .min = 80, .max = 200 } },
        };
        esp_err_t err = esp_wifi_scan_start(&cfg, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "rogue scan rc=%d", err);
            continue;
        }
        uint16_t n = 0;
        esp_wifi_scan_get_ap_num(&n);
        if (n == 0) continue;
        wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
        if (!recs) continue;
        esp_wifi_scan_get_ap_records(&n, recs);
        for (uint16_t i = 0; i < n; i++) {
            if (memcmp(recs[i].bssid, s_our_bssid, 6) == 0) continue;
            /* Same SSID, different BSSID — rogue/evil-twin candidate. */
            int64_t now = esp_timer_get_time();
            if (now - s_last_rogue_alert_us < (int64_t)ROGUE_RATE_LIMIT_MS * 1000) {
                continue;
            }
            s_last_rogue_alert_us = now;
            char msg[220];
            snprintf(msg, sizeof(msg),
                     "🚨 Wi-Fi: Possible evil-twin AP for %s detected: "
                     "BSSID=%02X:%02X:%02X:%02X:%02X:%02X channel=%d rssi=%d. "
                     "Yours is %02X:%02X:%02X:%02X:%02X:%02X.",
                     s_our_ssid,
                     recs[i].bssid[0], recs[i].bssid[1], recs[i].bssid[2],
                     recs[i].bssid[3], recs[i].bssid[4], recs[i].bssid[5],
                     recs[i].primary, recs[i].rssi,
                     s_our_bssid[0], s_our_bssid[1], s_our_bssid[2],
                     s_our_bssid[3], s_our_bssid[4], s_our_bssid[5]);
            send_alert(msg);
        }
        free(recs);
    }
    s_rogue_task = NULL;
    vTaskDelete(NULL);
}

static void on_wifi_connected(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        ESP_LOGW(TAG, "sta_get_ap_info failed; monitor not locked on yet");
        return;
    }
    memcpy(s_our_bssid, ap.bssid, 6);
    strncpy(s_our_ssid, (const char *)ap.ssid, sizeof(s_our_ssid) - 1);
    ESP_LOGI(TAG, "monitoring SSID=%s BSSID=%02X:%02X:%02X:%02X:%02X:%02X",
             s_our_ssid,
             s_our_bssid[0], s_our_bssid[1], s_our_bssid[2],
             s_our_bssid[3], s_our_bssid[4], s_our_bssid[5]);

    /* Enable promiscuous mode on the AP's channel (mgmt frames only). */
    wifi_promiscuous_filter_t filter = { .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT };
    esp_wifi_set_promiscuous_filter(&filter);
    esp_wifi_set_promiscuous_rx_cb(&promisc_cb);
    esp_wifi_set_promiscuous(true);
}

esp_err_t wifi_audit_start(void)
{
    if (s_running) return ESP_OK;
    s_running = true;
    on_wifi_connected();
    xTaskCreate(rogue_scan_task, "wifi_audit_rogue", 4096, NULL, 1, &s_rogue_task);
    ESP_LOGI(TAG, "Wi-Fi audit started (deauth IDS + rogue-AP scan)");
    return ESP_OK;
}

esp_err_t wifi_audit_stop(void)
{
    s_running = false;
    esp_wifi_set_promiscuous(false);
    return ESP_OK;
}
