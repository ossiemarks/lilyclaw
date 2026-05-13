#include "csi.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "telegram/telegram_bot.h"

static const char *TAG = "csi_motion";

#define WINDOW                 64
#define BASELINE_SAMPLES       256
#define ALERT_MIN_INTERVAL_US  (15LL * 1000000)

typedef struct {
    float energies[WINDOW];
    int   widx;
    int   wcount;
    float baseline_var;
    int   baseline_samples;
    double bsum;
    double bsum_sq;
    int64_t last_alert_us;
} mstate_t;

static mstate_t st = {0};

static float sample_energy(const int8_t *data, int len)
{
    double e = 0;
    for (int i = 0; i + 1 < len; i += 2) {
        double ii = (double)data[i];
        double qq = (double)data[i + 1];
        e += ii * ii + qq * qq;
    }
    return (float)e;
}

static float window_variance(void)
{
    if (st.wcount == 0) return 0;
    double sum = 0;
    for (int i = 0; i < st.wcount; i++) sum += st.energies[i];
    double mean = sum / st.wcount;
    double sq = 0;
    for (int i = 0; i < st.wcount; i++) {
        double d = st.energies[i] - mean;
        sq += d * d;
    }
    return (float)(sq / st.wcount);
}

void csi_motion_process(const csi_sample_t *s)
{
    if (!s) return;
    float e = sample_energy(s->data, s->len);
    st.energies[st.widx] = e;
    st.widx = (st.widx + 1) % WINDOW;
    if (st.wcount < WINDOW) st.wcount++;

    if (st.baseline_samples < BASELINE_SAMPLES) {
        st.bsum += e;
        st.bsum_sq += (double)e * e;
        st.baseline_samples++;
        if (st.baseline_samples == BASELINE_SAMPLES) {
            double mean = st.bsum / BASELINE_SAMPLES;
            double var = (st.bsum_sq / BASELINE_SAMPLES) - mean * mean;
            if (var < 1.0) var = 1.0;
            st.baseline_var = (float)var;
            ESP_LOGI(TAG, "baseline learned: var=%.2f", (double)st.baseline_var);
        }
        return;
    }

    float cur = window_variance();
    float thresh = st.baseline_var * csi_get_threshold();
    if (cur < thresh) return;

    int64_t now = esp_timer_get_time();
    if (now - st.last_alert_us < ALERT_MIN_INTERVAL_US) return;
    st.last_alert_us = now;
    csi_motion_record_event();

    char msg[128];
    snprintf(msg, sizeof(msg),
        "Motion detected (CSI variance %.0f vs baseline %.0f, %.1fx)",
        (double)cur, (double)st.baseline_var,
        (double)(cur / st.baseline_var));
    char chat[64] = {0};
    if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0]) {
        telegram_send_message(chat, msg);
    }
    ESP_LOGW(TAG, "%s", msg);
}
