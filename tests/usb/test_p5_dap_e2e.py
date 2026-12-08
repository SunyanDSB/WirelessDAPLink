#!/usr/bin/env python3
"""P5 end-to-end: config port -> RP2040 DAP session -> bridge -> node -> SWD.

The test drives the whole wireless path without pyOCD:

  1. GET_INFO before the session (DAP idle),
  2. DAP_SELECT(channel) on the config port: ACK + DAP_STATUS_RPT(STARTING)
     and then ACTIVE after the bridge finishes mode arbitration,
  3. CMSIS-DAP packets over the WinUSB interface (pyusb): Info, Connect,
     Transfer reading the target IDCODE,
  4. while active, serial data sent to the channel is dropped and counted,
  5. DAP_RELEASE: ACK + DAP_STATUS_RPT(IDLE), serial resumes.

Requires: RP2040 with the DAP session firmware, bridge with dap_route, node
with the DAP command layer, and a target wired to the node's SWD pins.

Usage:
    python tests/usb/test_p5_dap_e2e.py --config COM52 --channel COM51
"""

import argparse
import os
import sys
import time

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

VID = 0x1209
PID = 0x0003
DAP_EP_OUT = 0x07
DAP_EP_IN = 0x8D

CFG_SYNC = b"\xAA\x55"
CFG_ACK = 0x80
CFG_GET_INFO = 0x01
CFG_GET_STATUS = 0x05
CFG_STATUS_RPT = 0x85
CFG_DAP_SELECT = 0x0D
CFG_DAP_RELEASE = 0x0E
CFG_DAP_STATUS = 0x8D

DAP_ST_IDLE = 0
DAP_ST_STARTING = 1
DAP_ST_ACTIVE = 2
DAP_ST_STOPPING = 3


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


class CfgPort:
    def __init__(self, port):
        self.ser = serial.Serial(port, 115200, timeout=0.05)
        self.seq = 0
        self.buf = b""

    def close(self):
        self.ser.close()

    def _frame(self, cmd, data):
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFF
        body = bytes([cmd, seq]) + len(data).to_bytes(2, "big") + data
        frame = CFG_SYNC + body
        return frame + crc16(frame).to_bytes(2, "big")

    def _pump(self):
        frames = []
        self.buf += self.ser.read(512)
        while True:
            idx = self.buf.find(CFG_SYNC)
            if idx < 0:
                self.buf = b""
                break
            self.buf = self.buf[idx:]
            if len(self.buf) < 8:
                break
            ln = int.from_bytes(self.buf[4:6], "big")
            total = 6 + ln + 2
            if len(self.buf) < total:
                break
            frame, self.buf = self.buf[:total], self.buf[total:]
            if crc16(frame[:-2]) != int.from_bytes(frame[-2:], "big"):
                continue
            frames.append((frame[2], frame[3], frame[6:6 + ln]))
        return frames

    def command(self, cmd, data=b"", wait=0.6):
        self.ser.write(self._frame(cmd, data))
        deadline = time.time() + wait
        frames = []
        while time.time() < deadline:
            frames.extend(self._pump())
            time.sleep(0.02)
        frames.extend(self._pump())
        return frames

    def wait_for(self, cmd, timeout=3.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            for frame in self._pump():
                if frame[0] == cmd:
                    return frame
            time.sleep(0.02)
        return None


class DapUsb:
    """WinUSB on Windows (libusb cannot open the composite device), pyusb
    elsewhere (WSL/Linux with the device attached)."""

    def __init__(self):
        self.impl = None
        if os.name == "nt":
            try:
                from winusb_dap import WinUsbDap
                self.impl = WinUsbDap()
                return
            except Exception as err:  # fall back to pyusb if available
                print("winusb unavailable (%s), trying pyusb" % err)
        import usb.core
        import usb.util

        dev = usb.core.find(idVendor=VID, idProduct=PID)
        if dev is None:
            raise RuntimeError("DAP device not found")
        self.dev = dev
        try:
            dev.set_configuration()
        except usb.core.USBError:
            pass
        self.intf = None
        for intf in dev.get_active_configuration():
            addrs = [ep.bEndpointAddress for ep in intf]
            if DAP_EP_OUT in addrs and DAP_EP_IN in addrs:
                self.intf = intf
                break
        if self.intf is None:
            raise RuntimeError("CMSIS-DAP interface not found")
        usb.util.claim_interface(dev, self.intf.bInterfaceNumber)

    def close(self):
        if self.impl is not None:
            self.impl.close()
            return
        import usb.util
        usb.util.release_interface(self.dev, self.intf.bInterfaceNumber)

    def transfer(self, req, timeout=1500):
        if self.impl is not None:
            return self.impl.transfer(req, timeout)
        self.dev.write(DAP_EP_OUT, req, timeout=timeout)
        return bytes(self.dev.read(DAP_EP_IN, 64, timeout=timeout))


def ack_of(frames, cmd):
    for f in frames:
        if f[0] == CFG_ACK and len(f[2]) >= 2 and f[2][1] == cmd:
            return f[2][0]
    return None


def dap_status(frames, state=None):
    for f in frames:
        if f[0] == CFG_DAP_STATUS and len(f[2]) >= 3:
            if state is None or f[2][0] == state:
                return f[2][0], f[2][1], f[2][2]
    return None


def status_drops(frames, channel):
    for f in frames:
        if f[0] == CFG_STATUS_RPT and len(f[2]) >= 11 and f[2][0] == channel:
            return int.from_bytes(f[2][9:11], "big")
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--config", default="COM52")
    parser.add_argument("--channel", default="COM51")
    parser.add_argument("--channel-id", type=int, default=1)
    parser.add_argument("--no-usb", action="store_true",
                        help="skip the WinUSB data-path checks")
    args = parser.parse_args()

    failures = []
    checks = 0

    def check(name, ok, detail=""):
        nonlocal checks
        checks += 1
        if not ok:
            failures.append(name)
            print("FAIL %-32s %s" % (name, detail))
        else:
            print("ok   %-32s %s" % (name, detail))

    cfg = CfgPort(args.config)
    usb = None if args.no_usb else DapUsb()
    try:
        frames = cfg.command(CFG_GET_INFO)
        info = next((f[2] for f in frames
                     if f[0] == 0x81 and len(f[2]) >= 10), None)
        check("info before session", info is not None and info[8] == DAP_ST_IDLE,
              "state %s" % (info[8] if info else None))

        frames = cfg.command(CFG_DAP_SELECT, bytes([args.channel_id]))
        status = ack_of(frames, CFG_DAP_SELECT)
        check("DAP_SELECT ack", status == 0, "ack %s" % status)

        st = None
        for f in frames:
            if f[0] == CFG_DAP_STATUS and len(f[2]) >= 3:
                st = f[2]
        deadline = time.time() + 4.0
        while time.time() < deadline:
            for f in cfg._pump():
                if f[0] == CFG_DAP_STATUS and len(f[2]) >= 3:
                    st = f[2]
            if st is not None and st[0] == DAP_ST_ACTIVE:
                break
            time.sleep(0.02)
        check("session active", st is not None and st[0] == DAP_ST_ACTIVE,
              "status %s" % (st,))

        if usb is not None:
            rsp = usb.transfer(b"\x00\xF0")
            check("usb DAP_Info caps", rsp[:3] == b"\x00\x01\x01",
                  rsp.hex(" "))

            rsp = usb.transfer(b"\x02\x01")
            check("usb DAP_Connect", rsp[:2] == b"\x02\x01", rsp.hex(" "))

            rsp = usb.transfer(b"\x05\x00\x01\x02")
            ok = len(rsp) == 7 and rsp[0] == 0x05 and rsp[1] == 1
            idcode = int.from_bytes(rsp[3:7], "little") if ok else 0
            check("usb read IDCODE", ok and idcode != 0, "0x%08X" % idcode)

        # Serial is paused: the RP2040 drops and counts it.
        before = status_drops(cfg.command(CFG_GET_STATUS, bytes([args.channel_id])),
                              args.channel_id)
        chan = serial.Serial(args.channel, 115200, timeout=0.05)
        chan.write(b"paused-" + bytes(range(57)))
        chan.close()
        time.sleep(0.5)
        after = status_drops(cfg.command(CFG_GET_STATUS, bytes([args.channel_id])),
                             args.channel_id)
        check("serial dropped while active",
              before is not None and after is not None and after >= before + 64,
              "drops %s -> %s" % (before, after))

        frames = cfg.command(CFG_DAP_RELEASE)
        status = ack_of(frames, CFG_DAP_RELEASE)
        check("DAP_RELEASE ack", status == 0, "ack %s" % status)

        st = None
        for f in frames:
            if f[0] == CFG_DAP_STATUS and len(f[2]) >= 3:
                st = f[2]
        deadline = time.time() + 3.0
        while time.time() < deadline:
            for f in cfg._pump():
                if f[0] == CFG_DAP_STATUS and len(f[2]) >= 3:
                    st = f[2]
            if st is not None and st[0] == DAP_ST_IDLE:
                break
            time.sleep(0.02)
        check("session idle", st is not None and st[0] == DAP_ST_IDLE,
              "status %s" % (st,))

        # Serial resumes: the bytes now leave for the node, not the drop count.
        before = status_drops(cfg.command(CFG_GET_STATUS, bytes([args.channel_id])),
                              args.channel_id)
        chan = serial.Serial(args.channel, 115200, timeout=0.05)
        chan.write(b"resumed-" + bytes(range(24)))
        chan.close()
        time.sleep(0.5)
        after = status_drops(cfg.command(CFG_GET_STATUS, bytes([args.channel_id])),
                             args.channel_id)
        check("serial resumed", before is not None and after == before,
              "drops %s -> %s" % (before, after))
    finally:
        if usb is not None:
            try:
                usb.close()
            except Exception:
                pass
        cfg.close()

    print("\n%d checks, %d failed" % (checks, len(failures)))
    if failures:
        print("failed:", ", ".join(failures))
        return 1
    print("P5 end-to-end checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
