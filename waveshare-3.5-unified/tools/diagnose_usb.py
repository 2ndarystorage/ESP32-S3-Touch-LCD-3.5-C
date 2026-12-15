#!/usr/bin/env python3
"""Read USB diagnostics; --reset also requests an explicit hardware reset."""
import argparse
from datetime import datetime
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
    parser.add_argument("--timestamp", action="store_true", help="prefix each line with host time")
    parser.add_argument("--follow", action="store_true", help="reopen USB after a disconnect, without resetting")
    parser.add_argument("--poll", type=float, default=0, help="repeat read-only settings/status/power queries every N seconds")
    parser.add_argument("--ota-status", action="store_true", help="also poll OTA status (firmware 1.3.17 or newer)")
    args = parser.parse_args()
    def emit(text):
        text = re.sub(r"mgst_[A-Za-z0-9_-]+", "[SDK_TOKEN_REDACTED]", text)
        prefix = datetime.now().astimezone().isoformat(timespec="milliseconds") + " " if args.timestamp else ""
        print(prefix + text, flush=True)

    console = None
    start = time.monotonic()
    sent = False
    reset = args.reset
    pending = b""
    query = 0
    next_query = start + args.delay
    commands = ("settings_status", "status", "power") + (("ota_status",) if args.ota_status else ())
    try:
        while time.monotonic() - start < args.seconds:
            try:
                if console is None:
                    console = serial.Serial(port=None, baudrate=115200, timeout=0.15, write_timeout=3)
                    console.port = args.port
                    console.dtr = False
                    console.rts = False
                    console.open()
                    emit("[monitor] USB opened; reset=" + str(reset))
                    if reset:
                        console.rts = True
                        time.sleep(0.1)
                        console.rts = False
                        reset = False
                now = time.monotonic()
                if not sent and now - start >= args.delay:
                    console.write((">" + args.command + "\n").encode())
                    sent = True
                elif args.poll > 0 and now >= next_query:
                    console.write((">" + commands[query % len(commands)] + "\n").encode())
                    query += 1
                    next_query = now + max(1, args.poll / len(commands))
                pending += console.read(4096)
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    emit(line.decode(errors="replace").rstrip("\r"))
                if len(pending) > 16384:
                    emit(pending.decode(errors="replace"))
                    pending = b""
            except (OSError, serial.SerialException) as error:
                if console is not None:
                    console.close()
                console = None
                if pending:
                    emit(pending.decode(errors="replace"))
                    pending = b""
                emit("[monitor] USB unavailable: " + str(error))
                if not args.follow:
                    raise
                time.sleep(1)
    except KeyboardInterrupt:
        emit("[monitor] stopped by operator")
    finally:
        if console is not None:
            console.close()
        emit("[monitor] finished after %.1fs" % (time.monotonic() - start))


if __name__ == "__main__":
    main()
