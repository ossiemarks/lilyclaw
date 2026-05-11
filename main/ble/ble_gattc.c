#include <string.h>
#include <stdio.h>
#include <strings.h>
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ble_subsys.h"

static const char *TAG = "ble_gattc";

/* ============================================================
 * Scan (kept from Task 12)
 * ============================================================ */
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

/* ============================================================
 * Sessions
 * ============================================================ */

#define NOTIF_BUF_SZ 1024

typedef struct {
    bool in_use;
    uint16_t conn_handle;
    uint8_t peer_addr[6];
    SemaphoreHandle_t op_done;
    int op_status;            /* result of last async op */
    /* Discovery / op accumulator pointer — set before kicking op, read in cb. */
    void *acc;
    /* Notify buffer (text, hex-encoded). */
    char notif_buf[NOTIF_BUF_SZ];
    size_t notif_len;
} ble_session_t;

static ble_session_t s_sess[BLE_CENTRAL_MAX_SESSIONS];

static ble_session_t *sess_by_handle(uint16_t h)
{
    for (int i = 0; i < BLE_CENTRAL_MAX_SESSIONS; i++) {
        if (s_sess[i].in_use && s_sess[i].conn_handle == h) return &s_sess[i];
    }
    return NULL;
}

static ble_session_t *sess_alloc(void)
{
    for (int i = 0; i < BLE_CENTRAL_MAX_SESSIONS; i++) {
        if (!s_sess[i].in_use) {
            SemaphoreHandle_t keep = s_sess[i].op_done;
            memset(&s_sess[i], 0, sizeof(s_sess[i]));
            s_sess[i].in_use = true;
            s_sess[i].op_done = keep ? keep : xSemaphoreCreateBinary();
            return &s_sess[i];
        }
    }
    return NULL;
}

static int sess_id(ble_session_t *s) { return (int)(s - s_sess); }

static ble_session_t *sess_get(int id)
{
    if (id < 0 || id >= BLE_CENTRAL_MAX_SESSIONS) return NULL;
    if (!s_sess[id].in_use) return NULL;
    return &s_sess[id];
}

/* ============================================================
 * GAP event router for client-initiated connections
 * ============================================================ */

static int gattc_gap_event(struct ble_gap_event *event, void *arg)
{
    ble_session_t *s = (ble_session_t *)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s->conn_handle = event->connect.conn_handle;
            s->op_status = 0;
        } else {
            s->op_status = event->connect.status;
        }
        xSemaphoreGive(s->op_done);
        return 0;
    case BLE_GAP_EVENT_DISCONNECT: {
        ble_session_t *t = sess_by_handle(event->disconnect.conn.conn_handle);
        if (t) t->in_use = false;
        return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
        ble_session_t *t = sess_by_handle(event->notify_rx.conn_handle);
        if (!t) return 0;
        uint16_t plen = OS_MBUF_PKTLEN(event->notify_rx.om);
        if (plen > 64) plen = 64;
        if (t->notif_len + plen * 3 + 16 < NOTIF_BUF_SZ) {
            int hdrn = snprintf(t->notif_buf + t->notif_len,
                                 NOTIF_BUF_SZ - t->notif_len,
                                 "[%u]", event->notify_rx.attr_handle);
            if (hdrn > 0) t->notif_len += hdrn;
            uint8_t buf[64];
            uint16_t copied = 0;
            ble_hs_mbuf_to_flat(event->notify_rx.om, buf, plen, &copied);
            for (int i = 0; i < copied && t->notif_len + 3 < NOTIF_BUF_SZ; i++) {
                int n = snprintf(t->notif_buf + t->notif_len,
                                  NOTIF_BUF_SZ - t->notif_len,
                                  " %02x", buf[i]);
                if (n > 0) t->notif_len += n;
            }
            /* Append JSON-safe line separator: backslash-n. */
            if (t->notif_len + 2 < NOTIF_BUF_SZ) {
                t->notif_buf[t->notif_len++] = '\\';
                t->notif_buf[t->notif_len++] = 'n';
                t->notif_buf[t->notif_len] = 0;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

/* ============================================================
 * Connect / Disconnect
 * ============================================================ */

esp_err_t ble_central_connect(const uint8_t addr[6], uint8_t addr_type,
                               int *out_session_id)
{
    if (!addr || !out_session_id) return ESP_ERR_INVALID_ARG;
    ble_session_t *s = sess_alloc();
    if (!s) return ESP_ERR_NO_MEM;
    memcpy(s->peer_addr, addr, 6);

    uint8_t own = 0;
    ble_hs_id_infer_auto(0, &own);

    ble_addr_t ba = { .type = addr_type };
    memcpy(ba.val, addr, 6);

    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gap_connect(own, &ba, 5000, NULL, gattc_gap_event, s);
    if (rc != 0) {
        s->in_use = false;
        ESP_LOGE(TAG, "ble_gap_connect rc=%d", rc);
        return ESP_FAIL;
    }
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(6000)) != pdTRUE) {
        s->in_use = false;
        return ESP_ERR_TIMEOUT;
    }
    if (s->op_status != 0) {
        s->in_use = false;
        return ESP_FAIL;
    }
    *out_session_id = sess_id(s);
    ESP_LOGI(TAG, "session %d connected (handle=%u)", *out_session_id, s->conn_handle);
    return ESP_OK;
}

esp_err_t ble_central_disconnect(int session_id)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_ARG;
    ble_gap_terminate(s->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    s->in_use = false;
    return ESP_OK;
}

/* ============================================================
 * Service discovery
 * ============================================================ */

typedef struct {
    ble_svc_descr_t *out;
    int max, n;
} svc_acc_t;

static int on_svc_disc(uint16_t conn_handle, const struct ble_gatt_error *e,
                       const struct ble_gatt_svc *svc, void *arg)
{
    (void)conn_handle;
    ble_session_t *s = (ble_session_t *)arg;
    svc_acc_t *acc = (svc_acc_t *)s->acc;
    if (e->status == 0 && svc) {
        if (acc->n < acc->max) {
            ble_svc_descr_t *o = &acc->out[acc->n++];
            ble_uuid_to_str(&svc->uuid.u, o->uuid);
            o->handle = svc->start_handle;
            o->end_handle = svc->end_handle;
        }
    } else if (e->status == BLE_HS_EDONE) {
        s->op_status = 0;
        xSemaphoreGive(s->op_done);
    } else {
        s->op_status = e->status;
        xSemaphoreGive(s->op_done);
    }
    return 0;
}

esp_err_t ble_central_list_services(int session_id,
                                     ble_svc_descr_t *out, int max, int *n)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;
    svc_acc_t acc = { .out = out, .max = max, .n = 0 };
    s->acc = &acc;
    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_disc_all_svcs(s->conn_handle, on_svc_disc, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    *n = acc.n;
    return s->op_status == 0 ? ESP_OK : ESP_FAIL;
}

/* ============================================================
 * Characteristic discovery (scoped to a service)
 * ============================================================ */

typedef struct {
    ble_chr_descr_t *out;
    int max, n;
} chr_acc_t;

static int on_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *e,
                       const struct ble_gatt_chr *chr, void *arg)
{
    (void)conn_handle;
    ble_session_t *s = (ble_session_t *)arg;
    chr_acc_t *acc = (chr_acc_t *)s->acc;
    if (e->status == 0 && chr) {
        if (acc->n < acc->max) {
            ble_chr_descr_t *o = &acc->out[acc->n++];
            ble_uuid_to_str(&chr->uuid.u, o->uuid);
            o->val_handle = chr->val_handle;
            o->properties = chr->properties;
        }
    } else if (e->status == BLE_HS_EDONE) {
        s->op_status = 0;
        xSemaphoreGive(s->op_done);
    } else {
        s->op_status = e->status;
        xSemaphoreGive(s->op_done);
    }
    return 0;
}

static int parse_uuid(const char *str, ble_uuid_any_t *out)
{
    if (!str) return -1;
    return ble_uuid_from_str(out, str);
}

esp_err_t ble_central_list_chars(int session_id, const char *svc_uuid,
                                  ble_chr_descr_t *out, int max, int *n)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;

    /* First find the service range. */
    ble_svc_descr_t svcs[8];
    int nsvc = 0;
    esp_err_t e = ble_central_list_services(session_id, svcs, 8, &nsvc);
    if (e != ESP_OK) return e;
    int idx = -1;
    for (int i = 0; i < nsvc; i++) {
        if (strcasecmp(svcs[i].uuid, svc_uuid) == 0) { idx = i; break; }
    }
    if (idx < 0) return ESP_ERR_NOT_FOUND;

    chr_acc_t acc = { .out = out, .max = max, .n = 0 };
    s->acc = &acc;
    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_disc_all_chrs(s->conn_handle, svcs[idx].handle,
                                      svcs[idx].end_handle, on_chr_disc, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    *n = acc.n;
    return s->op_status == 0 ? ESP_OK : ESP_FAIL;
}

/* ============================================================
 * Resolve char by UUID — helper used by read/write/subscribe
 * ============================================================ */

typedef struct {
    bool found;
    uint16_t val_handle;
    uint8_t  properties;
} chr_resolve_t;

static int on_chr_resolve(uint16_t conn_handle, const struct ble_gatt_error *e,
                          const struct ble_gatt_chr *chr, void *arg)
{
    (void)conn_handle;
    ble_session_t *s = (ble_session_t *)arg;
    chr_resolve_t *r = (chr_resolve_t *)s->acc;
    if (e->status == 0 && chr) {
        if (!r->found) {
            r->found = true;
            r->val_handle = chr->val_handle;
            r->properties = chr->properties;
        }
    } else if (e->status == BLE_HS_EDONE) {
        s->op_status = 0;
        xSemaphoreGive(s->op_done);
    } else {
        s->op_status = e->status;
        xSemaphoreGive(s->op_done);
    }
    return 0;
}

static esp_err_t resolve_chr_uuid(ble_session_t *s, const char *chr_uuid,
                                    chr_resolve_t *out)
{
    memset(out, 0, sizeof(*out));
    ble_uuid_any_t u;
    if (parse_uuid(chr_uuid, &u) != 0) return ESP_ERR_INVALID_ARG;
    s->acc = out;
    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_disc_chrs_by_uuid(s->conn_handle, 1, 0xFFFF,
                                          &u.u, on_chr_resolve, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    return out->found ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ============================================================
 * Read
 * ============================================================ */

typedef struct {
    uint8_t *out;
    size_t out_sz;
    size_t copied;
} read_acc_t;

static int on_read(uint16_t conn_handle, const struct ble_gatt_error *e,
                   struct ble_gatt_attr *attr, void *arg)
{
    (void)conn_handle;
    ble_session_t *s = (ble_session_t *)arg;
    read_acc_t *acc = (read_acc_t *)s->acc;
    if (e->status == 0 && attr) {
        uint16_t plen = OS_MBUF_PKTLEN(attr->om);
        if (plen > acc->out_sz) plen = acc->out_sz;
        uint16_t copied = 0;
        ble_hs_mbuf_to_flat(attr->om, acc->out, plen, &copied);
        acc->copied = copied;
        s->op_status = 0;
    } else {
        s->op_status = e->status;
    }
    xSemaphoreGive(s->op_done);
    return 0;
}

esp_err_t ble_central_read(int session_id, const char *chr_uuid,
                            uint8_t *out, size_t out_sz, size_t *out_len)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;
    chr_resolve_t cr;
    esp_err_t e = resolve_chr_uuid(s, chr_uuid, &cr);
    if (e != ESP_OK) return e;

    read_acc_t acc = { .out = out, .out_sz = out_sz, .copied = 0 };
    s->acc = &acc;
    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_read(s->conn_handle, cr.val_handle, on_read, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    *out_len = acc.copied;
    return s->op_status == 0 ? ESP_OK : ESP_FAIL;
}

/* ============================================================
 * Write
 * ============================================================ */

static int on_write(uint16_t conn_handle, const struct ble_gatt_error *e,
                    struct ble_gatt_attr *attr, void *arg)
{
    (void)conn_handle; (void)attr;
    ble_session_t *s = (ble_session_t *)arg;
    s->op_status = e->status;
    xSemaphoreGive(s->op_done);
    return 0;
}

esp_err_t ble_central_write(int session_id, const char *chr_uuid,
                             const uint8_t *data, size_t len)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;
    chr_resolve_t cr;
    esp_err_t e = resolve_chr_uuid(s, chr_uuid, &cr);
    if (e != ESP_OK) return e;

    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_write_flat(s->conn_handle, cr.val_handle,
                                   data, len, on_write, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    return s->op_status == 0 ? ESP_OK : ESP_FAIL;
}

/* ============================================================
 * Subscribe (write 0x0001 to the char's CCCD)
 * ============================================================ */

esp_err_t ble_central_subscribe(int session_id, const char *chr_uuid)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;
    chr_resolve_t cr;
    esp_err_t e = resolve_chr_uuid(s, chr_uuid, &cr);
    if (e != ESP_OK) return e;

    /* CCCD is conventionally the descriptor at val_handle+1. Write 0x0001
     * (notifications enabled). */
    uint8_t enable_notify[2] = { 0x01, 0x00 };
    xSemaphoreTake(s->op_done, 0);
    int rc = ble_gattc_write_flat(s->conn_handle, cr.val_handle + 1,
                                   enable_notify, sizeof(enable_notify),
                                   on_write, s);
    if (rc != 0) return ESP_FAIL;
    if (xSemaphoreTake(s->op_done, pdMS_TO_TICKS(5000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    return s->op_status == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t ble_central_drain_notifs(int session_id,
                                    char *out_json, size_t out_sz)
{
    ble_session_t *s = sess_get(session_id);
    if (!s) return ESP_ERR_INVALID_STATE;
    int n = snprintf(out_json, out_sz, "{\"events\":\"%.*s\"}",
                     (int)s->notif_len, s->notif_buf);
    s->notif_len = 0;
    s->notif_buf[0] = 0;
    return (n >= (int)out_sz) ? ESP_ERR_INVALID_SIZE : ESP_OK;
}
