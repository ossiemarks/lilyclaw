#include "ble_subsys.h"
#include "esp_log.h"

static const char *TAG = "ble";
static bool s_ready = false;

esp_err_t ble_subsys_init(void)
{
    ESP_LOGI(TAG, "ble_subsys_init: stub (not yet wired)");
    s_ready = false;
    return ESP_OK;
}

esp_err_t ble_subsys_stop(void)
{
    s_ready = false;
    return ESP_OK;
}

bool ble_subsys_is_ready(void)
{
    return s_ready;
}
