#!/usr/bin/env python3
"""LilyClaw CSI UDP receiver.

Run this on your laptop to capture CSI from STREAM mode:
    python3 tests/csi_receiver.py 5555

Output: one line per packet, CSV: timestamp,rssi,len,iq_hex

On the LilyClaw, set the destination and switch to STREAM:
    csi_stream_dest <your-laptop-IP> 5555
    csi_mode stream
"""
import socket
import struct
import sys
import time

MAGIC = b"\xc5\x01"


def main(port: int = 5555) -> None:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("0.0.0.0", port))
    print(f"CSI listener on UDP {port}", file=sys.stderr)
    last_print = time.time()
    pkts = 0
    last_addr = None
    while True:
        data, addr = s.recvfrom(2048)
        if len(data) < 12 or data[0:2] != MAGIC:
            continue
        # version = data[2]
        length = data[3] | (data[4] << 8)
        rssi = struct.unpack("b", data[5:6])[0]
        ts = struct.unpack("<I", data[6:10])[0]
        iq = data[12:12 + length]
        print(f"{ts},{rssi},{length},{iq.hex()}", flush=True)
        pkts += 1
        last_addr = addr
        now = time.time()
        if now - last_print > 5:
            print(
                f"  [{pkts} packets in last 5s from {last_addr[0] if last_addr else '?'}]",
                file=sys.stderr,
            )
            pkts = 0
            last_print = now


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 5555
    main(port)
