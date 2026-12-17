#!/usr/bin/env python3
"""
Watch an ESP32's serial output and save only the failures.

Shows every line on screen as usual, but writes to the log file only when a
failure line appears: the lines just before it (what was happening), the
failure itself, and the lines just after it (whether recovery worked).

Usage (close idf.py monitor first, only one program can hold the port):
  python tools/fail_logger.py COM5 anchor
  python tools/fail_logger.py COM7 tag
"""
import argparse
import collections
import datetime
import re
import sys

import serial  # pyserial, already installed in the ESP-IDF Python environment

FAIL_PATTERNS = re.compile(
    r"link lost|PLL re-lock|full reinit|reinit failed|radio stuck|"
    r"FINAL late|TX done wait timeout|TX START FAILED|Guru Meditation|abort\(\)|rst:0x"
)
ANSI = re.compile(r"\x1b\[[0-9;]*m")  # strip ESP-IDF log colours


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", help="serial port, e.g. COM5")
    ap.add_argument("name", help="board name used in the file name, e.g. anchor")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--before", type=int, default=15, help="lines kept before a failure")
    ap.add_argument("--after", type=int, default=15, help="lines kept after a failure")
    ap.add_argument("--quiet", action="store_true", help="show only failures on screen")
    args = ap.parse_args()

    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    path = f"fail_{args.name}_{stamp}.log"
    before = collections.deque(maxlen=args.before)
    after_left = 0
    failures = 0

    ser = serial.Serial(args.port, args.baud, timeout=1)
    # Opening the port can toggle DTR/RTS and reset some boards; keep them released.
    ser.dtr = False
    ser.rts = False
    print(f"[fail_logger] {args.port} -> {path} (Ctrl+C to stop)")

    with open(path, "a", encoding="utf-8") as log:
        try:
            while True:
                raw = ser.readline()
                if not raw:
                    continue
                line = ANSI.sub("", raw.decode("utf-8", errors="replace")).rstrip()
                now = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                entry = f"{now}  {line}"

                is_fail = bool(FAIL_PATTERNS.search(line))
                if not args.quiet or is_fail:
                    print(entry, flush=True)

                if is_fail:
                    if after_left == 0:  # new failure block
                        failures += 1
                        log.write(f"\n===== failure {failures} at {now} =====\n")
                        for b in before:
                            log.write(b + "\n")
                        before.clear()
                    log.write(entry + "   <<<\n")
                    after_left = args.after
                    log.flush()
                elif after_left > 0:
                    log.write(entry + "\n")
                    after_left -= 1
                    if after_left == 0:
                        log.write("===== end =====\n")
                    log.flush()
                else:
                    before.append(entry)
        except KeyboardInterrupt:
            print(f"\n[fail_logger] stopped, {failures} failure(s) saved in {path}")
        finally:
            ser.close()


if __name__ == "__main__":
    sys.exit(main())