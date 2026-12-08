#!/usr/bin/env python3
"""P5 node DAP command layer: offline acceptance over the node console.

Drives the raw CMSIS-DAP path (`swd dap ...`) so the command layer is tested
without the RP2040/WMP transport. The node must have a target wired on
SWDIO/SWCLK and the console reachable over UART.

Checks:
  1. ID_DAP_Info (capabilities, packet count/size),
  2. DAP_Connect + DP IDCODE read through DAP_Transfer,
  3. AP CSW/TAR setup and DAP_TransferBlock read of the flash vector table,
  4. SRAM write + readback through DAP_TransferBlock,
  5. unsupported command answers 0xFF.

Usage:
    python tests/usb/test_p5_dap_node.py --port /dev/ttyUSB0
    python tests/usb/test_p5_dap_node.py --port COM26 --clock 1000000

Exit code 0 only when every check passes.
"""

import argparse
import re
import sys
import time

import serial

RSP_RE = re.compile(rb"rsp (\d+):((?: [0-9a-f]{2})*)\r?\n")


def hex_bytes(values):
    return " ".join("%02x" % v for v in values)


class NodeConsole:
    def __init__(self, port, baud):
        self.ser = serial.Serial(port, baud, timeout=0.1)
        self.buf = b""

    def close(self):
        self.ser.close()

    def _pump(self, deadline):
        while time.time() < deadline:
            chunk = self.ser.read(256)
            if chunk:
                self.buf += chunk
            if b"swd>" in self.buf[-16:]:
                return True
        return False

    def sync(self, timeout=5.0):
        """Get a fresh prompt by sending an empty line, then drain it."""
        self.ser.write(b"\n")
        if not self._pump(time.time() + timeout):
            raise TimeoutError("console prompt not seen")
        self.buf = b""
        return True

    def run(self, command, timeout=10.0):
        """Send one command and return the response packet bytes."""
        self.ser.write(command.encode() + b"\n")
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.buf += self.ser.read(256)
            match = RSP_RE.search(self.buf)
            if match:
                data = bytes(int(b, 16) for b in match.group(2).split())
                self.buf = self.buf[match.end():]
                return data
            if b"no response" in self.buf:
                self.buf = b""
                return b""
        raise TimeoutError("no DAP response to %r" % command)

    def raw_echo(self, command, pattern, timeout=5.0):
        self.ser.write(command.encode() + b"\n")
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.buf += self.ser.read(256)
            if pattern in self.buf:
                self.buf = b""
                return True
        raise TimeoutError("pattern %r not seen after %r" % (pattern, command))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--clock", type=int, default=1000000)
    parser.add_argument("--flash-base", type=lambda v: int(v, 0),
                        default=0x08000000)
    parser.add_argument("--sram-base", type=lambda v: int(v, 0),
                        default=0x20000000)
    args = parser.parse_args()

    failures = []
    checks = 0

    def check(name, ok, detail=""):
        nonlocal checks
        checks += 1
        if not ok:
            failures.append(name)
            print("FAIL %-34s %s" % (name, detail))
        else:
            print("ok   %-34s %s" % (name, detail))

    console = NodeConsole(args.port, args.baud)
    try:
        time.sleep(0.3)
        console.sync(8.0)

        console.raw_echo("swd clock %d" % args.clock, b"clock")
        console.raw_echo("swd idcode", b"IDCODE 0x")

        rsp = console.run("swd dap 00 f0")
        check("info capabilities", rsp == bytes([0x00, 0x01, 0x01]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 00 fe")
        check("info packet size", rsp == bytes([0x00, 0x02, 0x40, 0x00]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 00 fd")
        check("info packet count", rsp == bytes([0x00, 0x01, 0x01]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 02 01")
        check("connect SWD", rsp == bytes([0x02, 0x01]), hex_bytes(rsp))

        # DP IDCODE: request 0x02 (RnW, A=0).
        rsp = console.run("swd dap 05 00 01 02")
        ok = len(rsp) == 7 and rsp[0] == 0x05 and rsp[1] == 1 and rsp[2] == 0x02
        idcode = int.from_bytes(rsp[3:7], "little") if ok else 0
        check("transfer read IDCODE", ok and idcode != 0,
              "0x%08X" % idcode)

        # AP CSW = 0x00000052 (32-bit, auto-increment).
        rsp = console.run("swd dap 05 00 01 01 52 00 00 00")
        check("ap write CSW", rsp == bytes([0x05, 0x01, 0x01]),
              hex_bytes(rsp))

        # AP TAR = flash base.
        tar = bytes([0x05, 0x00, 0x01, 0x05]) + \
            args.flash_base.to_bytes(4, "little")
        rsp = console.run("swd dap " + hex_bytes(tar))
        check("ap write TAR", rsp == bytes([0x05, 0x01, 0x05]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 06 00 04 00 03")
        ok = (len(rsp) == 20 and rsp[0] == 0x06 and rsp[1] == 0x01 and
              rsp[2:4] == bytes([0x04, 0x00]))
        sp = int.from_bytes(rsp[4:8], "little") if ok else 0
        entry = int.from_bytes(rsp[8:12], "little") if ok else 0
        check("block read vectors",
              ok and 0x20000000 <= sp < 0x20080000 and (sp & 3) == 0
              and (entry & 0xFF000000) in (0x08000000, 0x00000000),
              "sp 0x%08X entry 0x%08X" % (sp, entry))

        # Two consecutive 4-word blocks must continue where the previous one
        # stopped (the AP read pipeline carries one word across calls).
        console.run("swd dap " + hex_bytes(tar))
        whole = console.run("swd dap 06 00 08 00 03")
        console.run("swd dap " + hex_bytes(tar))
        first = console.run("swd dap 06 00 04 00 03")
        second = console.run("swd dap 06 00 04 00 03")
        ok = (len(whole) == 36 and len(first) == 20 and len(second) == 20 and
              whole[1] == 0x01 and first[1] == 0x01 and second[1] == 0x01 and
              whole[4:] == first[4:] + second[4:])
        check("block read chunks", ok,
              "%s / %s" % (hex_bytes(whole[:8]), hex_bytes(second[:8])))

        # SRAM write/readback: TAR, block write one word, TAR, block read.
        tar = bytes([0x05, 0x00, 0x01, 0x05]) + \
            args.sram_base.to_bytes(4, "little")
        console.run("swd dap " + hex_bytes(tar))
        value = 0xA5A5A5A5
        write = bytes([0x06, 0x00, 0x01, 0x00, 0x01]) + \
            value.to_bytes(4, "little")
        rsp = console.run("swd dap " + hex_bytes(write))
        check("block write SRAM", rsp == bytes([0x06, 0x01, 0x01, 0x00]),
              hex_bytes(rsp))

        console.run("swd dap " + hex_bytes(tar))
        rsp = console.run("swd dap 06 00 01 00 03")
        ok = len(rsp) == 8 and rsp[0] == 0x06 and rsp[1] == 0x01
        got = int.from_bytes(rsp[4:8], "little") if ok else 0
        check("block read SRAM", ok and got == value, "0x%08X" % got)

        # Multi-word block write/read.
        words = [0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00]
        console.run("swd dap " + hex_bytes(tar))
        wr = bytes([0x06, 0x00, 0x04, 0x00, 0x01]) + \
            b"".join(v.to_bytes(4, "little") for v in words)
        rsp = console.run("swd dap " + hex_bytes(wr))
        ok_w = rsp == bytes([0x06, 0x01, 0x04, 0x00])
        console.run("swd dap " + hex_bytes(tar))
        rsp = console.run("swd dap 06 00 04 00 03")
        expect = b"".join(v.to_bytes(4, "little") for v in words)
        ok_r = len(rsp) == 20 and rsp[4:] == expect
        check("block write/read 4 words", ok_w and ok_r,
              "%s / %s" % (hex_bytes(rsp[:4]), hex_bytes(rsp[4:8])))

        # A 20-word request is capped at 15 words by the 64 B packet; the
        # next block must continue at the right address.
        tar_flash = bytes([0x05, 0x00, 0x01, 0x05]) + \
            args.flash_base.to_bytes(4, "little")
        tar_plus = bytes([0x05, 0x00, 0x01, 0x05]) + \
            (args.flash_base + 60).to_bytes(4, "little")
        console.run("swd dap " + hex_bytes(tar_flash))
        rsp15 = console.run("swd dap 06 00 14 00 03")
        rsp5 = console.run("swd dap 06 00 05 00 03")
        ok = (len(rsp15) == 64 and rsp15[2:4] == bytes([15, 0]) and
              len(rsp5) == 24 and rsp5[2:4] == bytes([5, 0]))
        console.run("swd dap " + hex_bytes(tar_flash))
        ref15 = console.run("swd dap 06 00 0f 00 03")
        console.run("swd dap " + hex_bytes(tar_plus))
        ref5 = console.run("swd dap 06 00 05 00 03")
        check("block 20 words capped",
              ok and rsp15[4:] == ref15[4:] and rsp5[4:] == ref5[4:],
              "%d+%d bytes, %d+%d bytes" %
              (len(rsp15), len(rsp5), len(ref15), len(ref5)))

        # Match transfer against the DP IDCODE.
        rsp = console.run("swd dap " + hex_bytes(
            bytes([0x05, 0x00, 0x01, 0x12]) + idcode.to_bytes(4, "little")))
        check("transfer match hit", rsp == bytes([0x05, 0x01, 0x12, 0x01]),
              hex_bytes(rsp))
        rsp = console.run("swd dap " + hex_bytes(
            bytes([0x05, 0x00, 0x01, 0x12]) +
            (idcode ^ 0xFF).to_bytes(4, "little")))
        check("transfer match miss", rsp == bytes([0x05, 0x01, 0x12, 0x00]),
              hex_bytes(rsp))

        # ID_DAP_Info string fields.
        rsp = console.run("swd dap 00 01")
        check("info vendor",
              rsp[:2] == bytes([0x00, len(b"WirelessDAPLink")]) and
              rsp[2:] == b"WirelessDAPLink",
              rsp[2:].decode(errors="replace"))
        rsp = console.run("swd dap 00 03")
        check("info serial",
              rsp[:2] == bytes([0x00, 12]) and len(rsp) == 14,
              rsp[2:].decode(errors="replace"))

        # HostStatus and SWJ_Clock through the DAP path.
        rsp = console.run("swd dap 01 00 00")
        check("host status", rsp == bytes([0x01, 0x00]), hex_bytes(rsp))
        rsp = console.run("swd dap 11 40 42 0f 00")
        check("swj clock", rsp == bytes([0x11, 0x00]), hex_bytes(rsp))

        rsp = console.run("swd dap 12 08 00")
        check("swj sequence output", rsp == bytes([0x12, 0x00]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 13 00")
        check("swd configure", rsp == bytes([0x13, 0x00]), hex_bytes(rsp))

        # ResetTarget reconnects and reads IDCODE; needs nRESET wired.
        rsp = console.run("swd dap 0a", timeout=8.0)
        check("reset target", rsp == bytes([0x0A, 0x00, 0x00]),
              hex_bytes(rsp))
        rsp = console.run("swd dap 02 01", timeout=8.0)
        check("reconnect after reset", rsp == bytes([0x02, 0x01]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 99")
        check("unsupported command", rsp == bytes([0xFF]), hex_bytes(rsp))
    finally:
        console.close()

    print("\n%d checks, %d failed" % (checks, len(failures)))
    if failures:
        print("failed:", ", ".join(failures))
        return 1
    print("P5 node DAP checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
