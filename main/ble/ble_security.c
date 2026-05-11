#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_err.h"

#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_sm.h"
#include "host/util/util.h"

#include "telegram/telegram_bot.h"

static const char *TAG = "ble_sec";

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
