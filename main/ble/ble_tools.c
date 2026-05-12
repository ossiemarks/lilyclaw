#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_err.h"
#include "cJSON.h"

#include "ble_subsys.h"
#include "tools/tool_registry.h"

static const char *TAG = "ble_tools";

/* ── Uniform {ok:true,data:…} / {ok:false,error,...} response builders ── */

static esp_err_t build_err(char *out, size_t out_sz,
                            const char *code, const char *detail,
                            bool retryable)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(r, "error", code ? code : "ERROR");
    cJSON_AddStringToObject(r, "detail", detail ? detail : "");
    cJSON_AddBoolToObject(r, "retryable", retryable);
    char *s = cJSON_PrintUnformatted(r);
    snprintf(out, out_sz, "%s", s ? s : "{\"ok\":false}");
    free(s);
    cJSON_Delete(r);
    return ESP_OK;  /* the tool call itself succeeded; result is in JSON */
}

static esp_err_t build_ok(char *out, size_t out_sz, cJSON *data /* owned */)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    if (data) {
        cJSON_AddItemToObject(r, "data", data);
    } else {
        cJSON_AddNullToObject(r, "data");
    }
    char *s = cJSON_PrintUnformatted(r);
    snprintf(out, out_sz, "%s", s ? s : "{\"ok\":true}");
    free(s);
    cJSON_Delete(r);
    return ESP_OK;
}

/* ── ble_scan ──────────────────────────────────────────────── */

static esp_err_t tool_ble_scan(const char *input_json,
                                char *output, size_t output_size)
{
    uint32_t timeout_ms = 5000;
    const char *filter = NULL;
    char filter_buf[64] = {0};

    cJSON *args = input_json ? cJSON_Parse(input_json) : NULL;
    if (args) {
        cJSON *t = cJSON_GetObjectItem(args, "timeout_ms");
        if (cJSON_IsNumber(t)) timeout_ms = (uint32_t)t->valuedouble;
        cJSON *f = cJSON_GetObjectItem(args, "name_filter");
        if (cJSON_IsString(f) && f->valuestring) {
            strncpy(filter_buf, f->valuestring, sizeof(filter_buf) - 1);
            filter = filter_buf;
        }
        cJSON_Delete(args);
    }
    if (timeout_ms < 1000)  timeout_ms = 1000;
    if (timeout_ms > 10000) timeout_ms = 10000;

    ble_scan_result_t results[16];
    int n = 0;
    esp_err_t err = ble_central_scan(timeout_ms, filter, results, 16, &n);
    if (err != ESP_OK) {
        return build_err(output, output_size, "SCAN_FAILED",
                          "BLE scan returned an error", true);
    }

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", results[i].name);
        char a[18];
        snprintf(a, sizeof(a), "%02X:%02X:%02X:%02X:%02X:%02X",
                 results[i].addr[5], results[i].addr[4], results[i].addr[3],
                 results[i].addr[2], results[i].addr[1], results[i].addr[0]);
        cJSON_AddStringToObject(o, "addr", a);
        cJSON_AddNumberToObject(o, "addr_type", results[i].addr_type);
        cJSON_AddNumberToObject(o, "rssi", results[i].rssi);
        cJSON_AddBoolToObject(o, "connectable", results[i].connectable);
        cJSON *svcs = cJSON_CreateArray();
        for (int j = 0; j < results[i].n_svc_uuids; j++) {
            cJSON_AddItemToArray(svcs,
                cJSON_CreateString(results[i].svc_uuids[j]));
        }
        cJSON_AddItemToObject(o, "services", svcs);
        cJSON_AddItemToArray(arr, o);
    }
    return build_ok(output, output_size, arr);
}

/* ── ble_connect ──────────────────────────────────────────── */

static esp_err_t tool_ble_connect(const char *input_json,
                                   char *output, size_t output_size)
{
    if (!input_json) {
        return build_err(output, output_size, "INVALID_ARG",
                          "addr required", false);
    }
    cJSON *args = cJSON_Parse(input_json);
    if (!args) {
        return build_err(output, output_size, "INVALID_ARG",
                          "bad JSON", false);
    }

    cJSON *a = cJSON_GetObjectItem(args, "addr");
    cJSON *t = cJSON_GetObjectItem(args, "addr_type");

    if (!cJSON_IsString(a) || !a->valuestring) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "addr required (AA:BB:CC:DD:EE:FF)", false);
    }
    uint8_t addr_type = cJSON_IsNumber(t) ? (uint8_t)t->valuedouble : 0;

    unsigned int b[6];
    if (sscanf(a->valuestring, "%x:%x:%x:%x:%x:%x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "addr must be AA:BB:CC:DD:EE:FF", false);
    }
    /* ble_central_connect expects NimBLE-native little-endian order. */
    uint8_t addr_le[6];
    addr_le[0] = (uint8_t)b[5];
    addr_le[1] = (uint8_t)b[4];
    addr_le[2] = (uint8_t)b[3];
    addr_le[3] = (uint8_t)b[2];
    addr_le[4] = (uint8_t)b[1];
    addr_le[5] = (uint8_t)b[0];
    cJSON_Delete(args);

    int sess = -1;
    esp_err_t err = ble_central_connect(addr_le, addr_type, &sess);
    if (err == ESP_ERR_NO_MEM) {
        return build_err(output, output_size, "MAX_CONNS_REACHED",
                          "no free session slot (max 3)", false);
    }
    if (err == ESP_ERR_TIMEOUT) {
        return build_err(output, output_size, "CONN_TIMEOUT",
                          "connection timed out", true);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "PEER_NOT_FOUND",
                          "connect failed", true);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "session_id", sess);
    return build_ok(output, output_size, o);
}

/* ── ble_disconnect ───────────────────────────────────────── */

static esp_err_t tool_ble_disconnect(const char *input_json,
                                      char *output, size_t output_size)
{
    if (!input_json) {
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id required", false);
    }
    cJSON *args = cJSON_Parse(input_json);
    if (!args) {
        return build_err(output, output_size, "INVALID_ARG",
                          "bad JSON", false);
    }
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    if (!cJSON_IsNumber(s)) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id required (integer)", false);
    }
    int session_id = (int)s->valuedouble;
    cJSON_Delete(args);

    esp_err_t err = ble_central_disconnect(session_id);
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_FOUND) {
        return build_err(output, output_size, "INVALID_SESSION",
                          "no such session", false);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "DISCONNECT_FAILED",
                          "disconnect returned error", true);
    }
    return build_ok(output, output_size, NULL);
}

/* ── hex helpers ────────────────────────────────────────── */

static int hex_decode(const char *hex, uint8_t *out, size_t out_sz, size_t *out_len)
{
    if (!hex) return -1;
    size_t hl = strlen(hex);
    if (hl % 2 || hl / 2 > out_sz) return -1;
    for (size_t i = 0; i < hl / 2; i++) {
        unsigned int b;
        if (sscanf(hex + 2*i, "%2x", &b) != 1) return -1;
        out[i] = (uint8_t)b;
    }
    *out_len = hl / 2;
    return 0;
}

static void hex_encode(const uint8_t *in, size_t in_len, char *out)
{
    static const char H[] = "0123456789ABCDEF";
    for (size_t i = 0; i < in_len; i++) {
        out[2*i]   = H[in[i] >> 4];
        out[2*i+1] = H[in[i] & 0xF];
    }
    out[2*in_len] = 0;
}

/* ── ble_list_services ─────────────────────────────────── */

static esp_err_t tool_ble_list_services(const char *input_json,
                                          char *output, size_t output_size)
{
    if (!input_json) return build_err(output, output_size, "INVALID_ARG",
                                       "session_id required", false);
    cJSON *args = cJSON_Parse(input_json);
    if (!args) return build_err(output, output_size, "INVALID_ARG",
                                 "bad JSON", false);
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    if (!cJSON_IsNumber(s)) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id required (integer)", false);
    }
    int session_id = (int)s->valuedouble;
    cJSON_Delete(args);

    ble_svc_descr_t svcs[16];
    int n = 0;
    esp_err_t err = ble_central_list_services(session_id, svcs, 16, &n);
    if (err == ESP_ERR_INVALID_STATE) {
        return build_err(output, output_size, "INVALID_SESSION",
                          "session not active", false);
    }
    if (err == ESP_ERR_TIMEOUT) {
        return build_err(output, output_size, "DISCOVERY_FAILED",
                          "discovery timed out", true);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "DISCOVERY_FAILED",
                          "discovery error", true);
    }
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "uuid", svcs[i].uuid);
        cJSON_AddNumberToObject(o, "handle", svcs[i].handle);
        cJSON_AddNumberToObject(o, "end_handle", svcs[i].end_handle);
        cJSON_AddItemToArray(arr, o);
    }
    return build_ok(output, output_size, arr);
}

/* ── ble_list_chars ───────────────────────────────────── */

#include "host/ble_gatt.h"   /* for BLE_GATT_CHR_PROP_* */

static esp_err_t tool_ble_list_chars(const char *input_json,
                                       char *output, size_t output_size)
{
    if (!input_json) return build_err(output, output_size, "INVALID_ARG",
                                       "session_id and service_uuid required",
                                       false);
    cJSON *args = cJSON_Parse(input_json);
    if (!args) return build_err(output, output_size, "INVALID_ARG",
                                 "bad JSON", false);
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    cJSON *u = cJSON_GetObjectItem(args, "service_uuid");
    if (!cJSON_IsNumber(s) || !cJSON_IsString(u) || !u->valuestring) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id and service_uuid required", false);
    }
    int session_id = (int)s->valuedouble;
    char svc_uuid[64] = {0};
    strncpy(svc_uuid, u->valuestring, sizeof(svc_uuid) - 1);
    cJSON_Delete(args);

    ble_chr_descr_t chrs[16];
    int n = 0;
    esp_err_t err = ble_central_list_chars(session_id, svc_uuid, chrs, 16, &n);
    if (err == ESP_ERR_INVALID_STATE) {
        return build_err(output, output_size, "INVALID_SESSION",
                          "session not active", false);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        return build_err(output, output_size, "SERVICE_NOT_FOUND",
                          "no such service on peer", false);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "DISCOVERY_FAILED",
                          "discovery error", true);
    }
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "uuid", chrs[i].uuid);
        cJSON_AddNumberToObject(o, "val_handle", chrs[i].val_handle);
        cJSON *props = cJSON_CreateArray();
        uint8_t p = chrs[i].properties;
        if (p & BLE_GATT_CHR_PROP_READ)        cJSON_AddItemToArray(props, cJSON_CreateString("read"));
        if (p & BLE_GATT_CHR_PROP_WRITE)       cJSON_AddItemToArray(props, cJSON_CreateString("write"));
        if (p & BLE_GATT_CHR_PROP_WRITE_NO_RSP) cJSON_AddItemToArray(props, cJSON_CreateString("write_no_rsp"));
        if (p & BLE_GATT_CHR_PROP_NOTIFY)      cJSON_AddItemToArray(props, cJSON_CreateString("notify"));
        if (p & BLE_GATT_CHR_PROP_INDICATE)    cJSON_AddItemToArray(props, cJSON_CreateString("indicate"));
        cJSON_AddItemToObject(o, "properties", props);
        cJSON_AddItemToArray(arr, o);
    }
    return build_ok(output, output_size, arr);
}

/* ── ble_read ──────────────────────────────────────────── */

static esp_err_t tool_ble_read(const char *input_json,
                                char *output, size_t output_size)
{
    if (!input_json) return build_err(output, output_size, "INVALID_ARG",
                                       "session_id and chr_uuid required",
                                       false);
    cJSON *args = cJSON_Parse(input_json);
    if (!args) return build_err(output, output_size, "INVALID_ARG",
                                 "bad JSON", false);
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    cJSON *u = cJSON_GetObjectItem(args, "chr_uuid");
    if (!cJSON_IsNumber(s) || !cJSON_IsString(u) || !u->valuestring) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id and chr_uuid required", false);
    }
    int session_id = (int)s->valuedouble;
    char chr_uuid[64] = {0};
    strncpy(chr_uuid, u->valuestring, sizeof(chr_uuid) - 1);
    cJSON_Delete(args);

    uint8_t buf[128];
    size_t len = 0;
    esp_err_t err = ble_central_read(session_id, chr_uuid, buf, sizeof(buf), &len);
    if (err == ESP_ERR_INVALID_STATE) {
        return build_err(output, output_size, "INVALID_SESSION",
                          "session not active", false);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        return build_err(output, output_size, "CHAR_NOT_FOUND",
                          "characteristic not found on peer", false);
    }
    if (err == ESP_ERR_TIMEOUT) {
        return build_err(output, output_size, "READ_TIMEOUT",
                          "read timed out", true);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "ATT_ERROR",
                          "read failed", false);
    }
    char hex[257];
    hex_encode(buf, len, hex);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "hex", hex);
    cJSON_AddNumberToObject(o, "len", (double)len);
    return build_ok(output, output_size, o);
}

/* ── ble_write ─────────────────────────────────────────── */

static esp_err_t tool_ble_write(const char *input_json,
                                 char *output, size_t output_size)
{
    if (!input_json) return build_err(output, output_size, "INVALID_ARG",
                                       "session_id, chr_uuid, hex|text required",
                                       false);
    cJSON *args = cJSON_Parse(input_json);
    if (!args) return build_err(output, output_size, "INVALID_ARG",
                                 "bad JSON", false);
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    cJSON *u = cJSON_GetObjectItem(args, "chr_uuid");
    cJSON *h = cJSON_GetObjectItem(args, "hex");
    cJSON *t = cJSON_GetObjectItem(args, "text");
    if (!cJSON_IsNumber(s) || !cJSON_IsString(u) || !u->valuestring ||
        (!cJSON_IsString(h) && !cJSON_IsString(t))) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id, chr_uuid, and one of hex|text required",
                          false);
    }
    int session_id = (int)s->valuedouble;
    char chr_uuid[64] = {0};
    strncpy(chr_uuid, u->valuestring, sizeof(chr_uuid) - 1);

    uint8_t buf[256];
    size_t len = 0;
    if (cJSON_IsString(h)) {
        if (hex_decode(h->valuestring, buf, sizeof(buf), &len) != 0) {
            cJSON_Delete(args);
            return build_err(output, output_size, "INVALID_ARG",
                              "bad hex (even-length hex chars only)", false);
        }
    } else {
        const char *txt = t->valuestring;
        len = strlen(txt);
        if (len > sizeof(buf)) len = sizeof(buf);
        memcpy(buf, txt, len);
    }
    cJSON_Delete(args);

    esp_err_t err = ble_central_write(session_id, chr_uuid, buf, len);
    if (err == ESP_ERR_INVALID_STATE) {
        return build_err(output, output_size, "INVALID_SESSION",
                          "session not active", false);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        return build_err(output, output_size, "CHAR_NOT_FOUND",
                          "characteristic not found on peer", false);
    }
    if (err == ESP_ERR_TIMEOUT) {
        return build_err(output, output_size, "WRITE_TIMEOUT",
                          "write timed out", true);
    }
    if (err != ESP_OK) {
        return build_err(output, output_size, "ATT_ERROR",
                          "write failed", false);
    }
    return build_ok(output, output_size, NULL);
}

/* ── ble_subscribe ─────────────────────────────────────── */

static esp_err_t tool_ble_subscribe(const char *input_json,
                                      char *output, size_t output_size)
{
    if (!input_json) return build_err(output, output_size, "INVALID_ARG",
                                       "session_id required", false);
    cJSON *args = cJSON_Parse(input_json);
    if (!args) return build_err(output, output_size, "INVALID_ARG",
                                 "bad JSON", false);
    cJSON *s = cJSON_GetObjectItem(args, "session_id");
    cJSON *u = cJSON_GetObjectItem(args, "chr_uuid");
    if (!cJSON_IsNumber(s)) {
        cJSON_Delete(args);
        return build_err(output, output_size, "INVALID_ARG",
                          "session_id required", false);
    }
    int session_id = (int)s->valuedouble;
    /* If chr_uuid provided → subscribe; if absent → drain pending notifs. */
    if (cJSON_IsString(u) && u->valuestring && u->valuestring[0]) {
        char chr_uuid[64] = {0};
        strncpy(chr_uuid, u->valuestring, sizeof(chr_uuid) - 1);
        cJSON_Delete(args);
        esp_err_t err = ble_central_subscribe(session_id, chr_uuid);
        if (err == ESP_ERR_INVALID_STATE) {
            return build_err(output, output_size, "INVALID_SESSION",
                              "session not active", false);
        }
        if (err != ESP_OK) {
            return build_err(output, output_size, "CCCD_NOT_FOUND",
                              "subscribe failed (CCCD write error)", false);
        }
        return build_ok(output, output_size, NULL);
    } else {
        cJSON_Delete(args);
        char drain[768];
        esp_err_t err = ble_central_drain_notifs(session_id, drain, sizeof(drain));
        if (err == ESP_ERR_INVALID_STATE) {
            return build_err(output, output_size, "INVALID_SESSION",
                              "session not active", false);
        }
        if (err != ESP_OK) {
            return build_err(output, output_size, "DRAIN_FAILED",
                              "could not drain notifs", true);
        }
        cJSON *o = cJSON_Parse(drain);
        if (!o) o = cJSON_CreateObject();
        return build_ok(output, output_size, o);
    }
}

/* ── ble_list_bonded ──────────────────────────────────── */

static esp_err_t tool_ble_list_bonded(const char *input_json,
                                       char *output, size_t output_size)
{
    cJSON *args = input_json ? cJSON_Parse(input_json) : NULL;
    /* Optional `delete:"AA:BB:..."` argument unbonds that address first. */
    if (args) {
        cJSON *del = cJSON_GetObjectItem(args, "delete");
        if (cJSON_IsString(del) && del->valuestring) {
            esp_err_t derr = ble_security_delete_bond(del->valuestring);
            if (derr == ESP_ERR_NOT_FOUND) {
                cJSON_Delete(args);
                return build_err(output, output_size, "BOND_NOT_FOUND",
                                  "no bond for that address", false);
            }
            if (derr != ESP_OK) {
                cJSON_Delete(args);
                return build_err(output, output_size, "INTERNAL",
                                  "delete failed", true);
            }
        }
        cJSON_Delete(args);
    }
    ble_bond_info_t bonds[16];
    int n = 0;
    if (ble_security_list_bonds(bonds, 16, &n) != ESP_OK) {
        return build_err(output, output_size, "INTERNAL",
                          "could not list bonds", true);
    }
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "addr", bonds[i].addr_str);
        cJSON_AddNumberToObject(o, "addr_type", bonds[i].addr_type);
        cJSON_AddItemToArray(arr, o);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "bonds", arr);
    cJSON_AddNumberToObject(root, "count", n);
    return build_ok(output, output_size, root);
}

/* ── Registration ─────────────────────────────────────────── */

void ble_tools_register(void)
{
    mimi_tool_t scan = {
        .name = "ble_scan",
        .description =
            "Active-scan nearby BLE devices and return what's advertising. "
            "Use when the user asks to find, list, or discover Bluetooth "
            "devices. Args: timeout_ms (optional, 1000-10000, default 5000), "
            "name_filter (optional substring; case-sensitive). Returns "
            "array of {name, addr, addr_type, rssi, connectable, services}.",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"timeout_ms\":{\"type\":\"integer\","
            "\"description\":\"Scan duration in ms (1000-10000)\","
            "\"minimum\":1000,\"maximum\":10000},"
            "\"name_filter\":{\"type\":\"string\","
            "\"description\":\"Only return devices whose advertised name "
            "contains this substring\"}},"
            "\"required\":[]}",
        .execute = tool_ble_scan,
    };
    if (tool_registry_register(&scan) != ESP_OK) {
        ESP_LOGW(TAG, "register ble_scan failed");
    }

    mimi_tool_t conn = {
        .name = "ble_connect",
        .description =
            "Connect to a BLE peripheral. Returns a session_id used by "
            "subsequent BLE tool calls. Up to 3 concurrent sessions. "
            "Args: addr (required, AA:BB:CC:DD:EE:FF), "
            "addr_type (optional, 0=public 1=random, default 0).",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"addr\":{\"type\":\"string\","
            "\"description\":\"Peer address AA:BB:CC:DD:EE:FF\"},"
            "\"addr_type\":{\"type\":\"integer\","
            "\"description\":\"0=public, 1=random\","
            "\"minimum\":0,\"maximum\":1}},"
            "\"required\":[\"addr\"]}",
        .execute = tool_ble_connect,
    };
    if (tool_registry_register(&conn) != ESP_OK) {
        ESP_LOGW(TAG, "register ble_connect failed");
    }

    mimi_tool_t disc = {
        .name = "ble_disconnect",
        .description =
            "Close a BLE session. Args: session_id (required, integer "
            "returned by ble_connect).",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\","
            "\"description\":\"Session id returned by ble_connect\"}},"
            "\"required\":[\"session_id\"]}",
        .execute = tool_ble_disconnect,
    };
    if (tool_registry_register(&disc) != ESP_OK) {
        ESP_LOGW(TAG, "register ble_disconnect failed");
    }

    mimi_tool_t ls = {
        .name = "ble_list_services",
        .description =
            "List GATT services on a connected BLE peer. Returns array of "
            "{uuid, handle, end_handle}. Args: session_id (required, from "
            "ble_connect).",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\"}},"
            "\"required\":[\"session_id\"]}",
        .execute = tool_ble_list_services,
    };
    if (tool_registry_register(&ls) != ESP_OK)
        ESP_LOGW(TAG, "register ble_list_services failed");

    mimi_tool_t lc = {
        .name = "ble_list_chars",
        .description =
            "List characteristics of a GATT service on a connected peer. "
            "Returns array of {uuid, val_handle, properties[]}. Args: "
            "session_id, service_uuid (canonical lowercase).",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\"},"
            "\"service_uuid\":{\"type\":\"string\"}},"
            "\"required\":[\"session_id\",\"service_uuid\"]}",
        .execute = tool_ble_list_chars,
    };
    if (tool_registry_register(&lc) != ESP_OK)
        ESP_LOGW(TAG, "register ble_list_chars failed");

    mimi_tool_t rd = {
        .name = "ble_read",
        .description =
            "Read a GATT characteristic value. Returns {hex, len}. Args: "
            "session_id, chr_uuid.",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\"},"
            "\"chr_uuid\":{\"type\":\"string\"}},"
            "\"required\":[\"session_id\",\"chr_uuid\"]}",
        .execute = tool_ble_read,
    };
    if (tool_registry_register(&rd) != ESP_OK)
        ESP_LOGW(TAG, "register ble_read failed");

    mimi_tool_t wr = {
        .name = "ble_write",
        .description =
            "Write a GATT characteristic value. Args: session_id, chr_uuid, "
            "and exactly one of hex (e.g. \"33010101\") or text "
            "(\"hello\"). Use hex for binary commands; text for ASCII.",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\"},"
            "\"chr_uuid\":{\"type\":\"string\"},"
            "\"hex\":{\"type\":\"string\"},"
            "\"text\":{\"type\":\"string\"}},"
            "\"required\":[\"session_id\",\"chr_uuid\"]}",
        .execute = tool_ble_write,
    };
    if (tool_registry_register(&wr) != ESP_OK)
        ESP_LOGW(TAG, "register ble_write failed");

    mimi_tool_t sb = {
        .name = "ble_subscribe",
        .description =
            "Subscribe to GATT notifications on a characteristic, or drain "
            "buffered notifications. With chr_uuid → subscribes. Without "
            "chr_uuid → returns events queued since last drain.",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"session_id\":{\"type\":\"integer\"},"
            "\"chr_uuid\":{\"type\":\"string\"}},"
            "\"required\":[\"session_id\"]}",
        .execute = tool_ble_subscribe,
    };
    if (tool_registry_register(&sb) != ESP_OK)
        ESP_LOGW(TAG, "register ble_subscribe failed");

    mimi_tool_t lb = {
        .name = "ble_list_bonded",
        .description =
            "List BLE-bonded peers (paired phones/tablets). Optionally "
            "unbond a specific address by including {\"delete\":"
            "\"AA:BB:CC:DD:EE:FF\"}. Always returns the current bond list.",
        .input_schema_json =
            "{\"type\":\"object\","
            "\"properties\":{"
            "\"delete\":{\"type\":\"string\","
            "\"description\":\"Address to unbond, e.g. AA:BB:CC:DD:EE:FF\"}},"
            "\"required\":[]}",
        .execute = tool_ble_list_bonded,
    };
    if (tool_registry_register(&lb) != ESP_OK)
        ESP_LOGW(TAG, "register ble_list_bonded failed");

    ESP_LOGI(TAG, "registered ble_list_services, ble_list_chars, ble_read, ble_write, ble_subscribe, ble_list_bonded");
}
