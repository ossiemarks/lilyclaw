"""T5: writing to the CLI characteristic without pairing must be rejected.

The CLI char is flagged WRITE_AUTHEN | WRITE_ENC with min_key_size=16, so a
fresh peer (no bond on macOS) attempting a write should receive an ATT error
(typically Insufficient Authentication / Encryption). Bleak surfaces this as
an exception on write_gatt_char().
"""
import asyncio

from bleak import BleakClient, BleakScanner

CLI_CHR_UUID = "c1ab0002-face-4c49-9c0e-a12c7de89f00"


async def main():
    target = await BleakScanner.find_device_by_filter(
        lambda d, adv: (d.name or "").startswith("LilyClaw-"), timeout=10.0
    )
    assert target is not None, "LilyClaw not discoverable"
    async with BleakClient(target) as client:
        print(f"connected to {target.name}")
        try:
            await client.write_gatt_char(
                CLI_CHR_UUID, b"wifi_status\n", response=True
            )
            print("T5 FAIL - write succeeded without pairing")
            raise SystemExit(1)
        except SystemExit:
            raise
        except Exception as e:
            print(f"T5 PASS - write blocked: {type(e).__name__}: {e}")


if __name__ == "__main__":
    asyncio.run(main())
