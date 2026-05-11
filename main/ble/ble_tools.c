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

    ESP_LOGI(TAG, "registered: ble_scan, ble_connect, ble_disconnect");
}
