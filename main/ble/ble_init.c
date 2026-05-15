#include "ble_subsys.h"

#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "esp_heap_caps.h"

#define DEVICE_NAME_PREFIX "LilyClaw"

static const char *TAG = "ble";
static bool s_ready = false;
static char s_device_name[16];

static volatile bool s_heap_low = false;

bool ble_subsys_heap_low(void)
{
    return s_heap_low;
}

static void heap_monitor_task(void *arg)
{
    /* Poll internal heap once per second. Transitions trigger a status
     * notify so any subscribed BLE client (and Telegram, if hooked up)
     * sees the pressure event in real time.
     *
     * Threshold is 16 KB free: a new BLE connection needs ~6-8 KB, so this
     * leaves headroom for one inbound conn plus normal NimBLE host churn.
     * Previous 30 KB was too conservative — with CSI + wifi_audit both on,
     * baseline free internal heap sits ~20-30 KB even when idle, which kept
     * the gate permanently engaged and rejected every legitimate connect. */
    while (1) {
        size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        bool low = free_internal < (16 * 1024);
        if (low != s_heap_low) {
            s_heap_low = low;
            ESP_LOGW(TAG, "internal heap %s (%u bytes free)",
                     low ? "LOW" : "OK", (unsigned)free_internal);
            ble_status_notify(low ? "heap_low" : "heap_ok");
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* Forward declarations from peer files in this component; resolved at link
 * time. Each is implemented in a later task. */
void ble_gap_register(void);
void ble_gap_start_advertising(void);
void ble_gatts_register(void);
void ble_security_register(void);
void ble_tools_register(void);

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE reset; reason=%d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr: %d", rc);
        return;
    }
    uint8_t addr_type = 0;
    rc = ble_hs_id_infer_auto(0, &addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto: %d", rc);
        return;
    }
    uint8_t addr_val[6];
    ble_hs_id_copy_addr(addr_type, addr_val, NULL);

    snprintf(s_device_name, sizeof(s_device_name), "%s-%02X%02X",
             DEVICE_NAME_PREFIX, addr_val[4], addr_val[5]);
    ESP_LOGI(TAG, "device name: %s  addr=%02x:%02x:%02x:%02x:%02x:%02x",
             s_device_name, addr_val[5], addr_val[4], addr_val[3],
             addr_val[2], addr_val[1], addr_val[0]);

    ble_svc_gap_device_name_set(s_device_name);

    s_ready = true;
    ble_gap_start_advertising();
}

static void nimble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void status_heartbeat_task(void *arg)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        ble_status_notify("heartbeat");
    }
}

esp_err_t ble_subsys_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %d", err);
        return err;
    }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb  = on_sync;
    /* ble_hs_cfg.store_status_cb is set in ble_security_register
     * — we use a custom callback that rejects overflow instead of
     * the default round-robin eviction. */

    ble_svc_gap_init();
    ble_svc_gatt_init();

    ble_gap_register();
    ble_gatts_register();
    ble_security_register();
    /* ble_tools_register() is invoked from app_main() after
     * tool_registry_init(), so the registry exists when we add tools. */

    nimble_port_freertos_init(nimble_host_task);
    xTaskCreate(status_heartbeat_task, "ble_hb", 2560, NULL, 1, NULL);
    xTaskCreate(heap_monitor_task, "ble_heap_mon", 2560, NULL, 1, NULL);
    ESP_LOGI(TAG, "ble_subsys_init: NimBLE host launched");
    return ESP_OK;
}

esp_err_t ble_subsys_stop(void)
{
    int rc = nimble_port_stop();
    if (rc != 0) {
        ESP_LOGW(TAG, "nimble_port_stop: %d", rc);
    }
    nimble_port_deinit();
    s_ready = false;
    return ESP_OK;
}

bool ble_subsys_is_ready(void)
{
    return s_ready;
}
