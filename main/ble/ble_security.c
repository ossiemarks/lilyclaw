#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_err.h"

#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "host/util/util.h"

#include "telegram/telegram_bot.h"
#include "ble_subsys.h"

static const char *TAG = "ble_sec";

/* Bond-store overflow callback. NimBLE fires this when the bond store can't
 * fit a new entry. We reject the new bond instead of evicting an existing one
 * (the default ble_store_util_status_rr policy would round-robin evict, which
 * an attacker could exploit by spamming pair attempts to push out the user's
 * real phone). */
static int sec_store_status_cb(struct ble_store_status_event *event, void *arg)
{
    switch (event->event_code) {
    case BLE_STORE_EVENT_OVERFLOW:
    case BLE_STORE_EVENT_FULL:
        ESP_LOGW(TAG, "bond store overflow/full; rejecting new bond");
        return BLE_HS_ENOMEM;
    default:
        return 0;
    }
}

void ble_security_register(void)
{
    /* Capabilities: display only (we have no screen — we relay the passkey
     * via Telegram). The phone enters the value. */
    ble_hs_cfg.sm_io_cap          = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding         = 1;
    ble_hs_cfg.sm_mitm            = 1;
    ble_hs_cfg.sm_sc              = 1;
    ble_hs_cfg.sm_our_key_dist    = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist  = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    /* Reject bond-store overflow rather than evicting (anti-spam). */
    ble_hs_cfg.store_status_cb    = sec_store_status_cb;
    ble_hs_cfg.store_status_arg   = NULL;

    ESP_LOGI(TAG, "SMP configured: SC+bonding+MITM, IO_CAP=DISP_ONLY");
}

/* Called from ble_gap.c when GAP forwards BLE_GAP_EVENT_PASSKEY_ACTION. */
int ble_security_on_passkey_action(struct ble_gap_event *event)
{
    if (event->passkey.params.action != BLE_SM_IOACT_DISP) {
        ESP_LOGW(TAG, "unexpected passkey action=%u",
                 (unsigned)event->passkey.params.action);
        return BLE_SM_ERR_AUTHREQ;
    }

    struct ble_sm_io io = {0};
    io.action = BLE_SM_IOACT_DISP;
    uint32_t passkey = esp_random() % 1000000U;
    if (passkey < 100000U) {
        passkey += 100000U;
    }
    io.passkey = passkey;

    /* Format peer address for the Telegram message. */
    struct ble_gap_conn_desc desc;
    char addr_str[18] = "?";
    if (ble_gap_conn_find(event->passkey.conn_handle, &desc) == 0) {
        const uint8_t *a = desc.peer_id_addr.val;
        snprintf(addr_str, sizeof(addr_str),
                 "%02X:%02X:%02X:%02X:%02X:%02X",
                 a[5], a[4], a[3], a[2], a[1], a[0]);
    }

    char msg[192];
    snprintf(msg, sizeof(msg),
             "\xF0\x9F\x94\x90 BLE pair request from %s\nPasskey: %06u\nExpires in 30 s.",
             addr_str, (unsigned)passkey);

    char chat[64] = {0};
    if (telegram_get_owner_chat_id(chat, sizeof(chat)) && chat[0]) {
        esp_err_t terr = telegram_send_message(chat, msg);
        if (terr != ESP_OK) {
            ESP_LOGW(TAG, "Telegram send failed (err=0x%x); passkey on serial only",
                     terr);
        } else {
            ESP_LOGI(TAG, "Telegram passkey notification sent to chat %s", chat);
        }
    } else {
        ESP_LOGW(TAG, "no Telegram chat id; passkey on serial only");
    }

    ESP_LOGI(TAG, "BLE passkey for %s: %06u", addr_str, (unsigned)passkey);

    int rc = ble_sm_inject_io(event->passkey.conn_handle, &io);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_sm_inject_io: %d", rc);
        return rc;
    }
    return 0;
}

/* ── Bond management helpers ────────────────────────────────── */

esp_err_t ble_security_list_bonds(ble_bond_info_t *out, int max, int *n)
{
    if (!out || !n || max <= 0) return ESP_ERR_INVALID_ARG;
    *n = 0;

    int count = 0;
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int rc = ble_store_util_bonded_peers(peers, &count,
                                         CONFIG_BT_NIMBLE_MAX_BONDS);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_store_util_bonded_peers rc=%d", rc);
        return ESP_FAIL;
    }
    int m = count > max ? max : count;
    for (int i = 0; i < m; i++) {
        const uint8_t *a = peers[i].val;
        /* Display order: most-significant byte first (a[5]..a[0]). */
        snprintf(out[i].addr_str, sizeof(out[i].addr_str),
                 "%02X:%02X:%02X:%02X:%02X:%02X",
                 a[5], a[4], a[3], a[2], a[1], a[0]);
        out[i].addr[0] = a[5];
        out[i].addr[1] = a[4];
        out[i].addr[2] = a[3];
        out[i].addr[3] = a[2];
        out[i].addr[4] = a[1];
        out[i].addr[5] = a[0];
        out[i].addr_type = peers[i].type;
    }
    *n = m;
    return ESP_OK;
}

esp_err_t ble_security_delete_bond(const char *addr_str)
{
    if (!addr_str) return ESP_ERR_INVALID_ARG;
    unsigned int b[6];
    if (sscanf(addr_str, "%x:%x:%x:%x:%x:%x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return ESP_ERR_INVALID_ARG;
    }
    /* NimBLE stores addresses little-endian (val[0] = LSB). */
    ble_addr_t ba = { .type = BLE_ADDR_PUBLIC };
    ba.val[0] = (uint8_t)b[5];
    ba.val[1] = (uint8_t)b[4];
    ba.val[2] = (uint8_t)b[3];
    ba.val[3] = (uint8_t)b[2];
    ba.val[4] = (uint8_t)b[1];
    ba.val[5] = (uint8_t)b[0];

    int rc = ble_store_util_delete_peer(&ba);
    if (rc != 0) {
        ba.type = BLE_ADDR_RANDOM;
        rc = ble_store_util_delete_peer(&ba);
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "delete bond %s rc=%d", addr_str, rc);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "Bond deleted: %s", addr_str);
    return ESP_OK;
}
