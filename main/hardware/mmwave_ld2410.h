#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef enum {
    MMWAVE_TARGET_NONE       = 0,
    MMWAVE_TARGET_MOVING     = 1,
    MMWAVE_TARGET_STATIONARY = 2,
    MMWAVE_TARGET_BOTH       = 3,
} mmwave_target_t;

typedef struct {
    mmwave_target_t target;
    uint16_t        moving_dist_cm;
    uint8_t         moving_energy;
    uint16_t        static_dist_cm;
    uint8_t         static_energy;
    uint16_t        detect_dist_cm;
    uint64_t        frames_rx;
    uint64_t        alerts_sent;
} mmwave_status_t;

esp_err_t   mmwave_init(void);
void        mmwave_get_status(mmwave_status_t *out);
const char *mmwave_target_name(mmwave_target_t t);
size_t      mmwave_status_json(char *out, size_t out_sz);
