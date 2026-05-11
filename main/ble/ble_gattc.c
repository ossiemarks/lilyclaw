#include <string.h>
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ble_subsys.h"

static const char *TAG = "ble_gattc";

typedef struct {
    ble_scan_result_t *out;
    int max;
    int n;
    char filter[32];        /* empty = match all */
    SemaphoreHandle_t done;
} scan_ctx_t;

static scan_ctx_t s_scan_ctx;

static int scan_event_cb(struct ble_gap_event *event, void *arg)
{
    scan_ctx_t *ctx = (scan_ctx_t *)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        const struct ble_gap_disc_desc *d = &event->disc;
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, d->data, d->length_data) != 0) {
            return 0;
        }
        char name[31] = "";
        if (fields.name && fields.name_len > 0) {
            int n = fields.name_len < 30 ? fields.name_len : 30;
            memcpy(name, fields.name, n);
            name[n] = 0;
        }
        if (ctx->filter[0] && (name[0] == 0 || strstr(name, ctx->filter) == NULL)) {
            return 0;
        }
        /* Deduplicate by address. */
        for (int i = 0; i < ctx->n; i++) {
            if (memcmp(ctx->out[i].addr, d->addr.val, 6) == 0) {
                ctx->out[i].rssi = d->rssi;
                if (name[0]) strncpy(ctx->out[i].name, name, sizeof(ctx->out[i].name) - 1);
                return 0;
            }
        }
        if (ctx->n >= ctx->max) return 0;

        ble_scan_result_t *r = &ctx->out[ctx->n++];
        memset(r, 0, sizeof(*r));
        memcpy(r->addr, d->addr.val, 6);
        r->addr_type = d->addr.type;
        r->rssi = d->rssi;
        strncpy(r->name, name, sizeof(r->name) - 1);
        r->connectable =
            (d->event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
             d->event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND);
        /* Capture up to 4 advertised 128-bit service UUIDs. */
        if (fields.uuids128 && fields.num_uuids128 > 0) {
            int n128 = fields.num_uuids128;
            if (n128 > 4) n128 = 4;
            for (int i = 0; i < n128; i++) {
                ble_uuid_to_str(&fields.uuids128[i].u, r->svc_uuids[i]);
                r->n_svc_uuids++;
            }
        }
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (ctx->done) xSemaphoreGive(ctx->done);
        return 0;
    default:
        return 0;
    }
}

esp_err_t ble_central_scan(uint32_t timeout_ms,
                            const char *name_filter,
                            ble_scan_result_t *out,
                            int max,
                            int *n_results)
{
    if (!out || max <= 0 || !n_results) return ESP_ERR_INVALID_ARG;

    s_scan_ctx.out = out;
    s_scan_ctx.max = max;
    s_scan_ctx.n   = 0;
    s_scan_ctx.filter[0] = 0;
    if (name_filter) {
        strncpy(s_scan_ctx.filter, name_filter, sizeof(s_scan_ctx.filter) - 1);
    }
    if (!s_scan_ctx.done) {
        s_scan_ctx.done = xSemaphoreCreateBinary();
    }
    /* Drain any prior signal. */
    xSemaphoreTake(s_scan_ctx.done, 0);

    struct ble_gap_disc_params p = {
        .itvl              = 0x0010,
        .window            = 0x0010,
        .filter_policy     = 0,
        .limited           = 0,
        .passive           = 0,
        .filter_duplicates = 0,
    };
    uint8_t own_addr_type = 0;
    ble_hs_id_infer_auto(0, &own_addr_type);

    int rc = ble_gap_disc(own_addr_type, timeout_ms, &p,
                          scan_event_cb, &s_scan_ctx);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_disc rc=%d", rc);
        return ESP_FAIL;
    }
    TickType_t wait = pdMS_TO_TICKS(timeout_ms + 500);
    if (xSemaphoreTake(s_scan_ctx.done, wait) != pdTRUE) {
        ble_gap_disc_cancel();
    }
    *n_results = s_scan_ctx.n;
    ESP_LOGI(TAG, "scan: %d result(s) in %ums", s_scan_ctx.n, (unsigned)timeout_ms);
    return ESP_OK;
}

/* Stubs — implemented in Task 13. */
esp_err_t ble_central_connect(const uint8_t addr[6], uint8_t addr_type,
                               int *out_session_id)
{
    (void)addr; (void)addr_type; (void)out_session_id;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t ble_central_disconnect(int session_id)
{
    (void)session_id;
    return ESP_ERR_NOT_SUPPORTED;
}
