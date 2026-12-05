#!/usr/bin/env python3
"""P2 WMP link acceptance test for the RP2040 <-> fake module pair.

Checks, against a running P2 firmware and a USB-UART adapter connected to
UART1:

  1. HELLO handshake in both directions
  2. SCAN_START -> five SCAN_RESULT frames, last flag set
  3. BIND channel 1 -> ACK success
  4. channel 1 echo through SERIAL_DOWN/SERIAL_UP
  5. module disconnect -> "module lost" within the link timeout
  6. module restart -> "module up" again

The fake module (tools/fake_module.py) is started and stopped by this script.

Usage:
    python tests/usb/test_p2_link.py --adapter COM8
    python tests/usb/test_p2_link.py --adapter COM8 --baud 921600
    python tests/usb/test_p2_link.py --no-fake      # real bridge on UART1

Exit code 0 only when every check passes. In --no-fake mode the disconnect
checks are skipped: the bridge keeps running.
"""

import argparse
import os
import struct
import subprocess
import sys
import threading
import time

import serial
from serial.tools import list_ports

VID = 0x1209
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FAKE_MODULE = os.path.join(ROOT, "tools", "fake_module.py")

CFG_SYNC = b"\xAA\x55"
CFG_GET_INFO = 0x01
CFG_SCAN_START = 0x02
CFG_BIND = 0x03
CFG_ACK = 0x80
CFG_SCAN_RESULT = 0x82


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


class LineStream:
    """Reads lines from a serial port or a subprocess pipe in the background."""

    def __init__(self, read):
        self._read = read
        self.lines = []
        self._lock = threading.Lock()
        self._stop = False
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self):
        buf = b""
        while not self._stop:
            try:
                chunk = self._read()
            except Exception:
                break
            if not chunk:
                continue
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                with self._lock:
                    self.lines.append((time.monotonic(),
                                       line.decode("utf-8", "replace").rstrip("\r")))

    def wait_for(self, needle, timeout, start=0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with self._lock:
                for _, text in self.lines[start:]:
                    if needle in text:
                        return text
            time.sleep(0.05)
        return None

    def close(self):
        self._stop = True
        self._thread.join(1.0)


class FakeModule:
    def __init__(self, adapter, baud):
        cmd = [sys.executable, "-u", FAKE_MODULE, "--port", adapter,
               "--baud", str(baud), "--no-flow"]
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT)
        self.output = LineStream(lambda: self.proc.stdout.read1(4096)
                                 if hasattr(self.proc.stdout, "read1")
                                 else self.proc.stdout.read(4096))

    def stop(self):
        self.output.close()
        if self.proc.poll() is None:
            self.proc.terminate()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=3)
        try:
            self.proc.stdout.close()
        except Exception:
            pass


def find_ports():
    roles = {"config": "WL Config", "log": "WL Log"}
    roles.update({f"ch{i}": f"WL Channel{i}" for i in range(1, 6)})
    found = {}
    for port in list_ports.comports():
        if port.vid != VID:
            continue
        desc = port.description or ""
        for role, prefix in roles.items():
            if desc.startswith(prefix):
                found[role] = port.device
    missing = [role for role in ("config", "log", "ch1") if role not in found]
    if missing:
        raise SystemExit(f"missing RP2040 ports: {missing}; "
                         "run tools/rename_rp2040_ports.ps1")
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--adapter",
                        help="USB-UART adapter COM port (fake-module mode only)")
    parser.add_argument("--baud", type=int, default=921600,
                        help="fake module baud; must match WL_WMP_BAUD (fake mode only)")
    parser.add_argument("--no-fake", action="store_true",
                        help="real bridge on UART1: do not start the PC fake module")
    args = parser.parse_args()

    if not args.no_fake and not args.adapter:
        parser.error("--adapter is required unless --no-fake is given")

    ports = find_ports()
    if args.no_fake:
        print(f"config {ports['config']}, log {ports['log']}, "
              f"channel1 {ports['ch1']}, peer: real bridge")
    else:
        print(f"config {ports['config']}, log {ports['log']}, "
              f"channel1 {ports['ch1']}, adapter {args.adapter} @ {args.baud}")

    checks = []

    def check(name, ok, detail=""):
        checks.append(ok)
        print(f"[{'PASS' if ok else 'FAIL'}] {name}"
              + (f" ({detail})" if detail else ""))

    log_ser = serial.Serial(ports["log"], 115200, timeout=0.1)
    log = LineStream(lambda: log_ser.read(256))

    fake = None
    cfg = None
    ch1 = None
    try:
        if not args.no_fake:
            # Snapshot the log before the module boots: the handshake can
            # finish before the 0.5 s settle below.
            start = len(log.lines)
            fake = FakeModule(args.adapter, args.baud)
            time.sleep(0.5)

            up_line = log.wait_for("module up", 8, start)
            check("RP2040 sees module (module up)", up_line is not None,
                  up_line or "no 'module up' log within 8 s")

            fake_line = fake.output.wait_for("handshake", 3)
            check("fake module sees host HELLO", fake_line is not None,
                  fake_line or "no handshake line")
        else:
            print("bridge mode: fake module disabled; "
                  "scan/bind/echo verify the live link")

        cfg = CfgPort(ports["config"])

        # SCAN_START: 3 s scan, expects five reports and the last flag.
        cfg.send(CFG_SCAN_START, 1, struct.pack(">H", 3000))
        deadline = time.monotonic() + 5
        results = []
        last_seen = False
        while time.monotonic() < deadline:
            frame = cfg.read_frame(deadline)
            if frame is None:
                break
            cmd, seq, data = frame
            if cmd != CFG_SCAN_RESULT:
                continue
            results.append((seq, data))
            # Config SCAN_RESULT: last, MAC(6), rssi, bound, bound_ch, name_len.
            if data and (data[0] & 0x01):
                last_seen = True
                break
        check("scan returns 5 results", len(results) == 5,
              f"{len(results)} results")
        check("scan result carries last flag", last_seen)
        check("scan results echo seq", all(seq == 1 for seq, _ in results))

        # BIND channel 1 to the fake node MAC (config payload: channel + MAC).
        cfg.send(CFG_BIND, 2, bytes([1, 0x02, 0, 0, 0, 0, 1]))
        deadline = time.monotonic() + 3
        ack = None
        while time.monotonic() < deadline:
            frame = cfg.read_frame(deadline)
            if frame is None:
                break
            if frame[0] == CFG_ACK and frame[1] == 2:
                ack = frame
                break
        check("bind ACK success",
              ack is not None and len(ack[2]) >= 2 and ack[2][0] == 0
              and ack[2][1] == CFG_BIND,
              ack[2].hex() if ack else "no ACK")

        # Channel 1 echo through SERIAL_DOWN -> SERIAL_UP.
        ch1 = serial.Serial(ports["ch1"], 115200, timeout=0.1)
        ch1.reset_input_buffer()
        payload = b"WL-P2-LINK-0123456789"
        ch1.write(payload)
        echoed = bytearray()
        deadline = time.monotonic() + 2
        while len(echoed) < len(payload) and time.monotonic() < deadline:
            echoed += ch1.read(len(payload) - len(echoed))
        check("channel 1 echo", bytes(echoed) == payload,
              f"got {bytes(echoed)!r}")

        # Disconnect/reconnect needs a peer we can power off; only the fake
        # module can be stopped from here.
        if fake is not None:
            mark = len(log.lines)
            fake.stop()
            lost_line = log.wait_for("module lost", 4, mark)
            check("link loss detected", lost_line is not None,
                  lost_line or "no 'module lost' log within 4 s")

            mark = len(log.lines)
            time.sleep(0.5)  # let Windows release the adapter port
            fake = FakeModule(args.adapter, args.baud)
            fake.output.wait_for("fake module on", 3)
            up_line = log.wait_for("module up", 8, mark)
            check("link re-established", up_line is not None,
                  up_line or "no 'module up' log within 8 s")
        else:
            print("[SKIP] link loss / re-establish (real bridge stays powered)")
    finally:
        if ch1 is not None:
            ch1.close()
        if cfg is not None:
            cfg.close()
        if fake is not None:
            fake.stop()
        log.close()
        log_ser.close()

    print()
    print(f"{sum(checks)}/{len(checks)} checks passed")
    print("PASS" if all(checks) else "FAIL")
    return 0 if all(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
