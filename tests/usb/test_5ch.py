#!/usr/bin/env python3
"""Simultaneous bidirectional test for the 5 WirelessDAPLink channel ports.

P1 firmware loops each channel back (USB CDC OUT -> ring -> USB CDC IN), so a
correct run should echo every byte unchanged on all channels at the same time.

Usage:
    python tests/usb/test_5ch.py
    python tests/usb/test_5ch.py --bytes 8192 --rounds 5 --chunk 256

Exit code 0 only when all channels echo the full payload with no mismatch.
"""

import argparse
import sys
import threading
import time

import serial
from serial.tools import list_ports

VID = 0x1209
CHANNELS = 5


def find_channels():
    found = {}
    for port in list_ports.comports():
        if port.vid != VID:
            continue
        desc = port.description or ""
        for ch in range(1, CHANNELS + 1):
            if desc.startswith(f"WL Channel{ch}"):
                found[ch] = port.device
    missing = [ch for ch in range(1, CHANNELS + 1) if ch not in found]
    if missing:
        raise SystemExit(
            f"missing channel ports: {missing}. "
            "Run tools/rename_rp2040_ports.ps1 first, or check the device."
        )
    return found


def make_payload(channel, size):
    return bytes(((i * 7 + channel * 13) & 0xFF) for i in range(size))


def run_channel(channel, port_name, total, chunk, rounds, barrier, results):
    result = {
        "port": port_name,
        "sent": 0,
        "recv": 0,
        "bytes": 0,
        "seconds": 0.0,
        "mismatch": 0,
        "error": "",
    }
    results[channel] = result

    try:
        ser = serial.Serial(port_name, 115200, timeout=0, write_timeout=2)
    except Exception as exc:  # noqa: BLE001 - report to the caller
        result["error"] = f"open: {exc}"
        return

    try:
        barrier.wait()
        for rnd in range(rounds):
            data = make_payload(channel + rnd, total)
            sent = 0
            received = bytearray()
            started = time.perf_counter()
            deadline = started + max(10.0, total / 2000.0 + 5.0)

            while sent < total or len(received) < total:
                if sent < total:
                    n = ser.write(data[sent:sent + chunk])
                    sent += n or 0

                if len(received) < total:
                    waiting = ser.in_waiting or 0
                    if waiting:
                        take = min(waiting, total - len(received))
                        received += ser.read(take)

                if time.perf_counter() > deadline:
                    break

                if not (ser.in_waiting or 0) and sent >= total:
                    time.sleep(0.001)

            elapsed = time.perf_counter() - started
            result["seconds"] += elapsed
            result["sent"] += sent
            result["recv"] += len(received)
            result["bytes"] += len(received)

            if len(received) != total or received != data:
                result["mismatch"] += 1
    finally:
        ser.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bytes", type=int, default=4096,
                        help="bytes per channel per round (default 4096)")
    parser.add_argument("--rounds", type=int, default=3,
                        help="rounds per channel (default 3)")
    parser.add_argument("--chunk", type=int, default=256,
                        help="write chunk size (default 256)")
    args = parser.parse_args()

    if args.bytes <= 0 or args.rounds <= 0 or args.chunk <= 0:
        raise SystemExit("--bytes, --rounds and --chunk must be positive")

    ports = find_channels()
    for ch in range(1, CHANNELS + 1):
        print(f"channel {ch}: {ports[ch]}")

    results = {}
    barrier = threading.Barrier(CHANNELS)
    threads = []
    started = time.perf_counter()

    for ch in range(1, CHANNELS + 1):
        thread = threading.Thread(
            target=run_channel,
            args=(ch, ports[ch], args.bytes, args.chunk, args.rounds,
                  barrier, results),
            name=f"ch{ch}",
        )
        thread.start()
        threads.append(thread)

    for thread in threads:
        thread.join()

    wall = time.perf_counter() - started

    print()
    print(f"{'ch':>2}  {'port':<8} {'sent':>7} {'recv':>7} "
          f"{'match':>6} {'time':>7} {'KB/s':>8}  error")
    failed = False
    total_bytes = 0

    for ch in range(1, CHANNELS + 1):
        r = results.get(ch)
        if r is None:
            print(f"{ch:>2}  {'?':<8} {'-':>7} {'-':>7} {'no':>6} "
                  f"{'-':>7} {'-':>8}  no result")
            failed = True
            continue

        expected = args.bytes * args.rounds
        ok = (not r["error"] and r["mismatch"] == 0 and
              r["recv"] == expected and r["sent"] == expected)
        if not ok:
            failed = True
        rate = (r["bytes"] / r["seconds"] / 1024.0) if r["seconds"] else 0.0
        total_bytes += r["bytes"]
        print(f"{ch:>2}  {r['port']:<8} {r['sent']:>7} {r['recv']:>7} "
              f"{('yes' if ok else 'no'):>6} {r['seconds']:>6.2f}s "
              f"{rate:>8.1f}  {r['error']}")

    aggregate = (total_bytes / wall / 1024.0) if wall else 0.0
    print()
    print(f"wall {wall:.2f}s, {total_bytes} bytes, aggregate {aggregate:.1f} KB/s")
    print("PASS" if not failed else "FAIL")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
