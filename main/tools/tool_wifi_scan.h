#pragma once
#include "esp_err.h"
#include <stddef.h>

/* Tool execute signature matches mimi_tool_t.execute. */
esp_err_t tool_wifi_scan_execute(const char *input_json,
                                  char *output, size_t output_size);
