#pragma once
#include "esp_err.h"
#include <stddef.h>

/* Read-only agent tool: returns CSI subsystem status JSON. */
esp_err_t tool_csi_status_execute(const char *input_json,
                                   char *output, size_t output_size);

/* Mutating agent tool: configure the CSI subsystem.
 * Input JSON (all fields optional):
 *   {
 *     "mode": "off" | "motion" | "presence" | "stream",
 *     "threshold": <number in [1.5, 10.0]>,
 *     "stream_dest": "<ipv4>:<port>"
 *   }
 * Returns {"ok":true,"applied":"...","status":{...}} on success. */
esp_err_t tool_csi_config_execute(const char *input_json,
                                   char *output, size_t output_size);
