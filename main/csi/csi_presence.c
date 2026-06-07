/* csi_presence.c
 *
 * Presence detection from Wi-Fi CSI. Companion to csi_motion.c — same
 * length-invariant frame-to-frame delta, same asymmetric baseline, but
 * geared toward sustained occupancy rather than punctual motion events.
 *
 * Two complementary signals are fused:
 *
 *   1. Active delta. Inter-frame change averaged over a short window:
 *      catches moving people the same way csi_motion.c does.
 *
 *   2. Channel-state drift. A slowly-tracked per-byte mean of the CSI
 *      buffer ("channel fingerprint"). A stationary human standing in
 *      the room reflects and absorbs RF, so the fingerprint shifts a
 *      few percent vs. an empty-room baseline. The active-delta path
 *      can be near-zero (no movement), but the fingerprint shift
 *      sustains while the person stays.
 *
 * Hysteresis differs from motion: presence requires N sustained active
 * frames before declaring "occupied", and M quiet frames before
 * declaring "vacant", with a cooldown to prevent rapid flapping.
 */

#include "csi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "telegram/telegram_bot.h"

static const char *TAG = "csi_presence";

#define BOOTSTRAP_DELTAS       40         /* ~8s at 5fps */
#define BASELINE_ALPHA_DOWN    0.03f
#define BASELINE_ALPHA_UP      0.003f
#define BASELINE_FLOOR         1.5f

/* Channel-state (mean amplitude per packet) tracking. */
#define FP_BOOTSTRAP           60         /* ~12s at 5fps */
#define FP_ALPHA_QUIET         0.01f      /* slow drift when no motion */
#define FP_DRIFT_THRESHOLD     0.06f      /* 6% mean shift = stationary body */

/* Hysteresis counts. */
#define HYST_TO_OCC            5
#define HYST_TO_VAC            12
#define COOLDOWN_US            (30LL * 1000000)

typedef struct {
    /* Frame-to-frame delta tracking. */
    int8_t  prev[CSI_MAX_LEN];
    int     prev_len;
    float   baseline_delta;
    int     bootstrap_count;
    double  bootstrap_sum;

    /* Per-packet mean amplitude — used for the stationary-body fingerprint
     * detector. We track a single scalar (overall mean of |sample|) rather
     * than a full subcarrier vector, because raw int8 amplitudes vary in
     * length per packet but the *normalised* mean is comparable across
     * any packet size. */
    float   fp_quiet;          /* learned quiet-room fingerprint */
    int     fp_bootstrap;
    double  fp_sum;

    int     active_streak;
    int     quiet_streak;
    bool    occupied;
    int64_t last_transition_us;
} pstate_t;

static pstate_t pst = {0};

static float frame_delta(const int8_t *cur, int cur_len,
                          const int8_t *prev, int prev_len)
{
    int n = cur_len < prev_len ? cur_len : prev_len;
    if (n <= 0) return 0.0f;
    uint32_t sum = 0;
    for (int i = 0; i < n; i++) {
        int d = (int)cur[i] - (int)prev[i];
        if (d < 0) d = -d;
        sum += (uint32_t)d;
    }
    return (float)sum / (float)n;
}

static float mean_abs(const int8_t *d, int len)
{
    if (len <= 0) return 0.0f;
    uint32_t sum = 0;
    for (int i = 0; i < len; i++) {
        int v = d[i];
        if (v < 0) v = -v;
        sum += (uint32_t)v;
    }
    return (float)sum / (float)len;
}

void csi_presence_process(const csi_sample_t *s)
{
    if (!s || s->len <= 0) return;

    int n = s->len < CSI_MAX_LEN ? s->len : CSI_MAX_LEN;

    /* Fingerprint (per-packet mean amplitude). */
    float fp_cur = mean_abs(s->data, n);

    /* First sample: snapshot and exit. */
    if (pst.prev_len == 0) {
        memcpy(pst.prev, s->data, n);
        pst.prev_len = n;
        pst.fp_sum = fp_cur;
        pst.fp_bootstrap = 1;
        return;
    }

    float delta = frame_delta(s->data, s->len, pst.prev, pst.prev_len);
    memcpy(pst.prev, s->data, n);
    pst.prev_len = n;

    /* Bootstrap delta baseline. */
    if (pst.bootstrap_count < BOOTSTRAP_DELTAS) {
        pst.bootstrap_sum += delta;
        pst.bootstrap_count++;
        if (pst.bootstrap_count == BOOTSTRAP_DELTAS) {
            float seed = (float)(pst.bootstrap_sum / BOOTSTRAP_DELTAS);
            if (seed < BASELINE_FLOOR) seed = BASELINE_FLOOR;
            pst.baseline_delta = seed;
            ESP_LOGI(TAG, "delta baseline seeded: %.2f",
                     (double)pst.baseline_delta);
        }
    }

    /* Bootstrap fingerprint (independent counter — needs more samples for
     * stability since it tracks an absolute, not a difference). */
    if (pst.fp_bootstrap < FP_BOOTSTRAP) {
        pst.fp_sum += fp_cur;
        pst.fp_bootstrap++;
        if (pst.fp_bootstrap == FP_BOOTSTRAP) {
            pst.fp_quiet = (float)(pst.fp_sum / FP_BOOTSTRAP);
            ESP_LOGI(TAG, "fingerprint baseline: %.2f", (double)pst.fp_quiet);
        }
    }

    /* Need both baselines before evaluating. */
    if (pst.bootstrap_count < BOOTSTRAP_DELTAS ||
        pst.fp_bootstrap < FP_BOOTSTRAP) {
        return;
    }

    float thresh = pst.baseline_delta * csi_get_threshold();

    /* Same asymmetric EMA as the motion module. */
    if (delta < pst.baseline_delta) {
        pst.baseline_delta += (delta - pst.baseline_delta) * BASELINE_ALPHA_DOWN;
        if (pst.baseline_delta < BASELINE_FLOOR)
            pst.baseline_delta = BASELINE_FLOOR;
    } else if (delta < thresh) {
        pst.baseline_delta += (delta - pst.baseline_delta) * BASELINE_ALPHA_UP;
    }

    /* Stationary-body fingerprint drift. We only adapt the quiet-room
     * fingerprint when both the inter-frame delta is low AND the current
     * fingerprint is close to what we already think is quiet. That way a
     * stationary person who's been there since boot still gets detected
     * once they finally leave and the fingerprint relaxes. */
    bool motion_active = (delta >= thresh);
    float fp_drift = pst.fp_quiet > 0
        ? fabsf(fp_cur - pst.fp_quiet) / pst.fp_quiet
        : 0.0f;
    bool fp_active = (fp_drift > FP_DRIFT_THRESHOLD);

    if (!motion_active && fp_drift < (FP_DRIFT_THRESHOLD * 0.5f)) {
        pst.fp_quiet += (fp_cur - pst.fp_quiet) * FP_ALPHA_QUIET;
    }

    bool active = motion_active || fp_active;

    if (active) {
        if (pst.active_streak < INT32_MAX) pst.active_streak++;
        pst.quiet_streak = 0;
    } else {
        if (pst.quiet_streak < INT32_MAX) pst.quiet_streak++;
        pst.active_streak = 0;
    }

    int64_t now = esp_timer_get_time();
    if (!pst.occupied && pst.active_streak >= HYST_TO_OCC) {
        pst.occupied = true;
        pst.last_transition_us = now;
        csi_presence_set(true);
        char msg[128];
        snprintf(msg, sizeof(msg),
            "Presence: room occupied (Δ=%.1f base=%.1f fp_drift=%.1f%%)",
            (double)delta, (double)pst.baseline_delta,
            (double)(fp_drift * 100.0f));
        char chat[64] = {0};
        if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0])
            telegram_send_message(chat, msg);
        ESP_LOGI(TAG, "%s", msg);
    } else if (pst.occupied && pst.quiet_streak >= HYST_TO_VAC &&
               (now - pst.last_transition_us) > COOLDOWN_US) {
        pst.occupied = false;
        pst.last_transition_us = now;
        csi_presence_set(false);
        char msg[96];
        snprintf(msg, sizeof(msg), "Presence: room vacated");
        char chat[64] = {0};
        if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0])
            telegram_send_message(chat, msg);
        ESP_LOGI(TAG, "%s", msg);
    }
}
