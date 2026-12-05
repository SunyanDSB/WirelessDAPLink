#!/usr/bin/env python3
"""Single-channel wireless loopback test (P3).

Sends a deterministic payload through one channel and compares what comes
back. For a real node, jumper its user UART TX to RX (or use a loopback plug)
so SERIAL_UP mirrors SERIAL_DOWN.

The channel must already be bound. Bind it first with the configuration tool
or tools/test_p2_link.py / the fake module.

Usage:
    python tools/loopback.py --port COM51 --bytes 1048576
    python tools/loopback.py --port COM51 --rate-kbps 8 --seconds 600
    python tools/loopback.py --port COM51 --bytes 65536 --chunk 256

Exit code 0 only when every byte comes back unchanged.
"""

import argparse
import sys
import time

import serial


def make_payload(size, seed):
    return bytes(((i * 31 + seed * 17) & 0xFF) for i in range(size))


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True,
                        help="channel CDC port (e.g. COM51)")
    parser.add_argument("--bytes", type=int, default=1024 * 1024,
                        help="payload size (default 1 MiB)")
    parser.add_argument("--chunk", type=int, default=512,
                        help="write chunk (default 512)")
    parser.add_argument("--rate-kbps", type=float, default=0.0,
                        help="throttle to this rate; 0 = as fast as possible")
    parser.add_argument("--seconds", type=float, default=0.0,
                        help="run for this long instead of --bytes")
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    if args.bytes <= 0 or args.chunk <= 0:
        parser.error("--bytes and --chunk must be positive")

    total = args.bytes
    if args.seconds > 0:
        rate = args.rate_kbps * 1024 if args.rate_kbps > 0 else 200 * 1024
        total = int(rate * args.seconds)

    payload = make_payload(total, args.seed)
    ser = serial.Serial(args.port, 115200, timeout=0, write_timeout=2)

    print(f"{args.port}: {total} bytes, chunk {args.chunk}, "
          f"rate {args.rate_kbps or 'max'} KB/s")

    sent = 0
    recv = bytearray()
    start = time.monotonic()
    deadline = start + (args.seconds if args.seconds > 0 else total / 2000.0 + 60)

    try:
        while (sent < total or len(recv) < total) and time.monotonic() < deadline:
            now = time.monotonic()
            if sent < total and (args.rate_kbps <= 0 or
                                 sent <= args.rate_kbps * 1024 * (now - start) +
                                 args.chunk):
                n = ser.write(payload[sent:sent + args.chunk])
                sent += n or 0

            waiting = ser.in_waiting or 0
            if waiting and len(recv) < total:
                recv += ser.read(min(waiting, total - len(recv)))
    finally:
        ser.close()

    elapsed = time.monotonic() - start
    ok = bytes(recv) == payload
    rate = (len(recv) / elapsed / 1024.0) if elapsed else 0.0

    print(f"sent {sent}, recv {len(recv)} in {elapsed:.2f}s ({rate:.1f} KB/s)")
    if not ok:
        mismatch = next((i for i, (a, b) in enumerate(zip(recv, payload))
                         if a != b), min(len(recv), len(payload)))
        print(f"first mismatch at byte {mismatch} "
              f"(len recv {len(recv)}, expected {len(payload)})")
        print("FAIL")
        return 1

    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
