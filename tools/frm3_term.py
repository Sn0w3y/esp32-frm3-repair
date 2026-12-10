#!/usr/bin/env python3
"""Send commands to the ESP32 FRM3 tool and print the answers.

Usage:  python frm3_term.py <port> <command> [<command> ...]
Each command runs until the device prints its prompt (or a timeout).
'_' inside a command is sent as a space (handy on Windows shells):  rb_B  ->  "rb B"

Examples:
  python frm3_term.py COM5 help
  python frm3_term.py /dev/ttyACM0 start eeequery flash
  python frm3_term.py COM5 autofix
"""
import sys
import time

import serial

TIMEOUTS = {"autofix": 900.0, "verify": 300.0, "start": 200.0, "backup": 900.0, "repair": 120.0, "reset": 15.0}


def open_port(port):
    for _ in range(50):
        try:
            s = serial.Serial()
            s.port, s.baudrate, s.timeout = port, 115200, 0.05
            s.dtr = False
            s.rts = False
            s.open()
            return s
        except serial.SerialException:
            time.sleep(0.2)
    sys.exit(f"cannot open {port}")


def run(s, cmd, timeout):
    s.write((cmd + "\r\n").encode())
    end, buf = time.time() + timeout, b""
    while time.time() < end:
        chunk = s.read(4096)
        if chunk:
            buf += chunk
            sys.stdout.write(chunk.decode("utf-8", "replace"))
            sys.stdout.flush()
            if buf.rstrip(b" ").endswith(b"\n>"):
                break
    return buf


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:
        pass
    s = open_port(sys.argv[1])
    time.sleep(0.3)
    s.reset_input_buffer()
    for c in sys.argv[2:]:
        c = c.replace("_", " ")
        run(s, c, TIMEOUTS.get(c.split()[0], 5.0))
    s.close()
    print()


if __name__ == "__main__":
    main()
