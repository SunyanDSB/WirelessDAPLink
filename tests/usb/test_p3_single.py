#!/usr/bin/env python3
"""P3 single-node acceptance: online check, loopback, drop counter.

Assumes channel N is already bound (pairing is done over the air and cannot be
driven from the PC). The script:

  1. polls GET_STATUS until CH_STATUS_RPT reports the channel online,
  2. sends a deterministic payload through the channel and compares the echo
     (the node's user UART TX/RX must be jumpered),
  3. polls GET_STATUS again and fails if the drop counter increased.

Usage:
    python tests/usb/test_p3_single.py --channel 1
    python tests/usb/test_p3_single.py --channel 1 --rate-kbps 8 --seconds 600
    python tests/usb/test_p3_single.py --channel 1 --bytes 1048576

Exit code 0 only when the link is online, bytes match and drops stay at zero.
"""

import argparse
import struct
import sys
import time

import serial
from serial.tools import list_ports

VID = 0x1209
CFG_SYNC = b"\xAA\x55"
CFG_GET_STATUS = 0x05
CFG_STATUS_RPT = 0x85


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
        self.seq = 0

    def status(self, channel, timeout=1.0):
        self.seq = (self.seq + 1) & 0xFF
        self.ser.write(cfg_frame(CFG_GET_STATUS, self.seq, bytes([channel])))
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            frame = self._next(deadline)
            if frame is None:
                return None
            cmd, _, data = frame
            if cmd == CFG_STATUS_RPT and len(data) >= 11 and data[0] == channel:
                return {
                    "state": data[1],
                    "mac": data[2:8].hex(),
                    "rssi": struct.unpack("b", data[8:9])[0],
                    "drops": (data[9] << 8) | data[10],
                }
        return None

    def _next(self, deadline):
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


def find_config_port():
    for port in list_ports.comports():
        if port.vid == VID and (port.description or "").startswith("WL Config"):
            return port.device
    raise SystemExit("WL Config port not found; run tools/rename_rp2040_ports.ps1")


def find_channel_port(channel):
    for port in list_ports.comports():
        if port.vid == VID and (port.description or "").startswith(
                f"WL Channel{channel}"):
            return port.device
    raise SystemExit(f"WL Channel{channel} port not found")


def make_payload(size, seed):
    return bytes(((i * 31 + seed * 17) & 0xFF) for i in range(size))


def wait_online(cfg, channel, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        st = cfg.status(channel)
        if st is not None and st["state"] == 1:
            return st
        time.sleep(0.2)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--channel", type=int, default=1, choices=range(1, 6))
    parser.add_argument("--bytes", type=int, default=1024 * 1024)
    parser.add_argument("--rate-kbps", type=float, default=0.0)
    parser.add_argument("--seconds", type=float, default=0.0)
    parser.add_argument("--chunk", type=int, default=512)
    parser.add_argument("--online-timeout", type=float, default=10.0)
    args = parser.parse_args()

    cfg = CfgPort(find_config_port())
    port = find_channel_port(args.channel)
    total = args.bytes
    if args.seconds > 0:
        rate = args.rate_kbps * 1024 if args.rate_kbps > 0 else 8192
        total = int(rate * args.seconds)

    print(f"channel {args.channel} on {port}, waiting for online")
    st = wait_online(cfg, args.channel, args.online_timeout)
    if st is None:
        cfg.close()
        print("FAIL: channel never came online")
        return 1
    print(f"online: mac {st['mac']}, rssi {st['rssi']}, drops {st['drops']}")

    payload = make_payload(total, args.channel)
    ser = serial.Serial(port, 115200, timeout=0, write_timeout=2)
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

    st2 = cfg.status(args.channel)
    cfg.close()
    drops_ok = st2 is not None and st2["drops"] == st["drops"]
    if st2 is None:
        print("FAIL: status not readable after transfer")
        return 1
    print(f"drops {st['drops']} -> {st2['drops']}")

    if not ok:
        mismatch = next((i for i, (a, b) in enumerate(zip(recv, payload))
                         if a != b), min(len(recv), len(payload)))
        print(f"first mismatch at byte {mismatch}")
    print("PASS" if ok and drops_ok else "FAIL")
    return 0 if ok and drops_ok else 1


if __name__ == "__main__":
    sys.exit(main())
