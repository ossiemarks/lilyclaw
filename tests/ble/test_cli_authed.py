"""T6: paired peer can run a CLI command and read the streamed response.

Requires the macOS-side BLE has already paired with LilyClaw (System
Settings -> Bluetooth -> LilyClaw-XXXX -> pair, enter the passkey shown in
Telegram). If not paired, the write will be blocked and the test will
fail with an authentication error - that's expected, not a code bug.

Run only after pairing is complete.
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
        chunks, done = [], asyncio.Event()

        def on_notify(_h, data: bytearray):
            if data == b"\x04":
                done.set()
            else:
                chunks.append(bytes(data).decode("utf-8", errors="replace"))

        await client.start_notify(CLI_CHR_UUID, on_notify)
        await client.write_gatt_char(
            CLI_CHR_UUID, b"wifi_status\n", response=True
        )
        try:
            await asyncio.wait_for(done.wait(), timeout=5.0)
        except asyncio.TimeoutError:
            print("T6 FAIL - no EOT within 5 s")
            raise
        await client.stop_notify(CLI_CHR_UUID)
        body = "\n".join(chunks)
        assert (
            "WiFi connected" in body or "wifi" in body.lower()
        ), f"unexpected response: {body!r}"
        print("T6 PASS\n" + body)


if __name__ == "__main__":
    asyncio.run(main())
