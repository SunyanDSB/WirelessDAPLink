#!/usr/bin/env python3
"""P5 node DAP command layer: offline acceptance over the node console.

Drives the raw CMSIS-DAP path (`swd dap ...`) so the command layer is tested
without the RP2040/WMP transport. The node must have a target wired on
SWDIO/SWCLK and the console reachable over UART.

Checks:
  1. ID_DAP_Info (capabilities, packet count/size),
  2. DAP_Connect and the host-style debug power-up: poll CTRL/STAT for
     CDBGPWRUPACK and write SELECT=0 before the first AP access,
  3. DP IDCODE read through DAP_Transfer,
  4. AP CSW/TAR setup and DAP_TransferBlock reads (flash and SRAM),
  5. SRAM write + readback, match, Info strings, SWJ commands,
  6. unsupported command answers 0xFF.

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
            if b"swd>" in self.buf:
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

    def read_words(self, addr, count, timeout=8.0):
        """Read memory through the console's own engine and return words."""
        self.ser.write(("swd read 0x%08X %d\n" % (addr, count * 4)).encode())
        deadline = time.time() + timeout
        self.buf = b""
        while time.time() < deadline:
            self.buf += self.ser.read(256)
            if b"swd>" in self.buf:
                break
        words = []
        for match in re.finditer(
                rb"([0-9a-f]{8}):((?: [0-9a-f]{2}){16})", self.buf):
            values = [int(b, 16) for b in match.group(2).split()]
            for i in range(0, 16, 4):
                words.append(int.from_bytes(bytes(values[i:i + 4]), "little"))
        self.buf = b""
        return words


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

        rsp = console.run("swd dap 00 ff")
        check("info packet size", rsp == bytes([0x00, 0x02, 0x00, 0x01]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 00 fe")
        check("info packet count", rsp == bytes([0x00, 0x01, 0x08]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 02 01")
        check("connect SWD", rsp == bytes([0x02, 0x01]), hex_bytes(rsp))

        # Pick the SWD clock explicitly for this run (the DAP layer defaults to
        # 4 MHz when the host does not send SWJ_Clock).
        clock = bytes([0x11]) + args.clock.to_bytes(4, "little")
        rsp = console.run("swd dap " + hex_bytes(clock))
        check("swj clock set", rsp == bytes([0x11, 0x00]), hex_bytes(rsp))

        # The host powers up the debug domain (pyOCD does the same).
        rsp = console.run("swd dap 05 00 01 00 00 00 00 50")
        check("dp power-up", rsp[:3] == bytes([0x05, 0x01, 0x01]),
              hex_bytes(rsp))

        # A line reset does not clear a sticky DP error on this target, and the
        # first AP access then fails with ack7 (the intermittent AP write
        # timeout). Clear it with ABORT, then confirm the power-up and select
        # AP0 before the first AP access, as real hosts do.
        rsp = console.run("swd dap 05 00 01 00 1e 00 00 00")
        check("dp abort clear", rsp == bytes([0x05, 0x01, 0x01]),
              hex_bytes(rsp))

        # Poll CTRL/STAT for CDBGPWRUPACK.
        ctrl = None
        deadline = time.time() + 2.0
        while time.time() < deadline:
            rsp = console.run("swd dap 05 00 01 06")
            if len(rsp) == 7 and rsp[0] == 0x05 and rsp[2] == 0x01:
                ctrl = int.from_bytes(rsp[3:7], "little")
                if ctrl & (1 << 29):  # CDBGPWRUPACK
                    break
            time.sleep(0.01)
        check("dp power ack", ctrl is not None and (ctrl & (1 << 29)) != 0,
              "CTRL 0x%08X" % (ctrl or 0))

        rsp = console.run("swd dap 05 00 01 08 00 00 00 00")
        check("select ap0", rsp == bytes([0x05, 0x01, 0x01]), hex_bytes(rsp))

        # DP IDCODE: request 0x02 (RnW, A=0).
        rsp = console.run("swd dap 05 00 01 02")
        ok = len(rsp) == 7 and rsp[0] == 0x05 and rsp[1] == 1 and rsp[2] == 0x01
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
        check("ap write TAR", rsp == bytes([0x05, 0x01, 0x01]),
              hex_bytes(rsp))

        rsp = console.run("swd dap 06 00 04 00 0f")
        ok = (len(rsp) == 20 and rsp[0] == 0x06 and rsp[3] == 0x01 and
              rsp[1:3] == bytes([0x04, 0x00]))
        # Compare against the engine's own read: the flash content depends on
        # whatever image was last flashed, so no fixed vector table is assumed.
        expected = console.read_words(args.flash_base, 4)
        got = [int.from_bytes(rsp[4 + i * 4:8 + i * 4], "little")
               for i in range(4)] if ok else []
        check("block read flash", ok and len(expected) == 4 and got == expected,
              "got %s" % " ".join("0x%08X" % v for v in got))

        # Two consecutive 4-word blocks must continue where the previous one
        # stopped (the AP read pipeline carries one word across calls).
        console.run("swd dap " + hex_bytes(tar))
        whole = console.run("swd dap 06 00 08 00 0f")
        console.run("swd dap " + hex_bytes(tar))
        first = console.run("swd dap 06 00 04 00 0f")
        tar_next = bytes([0x05, 0x00, 0x01, 0x05]) +             (args.flash_base + 16).to_bytes(4, "little")
        console.run("swd dap " + hex_bytes(tar_next))
        second = console.run("swd dap 06 00 04 00 0f")
        ok = (len(whole) == 36 and len(first) == 20 and len(second) == 20 and
              whole[3] == 0x01 and first[3] == 0x01 and second[3] == 0x01 and
              whole[4:] == first[4:] + second[4:])
        check("block read chunks", ok,
              "%s / %s" % (hex_bytes(whole[:8]), hex_bytes(second[:8])))

        # SRAM write/readback: TAR, block write one word, TAR, block read.
        tar = bytes([0x05, 0x00, 0x01, 0x05]) + \
            args.sram_base.to_bytes(4, "little")
        console.run("swd dap " + hex_bytes(tar))
        value = 0xA5A5A5A5
        write = bytes([0x06, 0x00, 0x01, 0x00, 0x0D]) + \
            value.to_bytes(4, "little")
        rsp = console.run("swd dap " + hex_bytes(write))
        check("block write SRAM", rsp == bytes([0x06, 0x01, 0x00, 0x01]),
              hex_bytes(rsp))

        console.run("swd dap " + hex_bytes(tar))
        rsp = console.run("swd dap 06 00 01 00 0f")
        ok = len(rsp) == 8 and rsp[0] == 0x06 and rsp[3] == 0x01
        got = int.from_bytes(rsp[4:8], "little") if ok else 0
        check("block read SRAM", ok and got == value, "0x%08X" % got)

        # Multi-word block write/read.
        words = [0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00]
        console.run("swd dap " + hex_bytes(tar))
        wr = bytes([0x06, 0x00, 0x04, 0x00, 0x0D]) + \
            b"".join(v.to_bytes(4, "little") for v in words)
        rsp = console.run("swd dap " + hex_bytes(wr))
        ok_w = rsp == bytes([0x06, 0x04, 0x00, 0x01])
        console.run("swd dap " + hex_bytes(tar))
        rsp = console.run("swd dap 06 00 04 00 0f")
        expect = b"".join(v.to_bytes(4, "little") for v in words)
        ok_r = len(rsp) == 20 and rsp[4:] == expect
        check("block write/read 4 words", ok_w and ok_r,
              "%s / %s" % (hex_bytes(rsp[:4]), hex_bytes(rsp[4:8])))

        # A 100-word request is capped at 63 words by the 256 B packet; the
        # next block must continue at the right address.
        tar_flash = bytes([0x05, 0x00, 0x01, 0x05]) + \
            args.flash_base.to_bytes(4, "little")
        tar_plus = bytes([0x05, 0x00, 0x01, 0x05]) + \
            (args.flash_base + 63 * 4).to_bytes(4, "little")
        console.run("swd dap " + hex_bytes(tar_flash))
        rsp_cap = console.run("swd dap 06 00 64 00 0f")
        console.run("swd dap " + hex_bytes(tar_plus))
        rsp5 = console.run("swd dap 06 00 05 00 0f")
        ok = (len(rsp_cap) == 256 and rsp_cap[1:3] == bytes([63, 0]) and
              len(rsp5) == 24 and rsp5[1:3] == bytes([5, 0]))
        console.run("swd dap " + hex_bytes(tar_flash))
        ref63 = console.run("swd dap 06 00 3f 00 0f")
        console.run("swd dap " + hex_bytes(tar_plus))
        ref5 = console.run("swd dap 06 00 05 00 0f")
        check("block 100 words capped",
              ok and rsp_cap[4:] == ref63[4:] and rsp5[4:] == ref5[4:],
              "%d+%d bytes, %d+%d bytes" %
              (len(rsp_cap), len(rsp5), len(ref63), len(ref5)))

        # Match transfer against the DP IDCODE. A match read returns no data
        # byte (CMSIS-DAP: "no data is sent for other operations"), and a
        # failed match is not counted in the response transfer count.
        rsp = console.run("swd dap " + hex_bytes(
            bytes([0x05, 0x00, 0x01, 0x12]) + idcode.to_bytes(4, "little")))
        check("transfer match hit", rsp == bytes([0x05, 0x01, 0x01]),
              hex_bytes(rsp))
        rsp = console.run("swd dap " + hex_bytes(
            bytes([0x05, 0x00, 0x01, 0x12]) +
            (idcode ^ 0xFF).to_bytes(4, "little")))
        check("transfer match miss", rsp == bytes([0x05, 0x00, 0x11]),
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
