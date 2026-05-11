"""T7: paired peer writes an Agent prompt, gets a streamed reply.

Requires a previously bonded peer (see SMP pairing tests). Runs against a
live LilyClaw advertising over BLE. Bleak transparently re-establishes the
encrypted link if the OS keystore still has the bond record.
"""
import asyncio
from bleak import BleakClient, BleakScanner

AGENT_CHR_UUID = "c1ab0003-face-4c49-9c0e-a12c7de89f00"


async def main():
    target = await BleakScanner.find_device_by_filter(
        lambda d, adv: (d.name or "").startswith("LilyClaw-"), timeout=10.0
    )
    if target is None:
        print("T7 FAIL — no LilyClaw advertiser found in 10s")
        return

    async with BleakClient(target) as client:
        chunks, done = [], asyncio.Event()

        def on_notify(_h, data: bytearray):
            if data == b"\x04":
                done.set()
            else:
                chunks.append(bytes(data).decode("utf-8", errors="replace"))

        await client.start_notify(AGENT_CHR_UUID, on_notify)
        await client.write_gatt_char(
            AGENT_CHR_UUID,
            b"In one short sentence: what is your name?",
            response=True,
        )

        try:
            await asyncio.wait_for(done.wait(), timeout=30.0)
        except asyncio.TimeoutError:
            print(f"T7 FAIL — no EOT in 30s. Partial: {''.join(chunks)!r}")
            raise

        await client.stop_notify(AGENT_CHR_UUID)

        body = "".join(chunks)
        assert len(body) > 5, f"empty reply: {body!r}"
        print(f"T7 PASS\n  reply: {body}")


if __name__ == "__main__":
    asyncio.run(main())
