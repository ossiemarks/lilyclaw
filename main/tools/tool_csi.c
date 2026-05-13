#include "tool_csi.h"
#include "csi.h"
#include <stdio.h>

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
