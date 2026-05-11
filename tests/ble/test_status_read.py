"""T4: Unauthenticated BLE client can read the Status characteristic.

Run from /Users/osmanmarks/code/lilyclaw:
    python3 tests/ble/test_status_read.py
"""
import asyncio
import json
from bleak import BleakClient, BleakScanner

STATUS_CHR_UUID = "c1ab0001-face-4c49-9c0e-a12c7de89f00"


async def main():
    target = await BleakScanner.find_device_by_filter(
        lambda d, adv: (d.name or "").startswith("LilyClaw-"), timeout=10.0
    )
    assert target is not None, "LilyClaw not discoverable"
    print(f"Connecting to {target.name} @ {target.address}")

    async with BleakClient(target) as client:
        data = await client.read_gatt_char(STATUS_CHR_UUID)
        text = data.decode("utf-8")
        print("status raw:", text)
        obj = json.loads(text)
        for key in ("fw", "wifi", "heap", "uptime_s", "agent"):
            assert key in obj, f"missing key {key} in status JSON"
        print(f"T4 PASS  fw={obj['fw']} wifi={obj['wifi']} heap={obj['heap']} uptime={obj['uptime_s']}s")


if __name__ == "__main__":
    asyncio.run(main())
