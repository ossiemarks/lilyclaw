#include "csi.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_wifi_types.h"
#include "esp_timer.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "nvs.h"
#include "wifi_audit/wifi_audit.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "csi";

#define CSI_QUEUE_LEN  16

/* Boot-default seed version. Bump when the shipped default mode changes and
 * existing (preserved-NVS) devices should be migrated to it exactly once.
 * v1: ship CSI_MODE_MOTION as the boot default so the CSI->Telegram alert
 * bridge is live out of the box; the user's later explicit choice (via the
 * csi_config tool or CLI) is persisted and always wins on subsequent boots. */
#define CSI_SEED_VERSION  1

static QueueHandle_t s_queue = NULL;
static csi_mode_t    s_mode = CSI_MODE_MOTION;
static float         s_threshold = 3.0f;
static char          s_dest_ip[16] = "192.168.0.100";
static uint16_t      s_dest_port   = 5555;

/* Stats - exposed in csi_status_json. */
static uint64_t s_samples_seen      = 0;
static uint64_t s_motion_events     = 0;
static uint64_t s_presence_changes  = 0;
static uint64_t s_stream_packets    = 0;
static bool     s_currently_occupied = false;
static int64_t  s_last_event_us     = 0;

void csi_motion_record_event(void)
{
    s_motion_events++;
    s_last_event_us = esp_timer_get_time();
}

void csi_presence_set(bool occupied)
{
    if (occupied != s_currently_occupied) {
        s_currently_occupied = occupied;
        s_presence_changes++;
        s_last_event_us = esp_timer_get_time();
    }
}

void csi_stream_count(void) { s_stream_packets++; }

static void csi_rx_cb(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (s_mode == CSI_MODE_OFF || !s_queue) return;
    if (!info || info->len <= 0 || !info->buf) return;
    csi_sample_t s;
    s.len = info->len > CSI_MAX_LEN ? CSI_MAX_LEN : info->len;
    memcpy(s.data, info->buf, s.len);
    s.rssi = info->rx_ctrl.rssi;
    s.timestamp = info->rx_ctrl.timestamp;
    /* Drop on full queue - Wi-Fi RX is faster than we can process. */
    BaseType_t hpw = pdFALSE;
    xQueueSendFromISR(s_queue, &s, &hpw);
    if (hpw == pdTRUE) portYIELD_FROM_ISR();
}

static void csi_worker(void *arg)
{
    (void)arg;
    csi_sample_t s;
    for (;;) {
        if (xQueueReceive(s_queue, &s, portMAX_DELAY) != pdTRUE) continue;
        s_samples_seen++;
        switch (s_mode) {
        case CSI_MODE_MOTION:   csi_motion_process(&s); break;
        case CSI_MODE_PRESENCE: csi_presence_process(&s); break;
        case CSI_MODE_STREAM:   csi_stream_send(&s); break;
        default: break;
        }
    }
}

static void load_persisted(void)
{
    nvs_handle_t h;
    /* RW: the one-time MOTION seed below needs to write csi_mode + csi_seed
     * onto upgraded devices whose NVS we preserve across this flash. */
    if (nvs_open("mimi", NVS_READWRITE, &h) != ESP_OK) return;

    uint8_t seed = 0;
    nvs_get_u8(h, "csi_seed", &seed);   /* absent -> stays 0 */
    if (seed < CSI_SEED_VERSION) {
        /* First boot of MOTION-default firmware (fresh or preserved NVS):
         * force the new default and record the seed version so we never
         * override the user's own choice again. */
        s_mode = CSI_MODE_MOTION;
        nvs_set_u8(h, "csi_mode", (uint8_t)s_mode);
        nvs_set_u8(h, "csi_seed", CSI_SEED_VERSION);
        nvs_commit(h);
        ESP_LOGI(TAG, "Seeded boot default csi_mode=motion (seed v%d)",
                 CSI_SEED_VERSION);
    } else {
        uint8_t m = 0;
        if (nvs_get_u8(h, "csi_mode", &m) == ESP_OK && m <= CSI_MODE_STREAM) {
            s_mode = (csi_mode_t)m;
        }
    }
    int32_t t100 = 0;
    if (nvs_get_i32(h, "csi_thresh", &t100) == ESP_OK && t100 >= 150 && t100 <= 1000) {
        s_threshold = (float)t100 / 100.0f;
    }
    size_t ip_sz = sizeof(s_dest_ip);
    nvs_get_str(h, "csi_dest_ip", s_dest_ip, &ip_sz);
    uint16_t port = 0;
    if (nvs_get_u16(h, "csi_dest_port", &port) == ESP_OK && port) s_dest_port = port;
    nvs_close(h);
}

static void save_mode(void)
{
    nvs_handle_t h;
    if (nvs_open("mimi", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "csi_mode", (uint8_t)s_mode);
    nvs_commit(h);
    nvs_close(h);
}

/* True only when we (csi) actively suspended wifi_audit. Prevents starting
 * the audit before Wi-Fi has associated (which would put the radio in
 * promiscuous mode and stop the STA from completing association — observed
 * symptom: 'Coexist: Wi-Fi connect fail, apply reconnect coex policy'). */
static bool s_audit_suspended_by_csi = false;

/* True once IP_EVENT_STA_GOT_IP has fired (or csi_init detected the STA
 * is already associated). Until then esp_wifi_set_csi() returns
 * ESP_ERR_WIFI_NOT_STARTED (0x3002) and CSI silently never captures.
 * apply_mode() defers the radio config when this is false; the got_ip
 * handler re-runs apply_mode() so CSI auto-starts at cold boot and
 * re-arms after disconnect/reconnect. */
static bool s_wifi_ready = false;

static void apply_mode(void)
{
    if (s_mode == CSI_MODE_OFF) {
        if (s_wifi_ready) esp_wifi_set_csi(false);
        if (s_audit_suspended_by_csi) {
            wifi_audit_start();
            s_audit_suspended_by_csi = false;
        }
        ESP_LOGI(TAG, "CSI off");
        return;
    }
    /* CSI and wifi_audit both want the radio rx path. wifi_audit puts the
     * radio in promiscuous mode with a mgmt-frame filter, which starves
     * the CSI rx callback (observed empirically: samples freeze after
     * the first burst, no further packets reach csi_rx_cb). Stop the
     * audit while CSI is active; csi_mode off re-arms it (but only if WE
     * were the one who stopped it). */
    if (!s_audit_suspended_by_csi) {
        wifi_audit_stop();
        s_audit_suspended_by_csi = true;
    }
    if (s_mode == CSI_MODE_STREAM) {
        csi_stream_init(s_dest_ip, s_dest_port);
    }
    if (!s_wifi_ready) {
        /* Radio not started yet; the got_ip handler will re-fire us. */
        ESP_LOGI(TAG, "CSI mode = %s (deferred until WiFi up)",
                 csi_mode_name(s_mode));
        return;
    }
    wifi_csi_config_t cfg = {
        .lltf_en = true,
        .htltf_en = true,
        .stbc_htltf2_en = true,
        .ltf_merge_en = true,
        .channel_filter_en = false,
        .manu_scale = false,
        .shift = false,
    };
    esp_err_t err = esp_wifi_set_csi_config(&cfg);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_csi_config: %d", err);
    err = esp_wifi_set_csi_rx_cb(csi_rx_cb, NULL);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_csi_rx_cb: %d", err);
    err = esp_wifi_set_csi(true);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_csi(true): %d", err);
    ESP_LOGI(TAG, "CSI mode = %s (wifi_audit suspended)", csi_mode_name(s_mode));
}

static void csi_on_got_ip(void *arg, esp_event_base_t base,
                          int32_t event_id, void *event_data)
{
    (void)arg; (void)base; (void)event_id; (void)event_data;
    s_wifi_ready = true;
    if (s_mode != CSI_MODE_OFF) {
        ESP_LOGI(TAG, "STA got IP; (re-)applying CSI mode %s",
                 csi_mode_name(s_mode));
        apply_mode();
    }
}

esp_err_t csi_init(void)
{
    if (s_queue) return ESP_OK;
    load_persisted();
    s_queue = xQueueCreate(CSI_QUEUE_LEN, sizeof(csi_sample_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    BaseType_t ok = xTaskCreate(csi_worker, "csi_worker", 8192, NULL, 5, NULL);
    if (ok != pdPASS) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    /* Handle the case where csi_init is called after WiFi is already up. */
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_wifi_ready = true;
    /* Register got_ip handler so we (re-)apply CSI on each association.
     * Safe to register before WiFi is started. */
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        csi_on_got_ip, NULL, NULL);
    apply_mode();
    return ESP_OK;
}

esp_err_t csi_set_mode(csi_mode_t mode)
{
    if (mode > CSI_MODE_STREAM) return ESP_ERR_INVALID_ARG;
    s_mode = mode;
    save_mode();
    apply_mode();
    return ESP_OK;
}

csi_mode_t csi_get_mode(void) { return s_mode; }

const char *csi_node_tag(void)
{
    static char tag[7] = {0};   /* 6 hex chars + NUL */
    if (tag[0] == '\0') {
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(tag, sizeof(tag), "%02X%02X%02X", mac[3], mac[4], mac[5]);
        } else {
            snprintf(tag, sizeof(tag), "??????");
        }
    }
    return tag;
}

const char *csi_mode_name(csi_mode_t m)
{
    switch (m) {
    case CSI_MODE_OFF:      return "off";
    case CSI_MODE_MOTION:   return "motion";
    case CSI_MODE_PRESENCE: return "presence";
    case CSI_MODE_STREAM:   return "stream";
    default:                return "?";
    }
}

esp_err_t csi_set_threshold(float m)
{
    if (m < 1.5f || m > 10.0f) return ESP_ERR_INVALID_ARG;
    s_threshold = m;
    nvs_handle_t h;
    if (nvs_open("mimi", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "csi_thresh", (int32_t)(m * 100.0f));
        nvs_commit(h);
        nvs_close(h);
    }
    return ESP_OK;
}

float csi_get_threshold(void) { return s_threshold; }

esp_err_t csi_set_stream_dest(const char *ip, uint16_t port)
{
    if (!ip || !port) return ESP_ERR_INVALID_ARG;
    strncpy(s_dest_ip, ip, sizeof(s_dest_ip) - 1);
    s_dest_ip[sizeof(s_dest_ip) - 1] = 0;
    s_dest_port = port;
    nvs_handle_t h;
    if (nvs_open("mimi", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "csi_dest_ip", s_dest_ip);
        nvs_set_u16(h, "csi_dest_port", s_dest_port);
        nvs_commit(h);
        nvs_close(h);
    }
    if (s_mode == CSI_MODE_STREAM) csi_stream_init(s_dest_ip, s_dest_port);
    return ESP_OK;
}

void csi_get_stream_dest(char *ip_out, size_t ip_sz, uint16_t *port_out)
{
    if (ip_out && ip_sz) {
        strncpy(ip_out, s_dest_ip, ip_sz - 1);
        ip_out[ip_sz - 1] = 0;
    }
    if (port_out) *port_out = s_dest_port;
}

size_t csi_status_json(char *out, size_t out_sz)
{
    return (size_t)snprintf(out, out_sz,
        "{\"mode\":\"%s\",\"threshold\":%.2f,\"samples\":%llu,"
        "\"motion_events\":%llu,\"presence_changes\":%llu,"
        "\"presence\":\"%s\",\"stream_dest\":\"%s:%u\","
        "\"stream_packets\":%llu,\"last_event_us\":%lld}",
        csi_mode_name(s_mode),
        (double)s_threshold,
        (unsigned long long)s_samples_seen,
        (unsigned long long)s_motion_events,
        (unsigned long long)s_presence_changes,
        s_currently_occupied ? "occupied" : "vacant",
        s_dest_ip, (unsigned)s_dest_port,
        (unsigned long long)s_stream_packets,
        (long long)s_last_event_us);
}
