#!/usr/bin/env python3
"""Print the board's log for some seconds (idf.py monitor needs a terminal; this does not). Opening the port restarts
most boards.

    scripts/monitor.py [--port PORT] [--seconds 30] [--reset] [--until TEXT]
"""

import argparse
import os
import re
import sys
import time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("--port", default=os.environ.get("ESPPORT", "/dev/cu.usbserial-0001"))
ap.add_argument("--seconds", type=float, default=30)
ap.add_argument("--reset", action="store_true", help="restart the board first")
ap.add_argument("--until", help="stop at the first line with this text")
ap.add_argument("--grep", help="only lines matching this regular expression")
a = ap.parse_args()

s = serial.Serial()
s.port, s.baudrate, s.timeout = a.port, 115200, 0.2
s.dtr = s.rts = False  # on these boards the two lines drive EN and GPIO0: leave the board running
s.open()
if a.reset:
    s.rts = True
    time.sleep(0.1)
    s.rts = False
end, line = time.monotonic() + a.seconds, b""
while time.monotonic() < end:
    line += s.read(256)
    *done, line = line.split(b"\n")
    for raw in done:
        text = raw.decode("ascii", "ignore").strip()
        if not text or (a.grep and not re.search(a.grep, text)):
            continue
        print(text, flush=True)
        if a.until and a.until in text:
            sys.exit(0)
sys.exit(1 if a.until else 0)
