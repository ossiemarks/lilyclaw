"""Status notifications: subscribe to Status char, expect at least one
heartbeat notification within 35 seconds.

Run from /Users/osmanmarks/code/lilyclaw:
    python3 tests/ble/test_status_notify.py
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
    print(f"Connecting to {target.name}")

    got_one = asyncio.Event()
    payloads = []

    def on_notify(_handle, data):
        text = data.decode("utf-8", errors="replace")
        try:
            obj = json.loads(text)
            payloads.append(obj)
            print(f"  notify: heap={obj.get('heap')} uptime={obj.get('uptime_s')}s")
            got_one.set()
        except Exception as e:
            print(f"  notify (unparseable): {text!r} err={e}")

    async with BleakClient(target) as client:
        await client.start_notify(STATUS_CHR_UUID, on_notify)
        print("Subscribed; waiting up to 35 s for heartbeat...")
        try:
            await asyncio.wait_for(got_one.wait(), timeout=35.0)
            print("Status-notify PASS")
        except asyncio.TimeoutError:
            print("Status-notify FAIL — no heartbeat received in 35 s")
            raise
        finally:
            await client.stop_notify(STATUS_CHR_UUID)


if __name__ == "__main__":
    asyncio.run(main())
