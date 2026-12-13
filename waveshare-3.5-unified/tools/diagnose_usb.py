#!/usr/bin/env python3
"""Read USB diagnostics; --reset also requests an explicit hardware reset."""
import argparse
import re
import time
import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--reset", action="store_true")
    parser.add_argument("--command", default="settings_status")
    parser.add_argument("--delay", type=float, default=7)
    args = parser.parse_args()
    console = serial.Serial(port=None, baudrate=115200, timeout=0.15)
    console.port = args.port
    console.dtr = False
    console.rts = False
    console.open()
    with console:
        if args.reset:
            console.rts = True
            time.sleep(0.1)
            console.rts = False
        start = time.monotonic()
        sent = False
        pending = b""
        while time.monotonic() - start < args.seconds:
            if not sent and time.monotonic() - start >= args.delay:
                console.write((">" + args.command + "\n").encode())
                sent = True
            pending += console.read(4096)
            while b"\n" in pending:
                line, pending = pending.split(b"\n", 1)
                text = line.decode(errors="replace").rstrip("\r")
                text = re.sub(r"mgst_[A-Za-z0-9_-]+", "[SDK_TOKEN_REDACTED]", text)
                print(text, flush=True)


if __name__ == "__main__":
    main()
