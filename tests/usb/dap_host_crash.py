#!/usr/bin/env python3
"""Leave a DAP response queued on the probe (host crash simulation).

Sends one CMSIS-DAP request and exits without reading the response, which is
what a host that is killed between a request and its answer leaves behind.
The next host must recover without a replug: the firmware drops the stale IN
and restarts the session (see docs/bringup.md).

Usage:
    python tests/usb/dap_host_crash.py
    python tests/usb/dap_host_crash.py --request 00ff --delay 0.3
"""

import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from winusb_dap import WinUsbDap  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--request", default="0000",
                        help="request bytes in hex (default: DAP_Info)")
    parser.add_argument("--delay", type=float, default=0.3,
                        help="seconds to let the response get queued")
    parser.add_argument("--no-warmup", action="store_true",
                        help="skip the initial exchange that proves the "
                             "session is up")
    args = parser.parse_args()

    req = bytes.fromhex(args.request)
    dap = WinUsbDap()
    if not args.no_warmup:
        # One answered exchange: the next request is certain to have a live
        # session behind it, so its response really is queued when we go.
        dap._pipe_io(True, dap.out_pipe, req, len(req), 1500)
        dap._pipe_io(False, dap.in_pipe, b"", 64, 3000)
    dap._pipe_io(True, dap.out_pipe, req, len(req), 1500)
    time.sleep(args.delay)
    # Exit without reading the response and without a clean close: the
    # response stays queued on the probe's IN endpoint.
    sys.stdout.write("left 0x%s unanswered\n" % args.request)
    sys.stdout.flush()
    os._exit(0)


if __name__ == "__main__":
    main()
