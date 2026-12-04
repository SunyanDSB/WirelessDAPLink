#!/usr/bin/env python3
"""PC-side fake wireless module for the P2 WMP link.

Speaks WMP over a USB-UART adapter connected to the RP2040's UART1:

  * answers HELLO with the module capabilities (ESP-NOW 2.4G profile),
  * sends HEARTBEAT every second,
  * answers DISCOVER_REQ with fake node reports,
  * answers BIND/UNBIND and emits NODE_EVENT online/offline,
  * echoes SERIAL_DOWN back as SERIAL_UP (wireless loopback).

Fault injection: --drop, --delay-ms, --disconnect-every. The RP2040's link
supervision is expected to recover on its own after a simulated disconnect.

Usage:
    python tools/fake_module.py --port COM12 --baud 3000000 --no-flow
    python tools/fake_module.py --port COM12 --no-flow --drop 0.05
"""

import argparse
import random
import struct
import sys
import time

import serial

SYNC0 = 0xA5
SYNC1 = 0x5A
HEADER = 10
MAX_PAYLOAD = 1024

ADDR_HOST = 0x00
ADDR_MODULE = 0x01


def addr_node(node_id):
    return 0x10 | (node_id & 0x0F)


# Message types.
T_HELLO = 0x01
T_HEARTBEAT = 0x02
T_DISCOVER_REQ = 0x03
T_DISCOVER_RPT = 0x04
T_BIND = 0x05
T_UNBIND = 0x06
T_SERIAL_DOWN = 0x10
T_SERIAL_UP = 0x11
T_NODE_EVENT = 0x30

CAP_BROADCAST = 1 << 0
CAP_ENCRYPT = 1 << 1
CAP_RSSI = 1 << 2
CAP_LINK_EVENT = 1 << 5

HELLO_PAYLOAD = struct.pack(
    "<BBBBHHHI",
    1,  # proto_ver
    1,  # profile: ESP-NOW 2.4G
    5,  # max_nodes
    6,  # addr_len
    MAX_PAYLOAD,
    1500,  # link_timeout_ms
    1000,  # status_period_ms
    CAP_BROADCAST | CAP_ENCRYPT | CAP_RSSI | CAP_LINK_EVENT,
)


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


def encode(msg_type, src, dst, seq, payload=b""):
    body = bytearray([SYNC0, SYNC1, 1, msg_type, src, dst])
    body += struct.pack("<HH", seq & 0xFFFF, len(payload))
    body += payload
    return bytes(body) + struct.pack("<H", crc16(body))


class Frame:
    __slots__ = ("ver", "type", "src", "dst", "seq", "payload")

    def __init__(self, ver, msg_type, src, dst, seq, payload):
        self.ver = ver
        self.type = msg_type
        self.src = src
        self.dst = dst
        self.seq = seq
        self.payload = payload

    def __repr__(self):
        return (f"Frame(type=0x{self.type:02X} src=0x{self.src:02X} "
                f"dst=0x{self.dst:02X} seq={self.seq} len={len(self.payload)})")


class Parser:
    """Streaming WMP parser with the same resync rule as protocol/src/wl_wmp.c."""

    def __init__(self):
        self.buf = bytearray()

    def feed(self, data):
        self.buf += data

    def next(self):
        while True:
            i = self.buf.find(bytes([SYNC0, SYNC1]))
            if i < 0:
                if self.buf and self.buf[-1] == SYNC0:
                    del self.buf[:-1]
                else:
                    self.buf.clear()
                return None
            if i:
                del self.buf[:i]
            if len(self.buf) < HEADER:
                return None

            seq, length = struct.unpack_from("<HH", self.buf, 6)
            if length > MAX_PAYLOAD:
                del self.buf[0]
                continue

            total = HEADER + length + 2
            if len(self.buf) < total:
                return None

            wire_crc = struct.unpack_from("<H", self.buf, HEADER + length)[0]
            if crc16(self.buf[:HEADER + length]) != wire_crc:
                del self.buf[0]
                continue

            ver, msg_type, src, dst = self.buf[2:6]
            payload = bytes(self.buf[HEADER:HEADER + length])
            del self.buf[:total]
            return Frame(ver, msg_type, src, dst, seq, payload)


class Module:
    def __init__(self, ser, args):
        self.ser = ser
        self.args = args
        self.seq = 1
        self.parser = Parser()
        self.pending = []  # (due_monotonic, frame)
        self.bound = {}  # channel -> (addr, node_id, online)
        self.addr_of_node = {}
        self.hello_seen = False
        self.last_hello_out = 0.0
        self.last_heartbeat = 0.0
        self.started = time.monotonic()
        self.last_disconnect = self.started
        self.rx_frames = 0
        self.tx_frames = 0
        self.dropped = 0
        self.unknown = 0

    # -- helpers ---------------------------------------------------------

    def next_seq(self):
        self.seq = (self.seq + 1) & 0xFFFF
        return self.seq

    def send(self, msg_type, src, dst, payload=b""):
        frame = encode(msg_type, src, dst, self.next_seq(), payload)
        delay = self.args.delay_ms / 1000.0
        if delay > 0:
            self.pending.append((time.monotonic() + delay, frame))
        else:
            self._write(frame)

    def _write(self, frame):
        if self.args.drop > 0 and random.random() < self.args.drop:
            self.dropped += 1
            return
        try:
            self.ser.write(frame)
            self.tx_frames += 1
        except serial.SerialException as exc:
            print(f"write failed: {exc}")

    def flush_pending(self):
        now = time.monotonic()
        keep = []
        for due, frame in self.pending:
            if due <= now:
                self._write(frame)
            else:
                keep.append((due, frame))
        self.pending = keep

    # -- frame handlers --------------------------------------------------

    def on_frame(self, frame):
        self.rx_frames += 1
        if frame.type == T_HELLO:
            first = not self.hello_seen
            self.hello_seen = True
            self.send(T_HELLO, ADDR_MODULE, ADDR_HOST, HELLO_PAYLOAD)
            if first:
                print("handshake: host HELLO received")
            return
        if frame.type == T_HEARTBEAT:
            return
        if frame.type == T_DISCOVER_REQ:
            duration = struct.unpack_from("<H", frame.payload)[0] if len(frame.payload) >= 2 else 1000
            print(f"DISCOVER_REQ {duration} ms")
            self.send_scan_reports()
            return
        if frame.type == T_BIND:
            self.on_bind(frame)
            return
        if frame.type == T_UNBIND:
            self.on_unbind(frame)
            return
        if frame.type == T_SERIAL_DOWN:
            self.on_serial_down(frame)
            return
        self.unknown += 1
        print(f"unhandled {frame}")

    def send_scan_reports(self):
        nodes = list(self.addr_of_node.items())
        for idx, (node_id, addr) in enumerate(nodes):
            last = 0x02 if idx == len(nodes) - 1 else 0x00
            bound = 0x01 if any(n == node_id for (_, n, _) in self.bound.values()) else 0x00
            name = f"WL-Node{node_id}".encode()
            rssi = (-45 - node_id) & 0xFF
            payload = bytes([len(addr)]) + addr + bytes([rssi,
                                                        bound | last, len(name)]) + name
            self.send(T_DISCOVER_RPT, ADDR_MODULE, ADDR_HOST, payload)

    def on_bind(self, frame):
        if len(frame.payload) < 2:
            return
        channel = frame.payload[0]
        addr_len = frame.payload[1]
        addr = frame.payload[2:2 + addr_len]
        if channel < 1 or channel > 5 or len(addr) != addr_len:
            self.send(T_BIND, ADDR_MODULE, ADDR_HOST, bytes([1, 0]))
            return
        node_id = channel
        self.bound[channel] = (addr, node_id, True)
        self.addr_of_node[node_id] = addr
        print(f"BIND ch{channel} -> node {node_id} {addr.hex()}")
        self.send(T_BIND, ADDR_MODULE, ADDR_HOST, bytes([0, node_id]))
        self.send(T_NODE_EVENT, ADDR_MODULE, ADDR_HOST,
                  bytes([node_id, 1, -40 & 0xFF]) + struct.pack("<H", 0))

    def on_unbind(self, frame):
        if len(frame.payload) < 1:
            return
        channel = frame.payload[0]
        entry = self.bound.pop(channel, None)
        print(f"UNBIND ch{channel}")
        if entry is not None:
            node_id = entry[1]
            self.send(T_NODE_EVENT, ADDR_MODULE, ADDR_HOST,
                      bytes([node_id, 0, 0x7F]) + struct.pack("<H", 0))
        self.send(T_UNBIND, ADDR_MODULE, ADDR_HOST, bytes([0]))

    def on_serial_down(self, frame):
        node_id = frame.dst & 0x0F
        entry = next((e for e in self.bound.values() if e[1] == node_id), None)
        if entry is None:
            return
        self.send(T_SERIAL_UP, addr_node(node_id), ADDR_HOST, frame.payload)

    # -- periodic work ---------------------------------------------------

    def tick(self):
        now = time.monotonic()
        if not self.hello_seen and now - self.last_hello_out >= 1.0:
            self.last_hello_out = now
            self.send(T_HELLO, ADDR_MODULE, ADDR_HOST, HELLO_PAYLOAD)
        if self.hello_seen and now - self.last_heartbeat >= 1.0:
            self.last_heartbeat = now
            self.send(T_HEARTBEAT, ADDR_MODULE, ADDR_HOST,
                      bytes([0, 0, 0x7F, 0]))

    def maybe_disconnect(self):
        every = self.args.disconnect_every
        if every <= 0:
            return
        now = time.monotonic()
        if now - self.last_disconnect < every:
            return
        self.last_disconnect = now
        print(f"simulating disconnect ({every:.1f}s)")
        try:
            self.ser.close()
        except Exception:  # noqa: BLE001 - reopen below
            pass
        time.sleep(1.5)
        self.ser = open_serial(self.args)
        self.parser = Parser()
        self.hello_seen = False
        self.last_hello_out = 0.0
        print("port reopened")


def open_serial(args):
    return serial.Serial(args.port, args.baud, timeout=0.02,
                         rtscts=not args.no_flow)


def run(args):
    random.seed(args.seed)
    ser = open_serial(args)
    module = Module(ser, args)
    module.addr_of_node = {
        node: bytes([0x02, 0x00, 0x00, 0x00, 0x00, node]) for node in range(1, args.nodes + 1)
    }
    print(f"fake module on {args.port} @ {args.baud} "
          f"flow={'off' if args.no_flow else 'on'}, nodes={args.nodes}")

    last_stats = time.monotonic()
    try:
        while True:
            try:
                chunk = module.ser.read(4096)
            except serial.SerialException as exc:
                print(f"read failed: {exc}")
                return 1
            if chunk:
                module.parser.feed(chunk)
                frame = module.parser.next()
                while frame is not None:
                    module.on_frame(frame)
                    frame = module.parser.next()

            module.flush_pending()
            module.tick()
            module.maybe_disconnect()

            now = time.monotonic()
            if now - last_stats >= 10.0:
                last_stats = now
                print(f"stats: rx={module.rx_frames} tx={module.tx_frames} "
                      f"drop={module.dropped} unknown={module.unknown}")
    except KeyboardInterrupt:
        pass
    finally:
        try:
            module.ser.close()
        except Exception:  # noqa: BLE001
            pass
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True, help="USB-UART adapter COM port")
    parser.add_argument("--baud", type=int, default=3000000)
    parser.add_argument("--no-flow", action="store_true",
                        help="disable RTS/CTS (adapter without CTS)")
    parser.add_argument("--nodes", type=int, default=5, choices=range(1, 6))
    parser.add_argument("--drop", type=float, default=0.0,
                        help="drop probability for outgoing frames (0..1)")
    parser.add_argument("--delay-ms", type=float, default=0.0,
                        help="delay before sending each frame")
    parser.add_argument("--disconnect-every", type=float, default=0.0,
                        help="close and reopen the port every N seconds")
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    if not 0.0 <= args.drop < 1.0:
        parser.error("--drop must be in [0, 1)")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
