#pragma once

#include "host/ble_uuid.h"

/* Service base: C1AB00??-FACE-4C49-9C0E-A12C7DE89F00
 *
 * BLE_UUID128_INIT takes bytes little-endian (LSB first), so the canonical
 * UUID's last byte appears at position 0 of the macro and the canonical first
 * byte appears at position 15. The variable byte at canonical position 3 (the
 * rightmost nibble of "C1AB00XX") is therefore at little-endian index 12.
 *
 * Char index: 0x00 = service, 0x01 = Status, 0x02 = CLI, 0x03 = Agent. */

#define LILYCLAW_UUID128_INIT(idx) \
    BLE_UUID128_INIT(0x00, 0x9F, 0xE8, 0x7D, 0x2C, 0xA1, 0x0E, 0x9C, \
                     0x49, 0x4C, 0xCE, 0xFA, idx, 0x00, 0xAB, 0xC1)

extern const ble_uuid128_t LILYCLAW_SVC_UUID;
extern const ble_uuid128_t LILYCLAW_STATUS_CHR_UUID;
extern const ble_uuid128_t LILYCLAW_CLI_CHR_UUID;
extern const ble_uuid128_t LILYCLAW_AGENT_CHR_UUID;
