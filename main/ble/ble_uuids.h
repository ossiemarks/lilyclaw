#pragma once

#include "host/ble_uuid.h"

/* Service base: C1AB????-FACE-4C49-9C0E-A12C7DE89F00
 * Stored little-endian as required by NimBLE's BLE_UUID128_INIT macro
 * (byte 0 of the literal becomes the LSB of the UUID).
 *
 * The variable byte at position 12 of the UUID (the second byte of "C1AB????")
 * indexes the characteristic: 0x00 = service, 0x01 = Status, 0x02 = CLI,
 * 0x03 = Agent. */

#define LILYCLAW_UUID128_INIT(b12) \
    BLE_UUID128_INIT(0x00, 0x9F, 0xE8, 0x7D, 0x2C, 0xA1, 0x0E, 0x9C, \
                     0x49, 0x4C, 0xCE, 0xFA, 0x00, b12, 0xAB, 0xC1)

extern const ble_uuid128_t LILYCLAW_SVC_UUID;
extern const ble_uuid128_t LILYCLAW_STATUS_CHR_UUID;
extern const ble_uuid128_t LILYCLAW_CLI_CHR_UUID;
extern const ble_uuid128_t LILYCLAW_AGENT_CHR_UUID;
