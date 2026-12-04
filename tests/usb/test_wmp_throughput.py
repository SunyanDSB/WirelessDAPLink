#!/usr/bin/env python3
"""WMP throughput test: five channels at 2-3x the P3 design target.

Binds channels 1..5 to the bridge's loopback fake nodes, then has every
channel continuously write and read back a deterministic payload at a set
rate. Defaults: 20 KB/s per channel (2.5x the 8 KB/s design target), 5
channels = 100 KB/s payload, i.e. about 200 KB/s on the 3 Mbit/s UART for
both directions plus frame overhead.

The bridge must be running the P2 loopback firmware.

Usage:
    python tests/usb/test_wmp_throughput.py
    python tests/usb/test_wmp_throughput.py --rate-kbps 24 --seconds 15
    python tests/usb/test_wmp_throughput.py --channels 1 --rate-kbps 100

Exit code 0 only when every channel echoes all its bytes unchanged.
"""

import argparse
import struct
import sys
import threading
import time

import serial
from serial.tools import list_ports

VID = 0x1209
CFG_SYNC = b"\xAA\x55"
CFG_BIND = 0x03
CFG_ACK = 0x80


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def cfg_frame(cmd, seq, data=b""):
    body = bytearray(CFG_SYNC)
    body += bytes([cmd, seq])
    body += struct.pack(">H", len(data))
    body += data
    return bytes(body) + struct.pack(">H", crc16(body))


class CfgPort:
    def __init__(self, port):
        self.ser = serial.Serial(port, 115200, timeout=0.05)
        self.buf = bytearray()

    def send(self, cmd, seq, data=b""):
        self.ser.write(cfg_frame(cmd, seq, data))
        self.ser.flush()

    def read_frame(self, deadline):
        while True:
            while True:
                i = self.buf.find(CFG_SYNC)
                if i < 0:
                    if self.buf[-1:] == b"\xAA":
                        del self.buf[:-1]
                    else:
                        self.buf.clear()
                    break
                if i:
                    del self.buf[:i]
                if len(self.buf) < 6:
                    break
                length = struct.unpack_from(">H", self.buf, 4)[0]
                total = 6 + length + 2
                if len(self.buf) < total:
                    break
                wire = struct.unpack_from(">H", self.buf, 6 + length)[0]
                if crc16(self.buf[:6 + length]) != wire:
                    del self.buf[0]
                    continue
                cmd, seq = self.buf[2], self.buf[3]
                data = bytes(self.buf[6:6 + length])
                del self.buf[:total]
                return cmd, seq, data
            if time.monotonic() > deadline:
                return None
            self.buf += self.ser.read(256)

    def close(self):
        self.ser.close()


def find_ports():
    roles = {"config": "WL Config"}
    roles.update({f"ch{i}": f"WL Channel{i}" for i in range(1, 6)})
    found = {}
    for port in list_ports.comports():
        if port.vid != VID:
            continue
        desc = port.description or ""
        for role, prefix in roles.items():
            if desc.startswith(prefix):
                found[role] = port.device
    missing = [role for role in ("config", "ch1") if role not in found]
    if missing:
        raise SystemExit(f"missing RP2040 ports: {missing}; "
                         "run tools/rename_rp2040_ports.ps1")
    return found


def bind_channels(cfg, channels):
    for ch in range(1, channels + 1):
        frame = bytes([ch, 6, 0x02, 0x00, 0x00, 0x00, 0x00, ch])
        cfg.send(CFG_BIND, ch, frame)
        deadline = time.monotonic() + 2
        ok = False
        while time.monotonic() < deadline:
            got = cfg.read_frame(deadline)
            if got is None:
                break
            cmd, seq, data = got
            if cmd == CFG_ACK and seq == ch:
                ok = len(data) >= 2 and data[0] == 0 and data[1] == CFG_BIND
                break
        if not ok:
            raise SystemExit(f"bind channel {ch} failed")
        print(f"bind ch{ch}: ok")


def make_payload(channel, total):
    return bytes(((i * 13 + channel * 7) & 0xFF) for i in range(total))


def worker(ch, ser, expected, rate, chunk, barrier, out):
    total = len(expected)
    recv = bytearray()
    sent = 0
    result = {"sent": 0, "recv": 0, "seconds": 0.0, "mismatch": 0,
              "error": ""}
    out[ch] = result

    try:
        barrier.wait(timeout=5)
    except threading.BrokenBarrierError:
        result["error"] = "barrier timeout"
        return

    start = time.monotonic()
    deadline = start + total / float(rate) + 5.0

    try:
        while (sent < total or len(recv) < total) and time.monotonic() < deadline:
            now = time.monotonic()
            if sent < total and sent <= rate * (now - start) + chunk:
                n = ser.write(expected[sent:sent + chunk])
                sent += n or 0

            waiting = ser.in_waiting or 0
            if waiting and len(recv) < total:
                recv += ser.read(min(waiting, total - len(recv)))

            if sent >= total and not waiting:
                time.sleep(0.001)
    except Exception as exc:  # noqa: BLE001
        result["error"] = str(exc)

    result["seconds"] = time.monotonic() - start
    result["sent"] = sent
    result["recv"] = len(recv)
    if bytes(recv) != expected:
        result["mismatch"] = 1


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--channels", type=int, default=5, choices=range(1, 6))
    parser.add_argument("--rate-kbps", type=float, default=20.0,
                        help="payload KB/s per channel (default 20 = 2.5x design)")
    parser.add_argument("--seconds", type=float, default=10.0,
                        help="test duration in seconds (default 10)")
    parser.add_argument("--chunk", type=int, default=512,
                        help="write chunk size (default 512)")
    args = parser.parse_args()

    if args.rate_kbps <= 0 or args.seconds <= 0 or args.chunk <= 0:
        parser.error("rate, seconds and chunk must be positive")

    ports = find_ports()
    cfg = CfgPort(ports["config"])
    try:
        bind_channels(cfg, args.channels)
    finally:
        cfg.close()

    total = int(args.rate_kbps * 1024 * args.seconds)
    rate = args.rate_kbps * 1024
    print(f"{args.channels} channels x {args.rate_kbps:.1f} KB/s "
          f"for {args.seconds:.0f}s ({total} bytes/channel, {total * args.channels} total)")

    sers = {}
    for ch in range(1, args.channels + 1):
        sers[ch] = serial.Serial(ports[f"ch{ch}"], 115200, timeout=0,
                                 write_timeout=2)

    barrier = threading.Barrier(args.channels)
    out = {}
    threads = []
    started = time.monotonic()
    for ch in range(1, args.channels + 1):
        t = threading.Thread(target=worker,
                             args=(ch, sers[ch], make_payload(ch, total), rate,
                                   args.chunk, barrier, out),
                             name=f"ch{ch}")
        t.start()
        threads.append(t)

    for t in threads:
        t.join()
    wall = time.monotonic() - started

    for ch in range(1, args.channels + 1):
        sers[ch].close()

    print()
    print(f"{'ch':>2} {'sent':>9} {'recv':>9} {'KB/s':>8} {'match':>6}  error")
    failed = False
    total_recv = 0
    for ch in range(1, args.channels + 1):
        r = out.get(ch)
        if r is None:
            print(f"{ch:>2} {'?':>9} {'?':>9} {'?':>8} {'no':>6}  no result")
            failed = True
            continue
        ok = (not r["error"] and r["recv"] == total and r["sent"] == total
              and r["mismatch"] == 0)
        if not ok:
            failed = True
        total_recv += r["recv"]
        rate_kbps = (r["recv"] / r["seconds"] / 1024.0) if r["seconds"] else 0.0
        print(f"{ch:>2} {r['sent']:>9} {r['recv']:>9} {rate_kbps:>8.1f} "
              f"{('yes' if ok else 'no'):>6}  {r['error']}")

    aggregate = (total_recv / wall / 1024.0) if wall else 0.0
    uart_load = (aggregate * 2 * 1.024) # payload x 2 directions + ~2.4% frames
    print()
    print(f"wall {wall:.2f}s, {total_recv} bytes, aggregate {aggregate:.1f} KB/s payload")
    print(f"estimated UART load {uart_load:.0f} KB/s of ~293 KB/s at 3 Mbit/s")
    print("PASS" if not failed else "FAIL")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
