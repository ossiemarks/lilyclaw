#include "tool_wifi_scan.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_wifi.h"
#include "esp_log.h"
#include "cJSON.h"

static const char *TAG = "wifi_scan";

static const char *auth_to_str(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN: return "OPEN";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    case WIFI_AUTH_WAPI_PSK: return "WAPI";
    case WIFI_AUTH_OWE: return "OWE";
    case WIFI_AUTH_ENTERPRISE: return "ENTERPRISE";
    default: return "UNKNOWN";
    }
}

esp_err_t tool_wifi_scan_execute(const char *input_json,
                                  char *output, size_t output_size)
{
    /* Optional args parsing: ssid_filter (substring), max_results (1-30). */
    char filter[33] = {0};
    int max_results = 20;
    if (input_json) {
        cJSON *args = cJSON_Parse(input_json);
        if (args) {
            cJSON *f = cJSON_GetObjectItem(args, "ssid_filter");
            if (cJSON_IsString(f) && f->valuestring)
                strncpy(filter, f->valuestring, sizeof(filter) - 1);
            cJSON *m = cJSON_GetObjectItem(args, "max_results");
            if (cJSON_IsNumber(m)) {
                max_results = (int)m->valuedouble;
                if (max_results < 1) max_results = 1;
                if (max_results > 30) max_results = 30;
            }
            cJSON_Delete(args);
        }
    }

    wifi_scan_config_t cfg = {0};
    cfg.show_hidden = true;
    cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    cfg.scan_time.active.min = 100;
    cfg.scan_time.active.max = 300;

    esp_err_t err = esp_wifi_scan_start(&cfg, true /* block */);
    if (err != ESP_OK) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"SCAN_FAILED\","
                 "\"detail\":\"esp_wifi_scan_start=%d\",\"retryable\":true}",
                 err);
        return ESP_OK;
    }

    uint16_t ap_count = 0;
    esp_wifi_scan_get_ap_num(&ap_count);
    if (ap_count == 0) {
        snprintf(output, output_size,
                 "{\"ok\":true,\"data\":[]}");
        return ESP_OK;
    }

    /* Allocate and cap at our requested max. */
    uint16_t want = ap_count > max_results ? (uint16_t)max_results : ap_count;
    wifi_ap_record_t *records = calloc(want, sizeof(wifi_ap_record_t));
    if (!records) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"NO_MEM\","
                 "\"detail\":\"scan records alloc\",\"retryable\":true}");
        return ESP_OK;
    }
    esp_wifi_scan_get_ap_records(&want, records);

    cJSON *arr = cJSON_CreateArray();
    for (uint16_t i = 0; i < want; i++) {
        const char *ssid = (const char *)records[i].ssid;
        if (filter[0] && strstr(ssid, filter) == NULL) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", ssid[0] ? ssid : "(hidden)");
        char bssid[18];
        snprintf(bssid, sizeof(bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 records[i].bssid[0], records[i].bssid[1], records[i].bssid[2],
                 records[i].bssid[3], records[i].bssid[4], records[i].bssid[5]);
        cJSON_AddStringToObject(o, "bssid", bssid);
        cJSON_AddNumberToObject(o, "rssi", records[i].rssi);
        cJSON_AddNumberToObject(o, "channel", records[i].primary);
        cJSON_AddStringToObject(o, "auth", auth_to_str(records[i].authmode));
        cJSON_AddItemToArray(arr, o);
    }
    free(records);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddItemToObject(root, "data", arr);
    char *s = cJSON_PrintUnformatted(root);
    snprintf(output, output_size, "%s", s ? s : "{\"ok\":true}");
    free(s);
    cJSON_Delete(root);
    ESP_LOGI(TAG, "wifi_scan: returned %u APs", (unsigned)want);
    return ESP_OK;
}
