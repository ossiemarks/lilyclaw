"""T1: LilyClaw is discoverable with the custom service UUID in scan response.

Run from /Users/osmanmarks/code/lilyclaw:
    python3 tests/ble/test_advertising.py
"""
import asyncio
from bleak import BleakScanner

LILYCLAW_SVC_UUID = "c1ab0000-face-4c49-9c0e-a12c7de89f00"


async def main():
    print("Scanning 8 s for LilyClaw...")
    found = []
    devices = await BleakScanner.discover(timeout=8.0, return_adv=True)
    for addr, (device, adv) in devices.items():
        name = device.name or adv.local_name or ""
        if name.startswith("LilyClaw-"):
            uuids = [u.lower() for u in (adv.service_uuids or [])]
            found.append((name, addr, adv.rssi, uuids))
    assert found, "No LilyClaw-* device discovered"
    for name, addr, rssi, uuids in found:
        print(f"  {name} @ {addr} ({rssi} dBm) services={uuids}")
        assert LILYCLAW_SVC_UUID in uuids, \
            f"Service UUID {LILYCLAW_SVC_UUID} not advertised by {name}"
    print("T1 PASS")


if __name__ == "__main__":
    asyncio.run(main())
