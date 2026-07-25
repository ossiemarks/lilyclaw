/* mmwave_ld2410.c
 *
 * Driver for the HLK-LD2410C 24 GHz mmWave presence sensor.
 *
 * Wiring (UART1, configurable via Kconfig):
 *   Sensor TX  →  ESP32 RX  (CONFIG_MIMI_MMWAVE_UART_RX_GPIO, default GPIO5)
 *   Sensor RX  ←  ESP32 TX  (CONFIG_MIMI_MMWAVE_UART_TX_GPIO, default GPIO4)
 *   VCC 3.3V, GND.
 *
 * Protocol — periodic binary report frame (every ~100ms):
 *   Header : F4 F3 F2 F1
 *   Len    : 2 bytes LE (= 0x0D = 13 for standard report)
 *   Body   :
 *     AA          data_head
 *     state       0=none 1=moving 2=stationary 3=both
 *     mov_lo/hi   moving target distance (cm, LE)
 *     mov_e       moving energy (0-100)
 *     sta_lo/hi   stationary target distance (cm, LE)
 *     sta_e       stationary energy (0-100)
 *     det_lo/hi   detection distance (cm, LE)
 *     55          data_tail
 *     chk         checksum byte (ignored)
 *   End    : F8 F7 F6 F5
 *
 * Alert strategy (mirrors csi_motion.c / csi_alert.c):
 *   - Immediate Telegram alert on presence-state change, gated by
 *     ALERT_MIN_INTERVAL_US (30s) and HYSTERESIS consecutive frames.
 *   - Synthetic LLM prompt pushed to message bus, gated by a 60s cooldown.
 */

#include "mmwave_ld2410.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "telegram/telegram_bot.h"
#include "bus/message_bus.h"
#include "csi/csi.h"   /* csi_node_tag() */

static const char *TAG = "mmwave";

#define UART_NUM          UART_NUM_1
#define UART_BAUD         256000
#define UART_BUF_SIZE     256
#define UART_EVT_QUEUE_LEN 8

#define FRAME_HDR_0  0xF4
#define FRAME_HDR_1  0xF3
#define FRAME_HDR_2  0xF2
#define FRAME_HDR_3  0xF1
#define FRAME_END_0  0xF8
#define FRAME_END_1  0xF7
#define FRAME_END_2  0xF6
#define FRAME_END_3  0xF5
#define FRAME_DATA_HEAD 0xAA
#define FRAME_DATA_TAIL 0x55
#define MAX_DATA_LEN  64    /* guard against corrupt length fields */

/* Require N consecutive frames reporting the same state before we commit
 * a state change.  At ~10 Hz this is ~300ms of stable reading. */
#define HYSTERESIS  3

/* Minimum gap between Telegram alerts (not LLM prompts). */
#define ALERT_MIN_INTERVAL_US  (30LL * 1000000)

/* Minimum gap between LLM synthetic prompts. */
#define LLM_COOLDOWN_US  (60LL * 1000000)

/* ---- shared status (written only by reader task) ---- */
static mmwave_status_t s_status;

/* ---- private state ---- */
static mmwave_target_t s_committed_state = MMWAVE_TARGET_NONE;
static mmwave_target_t s_candidate_state  = MMWAVE_TARGET_NONE;
static int             s_candidate_streak = 0;
static int64_t         s_last_alert_us    = 0;
static int64_t         s_last_llm_us      = 0;

/* ---- frame parser state machine ---- */
typedef enum {
    PS_SYNC0, PS_SYNC1, PS_SYNC2, PS_SYNC3,
    PS_LEN_LO, PS_LEN_HI,
    PS_DATA,
    PS_END0, PS_END1, PS_END2, PS_END3,
} parse_state_t;

static parse_state_t s_ps     = PS_SYNC0;
static uint16_t      s_dlen   = 0;
static uint16_t      s_didx   = 0;
static uint8_t       s_dbuf[MAX_DATA_LEN];

/* ---- helpers ---- */

const char *mmwave_target_name(mmwave_target_t t)
{
    switch (t) {
    case MMWAVE_TARGET_NONE:       return "none";
    case MMWAVE_TARGET_MOVING:     return "moving";
    case MMWAVE_TARGET_STATIONARY: return "stationary";
    case MMWAVE_TARGET_BOTH:       return "both";
    default:                       return "?";
    }
}

void mmwave_get_status(mmwave_status_t *out)
{
    if (out) *out = s_status;
}

size_t mmwave_status_json(char *out, size_t out_sz)
{
    return (size_t)snprintf(out, out_sz,
        "{\"target\":\"%s\","
        "\"moving_dist_cm\":%u,\"moving_energy\":%u,"
        "\"static_dist_cm\":%u,\"static_energy\":%u,"
        "\"detect_dist_cm\":%u,"
        "\"frames_rx\":%llu,\"alerts_sent\":%llu}",
        mmwave_target_name(s_status.target),
        (unsigned)s_status.moving_dist_cm,
        (unsigned)s_status.moving_energy,
        (unsigned)s_status.static_dist_cm,
        (unsigned)s_status.static_energy,
        (unsigned)s_status.detect_dist_cm,
        (unsigned long long)s_status.frames_rx,
        (unsigned long long)s_status.alerts_sent);
}

/* ---- alert dispatch ---- */

static void fire_alert(mmwave_target_t old_state, mmwave_target_t new_state)
{
    int64_t now = esp_timer_get_time();
    if (s_last_alert_us != 0 &&
        (now - s_last_alert_us) < ALERT_MIN_INTERVAL_US) {
        return;
    }
    s_last_alert_us = now;
    s_status.alerts_sent++;

    char msg[256];
    if (new_state == MMWAVE_TARGET_NONE) {
        snprintf(msg, sizeof(msg),
            "[%s] mmWave: area clear (was %s)",
            csi_node_tag(), mmwave_target_name(old_state));
    } else {
        snprintf(msg, sizeof(msg),
            "[%s] mmWave: %s detected — "
            "moving %ucm(e%u) static %ucm(e%u) detect %ucm",
            csi_node_tag(),
            mmwave_target_name(new_state),
            (unsigned)s_status.moving_dist_cm,
            (unsigned)s_status.moving_energy,
            (unsigned)s_status.static_dist_cm,
            (unsigned)s_status.static_energy,
            (unsigned)s_status.detect_dist_cm);
    }

    char chat[64] = {0};
    if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0]) {
        telegram_send_message(chat, msg);
    }
    ESP_LOGW(TAG, "%s", msg);

    /* Synthetic LLM prompt (rate-limited separately) */
    if (s_last_llm_us != 0 &&
        (now - s_last_llm_us) < LLM_COOLDOWN_US) {
        return;
    }

    char owner[64] = {0};
    if (!telegram_get_owner_chat_id(owner, sizeof(owner)) || !owner[0]) return;

    char *prompt = malloc(384);
    if (!prompt) return;

    if (new_state == MMWAVE_TARGET_NONE) {
        snprintf(prompt, 384,
            "[mmwave node %s] Area is now clear (previous state: %s). "
            "Acknowledge briefly.",
            csi_node_tag(), mmwave_target_name(old_state));
    } else {
        snprintf(prompt, 384,
            "[mmwave node %s] Presence detected: %s. "
            "Moving target %ucm (energy %u%%), "
            "stationary target %ucm (energy %u%%). "
            "Decide whether to investigate and reply concisely.",
            csi_node_tag(),
            mmwave_target_name(new_state),
            (unsigned)s_status.moving_dist_cm,
            (unsigned)s_status.moving_energy,
            (unsigned)s_status.static_dist_cm,
            (unsigned)s_status.static_energy);
    }

    mimi_msg_t bus_msg = {0};
    strncpy(bus_msg.channel, MIMI_CHAN_TELEGRAM, sizeof(bus_msg.channel) - 1);
    strncpy(bus_msg.chat_id, owner, sizeof(bus_msg.chat_id) - 1);
    bus_msg.content = prompt;

    if (message_bus_push_inbound(&bus_msg) != ESP_OK) {
        ESP_LOGW(TAG, "inbound queue full; dropping LLM prompt");
        free(prompt);
        return;
    }
    s_last_llm_us = now;
}

/* ---- frame processing ---- */

static void process_frame(const uint8_t *data, uint16_t dlen)
{
    /* Minimum body: AA state mov_lo mov_hi mov_e sta_lo sta_hi sta_e det_lo det_hi 55 chk = 12 bytes */
    if (dlen < 12) return;
    if (data[0] != FRAME_DATA_HEAD) return;
    if (data[dlen - 2] != FRAME_DATA_TAIL) return;

    uint8_t state     = data[1];
    uint16_t mov_dist = (uint16_t)(data[2] | (data[3] << 8));
    uint8_t  mov_e    = data[4];
    uint16_t sta_dist = (uint16_t)(data[5] | (data[6] << 8));
    uint8_t  sta_e    = data[7];
    uint16_t det_dist = (uint16_t)(data[8] | (data[9] << 8));

    if (state > 3) return;   /* corrupt frame */

    s_status.frames_rx++;
    s_status.target          = (mmwave_target_t)state;
    s_status.moving_dist_cm  = mov_dist;
    s_status.moving_energy   = mov_e;
    s_status.static_dist_cm  = sta_dist;
    s_status.static_energy   = sta_e;
    s_status.detect_dist_cm  = det_dist;

    /* Hysteresis state machine */
    mmwave_target_t new_state = (mmwave_target_t)state;
    if (new_state == s_candidate_state) {
        s_candidate_streak++;
    } else {
        s_candidate_state  = new_state;
        s_candidate_streak = 1;
    }

    if (s_candidate_streak >= HYSTERESIS &&
        s_candidate_state != s_committed_state) {
        mmwave_target_t old = s_committed_state;
        s_committed_state   = s_candidate_state;
        fire_alert(old, s_committed_state);
    }
}

/* ---- parser byte feed ---- */

static void feed_byte(uint8_t b)
{
    switch (s_ps) {
    case PS_SYNC0: s_ps = (b == FRAME_HDR_0) ? PS_SYNC1 : PS_SYNC0; break;
    case PS_SYNC1: s_ps = (b == FRAME_HDR_1) ? PS_SYNC2 : PS_SYNC0; break;
    case PS_SYNC2: s_ps = (b == FRAME_HDR_2) ? PS_SYNC3 : PS_SYNC0; break;
    case PS_SYNC3: s_ps = (b == FRAME_HDR_3) ? PS_LEN_LO : PS_SYNC0; break;

    case PS_LEN_LO:
        s_dlen = b;
        s_ps   = PS_LEN_HI;
        break;
    case PS_LEN_HI:
        s_dlen |= (uint16_t)(b << 8);
        if (s_dlen == 0 || s_dlen > MAX_DATA_LEN) {
            s_ps = PS_SYNC0;  /* corrupt length */
        } else {
            s_didx = 0;
            s_ps   = PS_DATA;
        }
        break;

    case PS_DATA:
        s_dbuf[s_didx++] = b;
        if (s_didx >= s_dlen) s_ps = PS_END0;
        break;

    case PS_END0: s_ps = (b == FRAME_END_0) ? PS_END1 : PS_SYNC0; break;
    case PS_END1: s_ps = (b == FRAME_END_1) ? PS_END2 : PS_SYNC0; break;
    case PS_END2: s_ps = (b == FRAME_END_2) ? PS_END3 : PS_SYNC0; break;
    case PS_END3:
        s_ps = PS_SYNC0;
        if (b == FRAME_END_3) process_frame(s_dbuf, s_dlen);
        break;
    }
}

/* ---- reader task ---- */

static void mmwave_reader_task(void *arg)
{
    (void)arg;
    uint8_t buf[64];
    for (;;) {
        int n = uart_read_bytes(UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(200));
        for (int i = 0; i < n; i++) feed_byte(buf[i]);
    }
}

/* ---- public init ---- */

esp_err_t mmwave_init(void)
{
    uart_config_t cfg = {
        .baud_rate  = UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM,
        CONFIG_MIMI_MMWAVE_UART_TX_GPIO,
        CONFIG_MIMI_MMWAVE_UART_RX_GPIO,
        UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM, UART_BUF_SIZE * 2, 0,
                                        UART_EVT_QUEUE_LEN, NULL, 0));

    memset(&s_status, 0, sizeof(s_status));

    BaseType_t ok = xTaskCreate(mmwave_reader_task, "mmwave", 3072, NULL, 4, NULL);
    if (ok != pdPASS) {
        uart_driver_delete(UART_NUM);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "LD2410C ready — UART%d TX=%d RX=%d baud=%d",
             UART_NUM,
             CONFIG_MIMI_MMWAVE_UART_TX_GPIO,
             CONFIG_MIMI_MMWAVE_UART_RX_GPIO,
             UART_BAUD);
    return ESP_OK;
}
