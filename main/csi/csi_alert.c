/* csi_alert.c
 *
 * Bridge CSI motion events into the agent loop as synthetic user prompts.
 *
 * Rationale
 * ---------
 * csi_motion.c already fires an immediate templated Telegram alert when
 * motion is detected. That alert is the "guaranteed" notification path
 * (low cost, no LLM, no tools, no network beyond the telegram POST).
 *
 * This module adds a second, optional path: when motion fires we also
 * enqueue a *synthetic* user message onto the inbound message bus. The
 * agent loop picks it up exactly like a Telegram-originated message,
 * calls the LLM, optionally invokes tools (ble_scan, wifi_scan, csi_status,
 * ...), and the resulting assistant text is routed back to Telegram via
 * the normal outbound dispatcher.
 *
 * Why a separate module
 * ---------------------
 *   - Keeps the motion detector (csi_motion.c) free of message-bus and
 *     channel logic.
 *   - Owns the per-board LLM cooldown state in one place so neither the
 *     motion algorithm nor the agent loop has to know about it.
 *   - Easy to expand later (per-channel target list, NVS-tunable
 *     cooldown, etc.) without touching detection.
 *
 * Threading
 * ---------
 * csi_alert_motion_fire() is called from the csi_worker task (stack 8K,
 * prio 5). It only:
 *   1. Checks the cooldown clock (no I/O, no locks beyond a brief
 *      taskENTER_CRITICAL-equivalent via the cooldown timestamp).
 *   2. Allocates a small heap buffer with the synthetic prompt.
 *   3. Calls message_bus_push_inbound() which is a non-blocking xQueueSend
 *      with a 1s timeout. Under normal load the queue has room and the
 *      call returns immediately. If the queue is genuinely full we drop
 *      the synthetic message and log a warning — the immediate templated
 *      Telegram alert is unaffected.
 *
 * No mbedtls, no TLS, no LLM work runs on the csi_worker. The agent loop
 * task (12K stack on core 1) handles all of that, as it already does for
 * Telegram-originated messages.
 *
 * Cooldown
 * --------
 * Sustained motion can fire csi_motion_record_event every ALERT_MIN_INTERVAL_US
 * (15s) — too frequent for an LLM round-trip. We gate LLM dispatch to one
 * per CSI_ALERT_LLM_COOLDOWN_US (60s) of wall-clock time. The immediate
 * templated alert still goes out at the motion detector's natural cadence;
 * only the synthetic-prompt path is rate-limited here.
 */

#include "csi_alert.h"
#include "csi.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "bus/message_bus.h"
#include "telegram/telegram_bot.h"

static const char *TAG = "csi_alert";

/* One LLM-driven reaction per minute. Lower bound is the motion detector's
 * own 15s alert-interval; raising this above 60s is fine, lowering below
 * 30s risks queueing up LLM calls during continuous motion. */
#define CSI_ALERT_LLM_COOLDOWN_US  (60LL * 1000000)

/* Last time we enqueued an LLM dispatch. Single int64_t access is atomic
 * on Xtensa (aligned 64-bit reads are split into two 32-bit ops, but the
 * worst case here is one extra/missed dispatch — acceptable for a
 * cooldown counter, not worth a mutex). */
static int64_t s_last_dispatch_us = 0;

void csi_alert_motion_fire(float delta, float baseline, float threshold_mult)
{
    int64_t now = esp_timer_get_time();
    if (s_last_dispatch_us != 0 &&
        (now - s_last_dispatch_us) < CSI_ALERT_LLM_COOLDOWN_US) {
        /* Within cooldown — the templated alert went out already; we
         * just skip the LLM dispatch. */
        return;
    }

    char owner[64] = {0};
    if (!telegram_get_owner_chat_id(owner, sizeof(owner)) || owner[0] == '\0') {
        ESP_LOGW(TAG, "No owner chat configured; skipping LLM dispatch");
        return;
    }

    /* Synthetic user prompt. Terse to keep token cost low; concrete
     * numbers so the LLM can reason about severity; explicit nudge toward
     * the tools we expect to be useful but not a hard mandate (the LLM
     * is free to just acknowledge if it judges no action is warranted). */
    char *prompt = malloc(384);
    if (!prompt) {
        ESP_LOGW(TAG, "OOM allocating synthetic prompt");
        return;
    }
    float ratio = (baseline > 0.0f) ? (delta / baseline) : 0.0f;
    snprintf(prompt, 384,
        "[csi-motion node %s] Motion detected on this device "
        "(delta=%.1f, baseline=%.1f, %.1fx baseline, threshold=%.1fx). "
        "Briefly decide whether to investigate (e.g. ble_scan, wifi_scan, "
        "csi_status) and reply with a concise summary of what you found "
        "or why no action is needed.",
        csi_node_tag(),
        (double)delta, (double)baseline, (double)ratio,
        (double)threshold_mult);

    mimi_msg_t msg = {0};
    strncpy(msg.channel, MIMI_CHAN_TELEGRAM, sizeof(msg.channel) - 1);
    strncpy(msg.chat_id, owner, sizeof(msg.chat_id) - 1);
    msg.content = prompt;  /* bus takes ownership on success */

    esp_err_t err = message_bus_push_inbound(&msg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "inbound queue full; dropping synthetic prompt");
        free(prompt);
        return;
    }

    s_last_dispatch_us = now;
    ESP_LOGI(TAG, "Synthetic motion prompt enqueued to chat %s "
                  "(delta=%.1f, %.1fx baseline)",
             owner, (double)delta, (double)ratio);
}
