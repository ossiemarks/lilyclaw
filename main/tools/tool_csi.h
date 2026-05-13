#pragma once
#include "esp_err.h"
#include <stddef.h>

/* Read-only agent tool: returns CSI subsystem status JSON. */
esp_err_t tool_csi_status_execute(const char *input_json,
                                   char *output, size_t output_size);
