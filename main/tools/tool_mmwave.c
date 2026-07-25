#include "tool_mmwave.h"
#include "hardware/mmwave_ld2410.h"
#include "esp_err.h"
#include <stddef.h>

esp_err_t tool_mmwave_status_execute(const char *input_json, char *output, size_t output_size)
{
    (void)input_json;
    mmwave_status_json(output, output_size);
    return ESP_OK;
}
