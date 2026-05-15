#include "csi.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "telegram/telegram_bot.h"

static const char *TAG = "csi_presence";

#define PWINDOW       128
#define PBASELINE     512
#define HYST_TO_OCC   3
#define HYST_TO_VAC   5
#define COOLDOWN_US   (30LL * 1000000)

typedef struct {
    float energies[PWINDOW];
    int   widx;
    int   wcount;
    float baseline_var;
    float baseline_mean;
    int   baseline_samples;
    double bsum;
    double bsum_sq;
    int   active_streak;
    int   quiet_streak;
    bool  occupied;
    int64_t last_transition_us;
} pstate_t;

static pstate_t pst = {0};

static float ps_window_mean(void)
{
    if (pst.wcount == 0) return 0;
    double sum = 0;
    for (int i = 0; i < pst.wcount; i++) sum += pst.energies[i];
    return (float)(sum / pst.wcount);
}

static float ps_energy(const int8_t *d, int len)
{
    double e = 0;
    for (int i = 0; i + 1 < len; i += 2) {
        double ii = (double)d[i];
        double qq = (double)d[i + 1];
        e += ii * ii + qq * qq;
    }
    return (float)e;
}

static float ps_window_var(void)
{
    if (pst.wcount == 0) return 0;
    double sum = 0;
    for (int i = 0; i < pst.wcount; i++) sum += pst.energies[i];
    double mean = sum / pst.wcount;
    double sq = 0;
    for (int i = 0; i < pst.wcount; i++) {
        double d = pst.energies[i] - mean;
        sq += d * d;
    }
    return (float)(sq / pst.wcount);
}

void csi_presence_process(const csi_sample_t *s)
{
    if (!s) return;
    float e = ps_energy(s->data, s->len);
    pst.energies[pst.widx] = e;
    pst.widx = (pst.widx + 1) % PWINDOW;
    if (pst.wcount < PWINDOW) pst.wcount++;

    if (pst.baseline_samples < PBASELINE) {
        pst.bsum += e;
        pst.bsum_sq += (double)e * e;
        pst.baseline_samples++;
        if (pst.baseline_samples == PBASELINE) {
            double mean = pst.bsum / PBASELINE;
            double var = (pst.bsum_sq / PBASELINE) - mean * mean;
            if (var < 1.0) var = 1.0;
            pst.baseline_var = (float)var;
            pst.baseline_mean = (float)mean;
            ESP_LOGI(TAG, "presence baseline: mean=%.0f var=%.2f",
                     (double)pst.baseline_mean, (double)pst.baseline_var);
        }
        return;
    }

    float cur_var = ps_window_var();
    float cur_mean = ps_window_mean();
    float var_thresh = pst.baseline_var * csi_get_threshold();
    /* A stationary body alters the signal floor: a still human reflects/
     * absorbs RF differently than empty space, so the window mean drifts
     * 5-20% from baseline. Variance alone misses this because the human
     * is still — no high-freq fluctuation. Combining both catches moving
     * AND still presence. */
    float mean_drift = fabsf(cur_mean - pst.baseline_mean);
    float mean_drift_thresh = pst.baseline_mean * 0.08f;  /* 8% mean shift */
    bool active = (cur_var > var_thresh) || (mean_drift > mean_drift_thresh);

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
        char msg[96];
        snprintf(msg, sizeof(msg), "Presence: room occupied");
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
