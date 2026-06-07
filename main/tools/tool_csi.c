#include "tool_csi.h"
#include "csi.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

esp_err_t tool_csi_status_execute(const char *input_json,
                                   char *output, size_t output_size)
{
    (void)input_json;
    if (!output || output_size == 0) return ESP_ERR_INVALID_ARG;
    char status[512];
    csi_status_json(status, sizeof(status));
    snprintf(output, output_size, "{\"ok\":true,\"data\":%s}", status);
    return ESP_OK;
}

esp_err_t tool_csi_config_execute(const char *input_json,
                                   char *output, size_t output_size)
{
    if (!output || output_size == 0) return ESP_ERR_INVALID_ARG;

    cJSON *root = input_json ? cJSON_Parse(input_json) : NULL;
    if (!root) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"invalid JSON input\"}");
        return ESP_ERR_INVALID_ARG;
    }

    char applied[192] = "";
    size_t a_off = 0;
    bool any = false;

    /* mode */
    cJSON *jmode = cJSON_GetObjectItem(root, "mode");
    if (cJSON_IsString(jmode) && jmode->valuestring) {
        const char *s = jmode->valuestring;
        csi_mode_t m;
        if      (strcmp(s, "off")      == 0) m = CSI_MODE_OFF;
        else if (strcmp(s, "motion")   == 0) m = CSI_MODE_MOTION;
        else if (strcmp(s, "presence") == 0) m = CSI_MODE_PRESENCE;
        else if (strcmp(s, "stream")   == 0) m = CSI_MODE_STREAM;
        else {
            cJSON_Delete(root);
            snprintf(output, output_size,
                "{\"ok\":false,\"error\":\"invalid mode '%s' (expected off|motion|presence|stream)\"}", s);
            return ESP_ERR_INVALID_ARG;
        }
        if (csi_set_mode(m) == ESP_OK) {
            a_off += snprintf(applied + a_off, sizeof(applied) - a_off,
                              "%smode=%s", any ? "," : "", s);
            any = true;
        }
    }

    /* threshold */
    cJSON *jthr = cJSON_GetObjectItem(root, "threshold");
    if (cJSON_IsNumber(jthr)) {
        float t = (float)jthr->valuedouble;
        esp_err_t err = csi_set_threshold(t);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            snprintf(output, output_size,
                "{\"ok\":false,\"error\":\"threshold %.2f out of range [1.5, 10.0]\"}",
                (double)t);
            return ESP_ERR_INVALID_ARG;
        }
        a_off += snprintf(applied + a_off, sizeof(applied) - a_off,
                          "%sthreshold=%.2f", any ? "," : "", (double)t);
        any = true;
    }

    /* stream_dest as "ip:port" */
    cJSON *jdst = cJSON_GetObjectItem(root, "stream_dest");
    if (cJSON_IsString(jdst) && jdst->valuestring) {
        const char *s = jdst->valuestring;
        const char *colon = strchr(s, ':');
        if (!colon || colon == s) {
            cJSON_Delete(root);
            snprintf(output, output_size,
                "{\"ok\":false,\"error\":\"stream_dest must be 'ip:port'\"}");
            return ESP_ERR_INVALID_ARG;
        }
        char ipbuf[32];
        size_t iplen = (size_t)(colon - s);
        if (iplen >= sizeof(ipbuf)) iplen = sizeof(ipbuf) - 1;
        memcpy(ipbuf, s, iplen);
        ipbuf[iplen] = '\0';
        int port = atoi(colon + 1);
        if (port <= 0 || port > 65535) {
            cJSON_Delete(root);
            snprintf(output, output_size,
                "{\"ok\":false,\"error\":\"invalid port in stream_dest\"}");
            return ESP_ERR_INVALID_ARG;
        }
        if (csi_set_stream_dest(ipbuf, (uint16_t)port) == ESP_OK) {
            a_off += snprintf(applied + a_off, sizeof(applied) - a_off,
                              "%sstream_dest=%s:%d", any ? "," : "", ipbuf, port);
            any = true;
        }
    }

    cJSON_Delete(root);

    if (!any) {
        snprintf(output, output_size,
            "{\"ok\":false,\"error\":\"supply at least one of: mode, threshold, stream_dest\"}");
        return ESP_ERR_INVALID_ARG;
    }

    char status[512];
    csi_status_json(status, sizeof(status));
    snprintf(output, output_size,
             "{\"ok\":true,\"applied\":\"%s\",\"status\":%s}", applied, status);
    return ESP_OK;
}
