#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CSI_MAX_LEN 384

typedef enum {
    CSI_MODE_OFF      = 0,
    CSI_MODE_MOTION   = 1,
    CSI_MODE_PRESENCE = 2,
    CSI_MODE_STREAM   = 3,
} csi_mode_t;

/* CSI sample passed between Wi-Fi RX callback and worker / processors. */
typedef struct {
    int      len;
    int8_t   data[CSI_MAX_LEN];
    int      rssi;
    uint32_t timestamp;
} csi_sample_t;

/* Initialise CSI subsystem. Reads saved mode from NVS, configures the
 * callback, starts the worker task. Idempotent. */
esp_err_t csi_init(void);

/* Change mode at runtime. Persisted to NVS. */
esp_err_t csi_set_mode(csi_mode_t mode);
csi_mode_t csi_get_mode(void);
const char *csi_mode_name(csi_mode_t m);

/* Motion / presence threshold multiplier (default 3.0; range 1.5..10.0).
 * threshold = baseline_variance * multiplier. */
esp_err_t csi_set_threshold(float multiplier);
float     csi_get_threshold(void);

/* UDP stream destination. Stored in NVS. */
esp_err_t csi_set_stream_dest(const char *ip, uint16_t port);
void      csi_get_stream_dest(char *ip_out, size_t ip_sz, uint16_t *port_out);

/* JSON status string. Used by the agent tool and CLI. */
size_t csi_status_json(char *out, size_t out_sz);

/* Short per-board identifier (last 3 octets of the STA MAC, e.g. "A95720").
 * Lets a single chat receiving alerts from multiple nodes tell them apart.
 * Cached after first call; returns a pointer to static storage. */
const char *csi_node_tag(void);

/* Process functions invoked from csi.c worker task. */
void csi_motion_process(const csi_sample_t *s);
void csi_presence_process(const csi_sample_t *s);
void csi_stream_init(const char *ip, uint16_t port);
void csi_stream_send(const csi_sample_t *s);

/* Counter helpers called from sub-modules into the core stats block. */
void csi_motion_record_event(void);
void csi_presence_set(bool occupied);
void csi_stream_count(void);
