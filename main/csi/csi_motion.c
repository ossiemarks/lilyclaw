/* csi_motion.c
 *
 * Motion detection from Wi-Fi CSI samples.
 *
 * Why the previous (sum-of-energy variance) algorithm silently failed:
 *
 *   1. ESP32 CSI packet length varies (LLTF=64, +HT-LTF=128, +secondary 20MHz
 *      subcarriers up to 384). The old `sum(i*i + q*q)` over the whole buffer
 *      grew roughly with packet length, so window variance was dominated by
 *      which PHY rate the last few frames happened to use, not by channel
 *      changes from motion.
 *
 *   2. The AGC renormalises raw CSI int8 amplitudes per-packet (manu_scale
 *      is false in the radio config). Absolute amplitudes therefore drift
 *      packet-to-packet for reasons unrelated to the environment.
 *
 *   3. The baseline was learned once over the first 256 samples and never
 *      refreshed. At 3-5 fps that is 50-85s of capture. If anyone was in
 *      the room during boot (the actual test condition: three people
 *      walking around) the baseline locks in HIGH and `baseline * 3.0`
 *      becomes unreachable — motion_events stay at 0 forever.
 *
 * Fixes applied:
 *
 *   A. Length-invariant metric. We compare consecutive packets (frame-to-
 *      frame mean absolute delta over min(len_cur, len_prev) bytes). This
 *      cancels both AGC drift and the static channel response, and is
 *      naturally bounded regardless of packet length.
 *
 *   B. Asymmetric baseline. Baseline tracks "delta when the room is quiet"
 *      using an EMA that pulls DOWN freely (alpha_down) but UP slowly
 *      (alpha_up). It cannot be poisoned by motion during bootstrap; it
 *      will converge to the real noise floor within a few minutes even
 *      if motion is present at boot.
 *
 *   C. Sanity floor. Baseline is clamped to a minimum so a near-silent
 *      environment doesn't make every micro-fluctuation read as motion.
 *
 *   D. Hysteresis. Require K consecutive above-threshold samples before
 *      firing. Avoids single-packet glitches (rare PHY oddities, MCS
 *      transitions) being counted as motion events.
 *
 * The `csi_set_threshold(float)` knob retains the same meaning: a
 * multiplier of baseline. Default 3.0, range 1.5..10.0. Lower = more
 * sensitive.
 */

#include "csi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "telegram/telegram_bot.h"
#include "csi/csi_alert.h"

static const char *TAG = "csi_motion";

/* Bootstrap: number of inter-frame deltas to average before the baseline is
 * considered seeded. Short enough to react quickly after a fresh reboot
 * (about 4-6s at 5 fps), and the asymmetric EMA will continue to refine
 * downward as the room quietens. */
#define BOOTSTRAP_DELTAS       24

/* Asymmetric EMA constants (Q16 fixed-point feel, but kept float for
 * clarity — this runs once per RX packet, not in the ISR). */
#define BASELINE_ALPHA_DOWN    0.05f   /* fast pull toward quieter readings */
#define BASELINE_ALPHA_UP      0.005f  /* slow drift up; resists motion poisoning */

/* Floor: raw int8 thermal jitter is ~1-2 LSB. Below this, ratio comparisons
 * blow up. Keeps the threshold sane in an unrealistically quiet room. */
#define BASELINE_FLOOR         1.5f

/* Require K consecutive frames above the threshold to count as motion.
 * At ~5 fps this is ~600ms of sustained channel disturbance. */
#define MOTION_HYSTERESIS      3

/* Minimum gap between two motion alerts. Avoids flooding Telegram. */
#define ALERT_MIN_INTERVAL_US  (15LL * 1000000)

typedef struct {
    /* Previous packet snapshot used to compute inter-frame delta. */
    int8_t  prev[CSI_MAX_LEN];
    int     prev_len;

    /* Baseline (EMA of frame-to-frame delta when quiet). */
    float   baseline;
    int     bootstrap_count;
    double  bootstrap_sum;

    /* Last computed delta — kept as state so the active hysteresis counter
     * can be reset cleanly. */
    float   last_delta;
    int     above_streak;

    int64_t last_alert_us;
} mstate_t;

static mstate_t st = {0};

/* Mean of |cur[i] - prev[i]| over min(len) bytes. Treats the CSI buffer as
 * a flat sequence of int8 components; the I/Q layout is irrelevant for an
 * L1 distance — both halves contribute equally. */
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

void csi_motion_process(const csi_sample_t *s)
{
    if (!s || s->len <= 0) return;

    /* First packet ever: just snapshot, nothing to compare to. */
    if (st.prev_len == 0) {
        int n = s->len < CSI_MAX_LEN ? s->len : CSI_MAX_LEN;
        memcpy(st.prev, s->data, n);
        st.prev_len = n;
        return;
    }

    float delta = frame_delta(s->data, s->len, st.prev, st.prev_len);
    st.last_delta = delta;

    /* Snapshot the current packet for the next comparison BEFORE early
     * returns, otherwise a dropped sample causes a stale prev and a single
     * giant spurious delta later. */
    int n = s->len < CSI_MAX_LEN ? s->len : CSI_MAX_LEN;
    memcpy(st.prev, s->data, n);
    st.prev_len = n;

    /* Bootstrap phase — collect a few seconds of deltas to seed baseline. */
    if (st.bootstrap_count < BOOTSTRAP_DELTAS) {
        st.bootstrap_sum += delta;
        st.bootstrap_count++;
        if (st.bootstrap_count == BOOTSTRAP_DELTAS) {
            float seed = (float)(st.bootstrap_sum / BOOTSTRAP_DELTAS);
            if (seed < BASELINE_FLOOR) seed = BASELINE_FLOOR;
            st.baseline = seed;
            ESP_LOGI(TAG, "baseline seeded from %d deltas: %.2f",
                     BOOTSTRAP_DELTAS, (double)st.baseline);
        }
        return;
    }

    float thresh = st.baseline * csi_get_threshold();

    /* Asymmetric EMA update. Pull DOWN freely toward smaller deltas (the
     * true quiet floor), pull UP slowly so brief motion doesn't poison the
     * baseline. This is the key to recovering even when boot happened
     * during activity. */
    if (delta < st.baseline) {
        st.baseline += (delta - st.baseline) * BASELINE_ALPHA_DOWN;
        if (st.baseline < BASELINE_FLOOR) st.baseline = BASELINE_FLOOR;
    } else if (delta < thresh) {
        /* Above baseline but below threshold — slight increase OK. */
        st.baseline += (delta - st.baseline) * BASELINE_ALPHA_UP;
    }
    /* If delta >= thresh, do not adjust baseline at all (would poison it). */

    if (delta < thresh) {
        st.above_streak = 0;
        return;
    }

    st.above_streak++;
    if (st.above_streak < MOTION_HYSTERESIS) return;

    int64_t now = esp_timer_get_time();
    if (now - st.last_alert_us < ALERT_MIN_INTERVAL_US) {
        /* Still counts as "above" but we won't alert again yet. Hysteresis
         * counter stays elevated so subsequent samples don't re-trigger
         * the streak from zero — they're correctly suppressed by the
         * alert-interval gate alone. */
        return;
    }
    st.last_alert_us = now;
    /* Reset streak after firing so a sustained-motion period generates
     * one event at the alert-interval cadence, not a continuous stream. */
    st.above_streak = 0;

    csi_motion_record_event();

    char msg[176];
    snprintf(msg, sizeof(msg),
        "[%s] Motion (CSI Δ=%.1f vs baseline=%.1f, %.1fx threshold %.1f)",
        csi_node_tag(), (double)delta, (double)st.baseline,
        (double)(st.baseline > 0 ? delta / st.baseline : 0),
        (double)csi_get_threshold());
    char chat[64] = {0};
    if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0]) {
        telegram_send_message(chat, msg);
    }
    ESP_LOGW(TAG, "%s", msg);

    /* Synthetic prompt → agent loop (rate-limited inside csi_alert).
     * The templated Telegram alert above is the guaranteed notification;
     * this is the optional LLM-driven follow-up that may invoke tools. */
    csi_alert_motion_fire(delta, st.baseline, csi_get_threshold());
}
