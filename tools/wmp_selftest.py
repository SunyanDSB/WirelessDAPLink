#!/usr/bin/env python3
"""Offline stress test for the WMP framing and resync rules.

Builds N frames, drops some, corrupts some, splits the byte stream into random
chunks and checks that the parser recovers every intact frame with the right
payload and never invents a frame. This runs on the PC and needs no hardware.

Usage:
    python tools/wmp_selftest.py
    python tools/wmp_selftest.py --frames 5000 --drop 0.05 --corrupt 0.02

Exit code 0 when every intact frame is recovered exactly once.
"""

import argparse
import random
import sys

from fake_module import Parser, encode


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--frames", type=int, default=1000)
    parser.add_argument("--drop", type=float, default=0.05)
    parser.add_argument("--corrupt", type=float, default=0.02)
    parser.add_argument("--seed", type=int, default=7)
    args = parser.parse_args()

    if args.frames <= 0:
        parser.error("--frames must be positive")
    if not 0.0 <= args.drop < 1.0 or not 0.0 <= args.corrupt < 1.0:
        parser.error("--drop and --corrupt must be in [0, 1)")

    rng = random.Random(args.seed)
    stream = bytearray()
    expected = {}  # seq -> payload
    corrupted = set()

    for seq in range(args.frames):
        size = rng.randrange(0, 1025)
        payload = bytes(rng.getrandbits(8) for _ in range(size))
        frame = encode(0x11, 0x10 + (seq % 5) + 1, 0x00, seq, payload)

        if rng.random() < args.drop:
            continue

        if rng.random() < args.corrupt:
            frame = bytearray(frame)
            frame[rng.randrange(len(frame))] ^= 0xFF
            corrupted.add(seq)
            frame = bytes(frame)

        expected[seq] = (payload, seq in corrupted)
        stream += frame

    parser = Parser()
    recovered = []
    offset = 0
    while offset < len(stream):
        take = rng.randrange(1, 200)
        parser.feed(stream[offset:offset + take])
        offset += take
        frame = parser.next()
        while frame is not None:
            recovered.append(frame)
            frame = parser.next()

    bad_payload = 0
    recovered_intact = set()
    duplicates = 0
    seen = set()
    for frame in recovered:
        seq = frame.seq
        if seq in seen:
            duplicates += 1
        seen.add(seq)
        payload, was_corrupted = expected.get(seq, (None, True))
        if payload is None:
            continue
        if frame.payload != payload:
            bad_payload += 1
        elif not was_corrupted:
            recovered_intact.add(seq)

    required = {seq for seq, (_, was_corrupted) in expected.items() if not was_corrupted}
    missing = required - recovered_intact
    survivors = len(expected) - len(corrupted)

    print(f"frames built      : {args.frames}")
    print(f"intact on the wire : {survivors}")
    print(f"dropped            : {args.frames - len(expected)}")
    print(f"corrupted          : {len(corrupted)}")
    print(f"recovered          : {len(recovered)} (duplicates {duplicates})")
    print(f"payload mismatches : {bad_payload}")
    print(f"missing intact     : {len(missing)}")

    if missing or bad_payload or duplicates:
        if missing:
            print(f"first missing seq  : {sorted(missing)[:8]}")
        print("FAIL")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
