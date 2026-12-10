#!/usr/bin/env python3
"""Read memory from the FRM3 (via BDM) or a backup file from the ESP32 into a local file.

Usage:
  python frm3_read.py <port> dump <start_hex> <len_hex> <out.bin>    e.g. dump 100000 8000 dflash.bin
  python frm3_read.py <port> get  <file_on_esp32>  <out.bin>         e.g. get dflash_1.bin dflash_1.bin

Useful ranges (global addresses):
  D-Flash (EEE log)      100000  8000
  EEE buffer RAM         13F000  1000
  P-Flash (XEQ384)       780000 80000   (0x7A0000-0x7BFFFF is unused on the 384K part)

Every line carries a checksum, the device sends a CRC32 at the end; both are verified.
For 'dump' run 'start' first (python frm3_term.py <port> start).
"""
import hashlib
import sys
import time
import zlib

import serial


def receive(s, start, length, timeout=1200, initial=b""):
    data = bytearray(b"\xff" * length)
    seen = bytearray(length // 32)
    bad, dev, t0, buf, last = 0, None, time.time(), initial, 0
    first = True
    while time.time() - t0 < timeout and dev is None:
        chunk = s.read(65536)
        if not chunk and not (first and buf):
            continue
        first = False
        buf += chunk
        *lines, buf = buf.split(b"\n")
        for raw in lines:
            ln = raw.decode("ascii", "replace").strip()
            if ln.startswith("@"):
                try:
                    a_s, d_s, c_s = ln[1:].split(" ")
                    a, d, c = int(a_s, 16), bytes.fromhex(d_s), int(c_s, 16)
                    ok = len(d) == 32 and ((a >> 16) + (a >> 8) + a + sum(d) + c) & 0xFF == 0 and start <= a < start + length
                except ValueError:
                    ok = False
                if not ok:
                    bad += 1
                    continue
                data[a - start:a - start + 32] = d
                seen[(a - start) // 32] = 1
                done = sum(seen) * 32
                if length >= 0x10000 and done - last >= length // 8:
                    last = done
                    print(f"  {done // 1024}/{length // 1024} KB", flush=True)
            elif ln.startswith("DUMPENDE"):
                p = ln.split()
                dev = (int(p[1], 16), int(p[3]), int(p[5]) if len(p) > 5 else 0)
            elif ln.lower().startswith(("no such file", "run 'start'", "invalid range")):
                sys.exit("device: " + ln)
    crc = zlib.crc32(bytes(data)) & 0xFFFFFFFF
    ok = dev is not None and dev[0] == crc and dev[1] == 0 and seen.count(0) == 0 and bad == 0
    return ok, bytes(data), dev, seen.count(0), bad


def main():
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    port, mode = sys.argv[1], sys.argv[2]
    s = serial.Serial()
    s.port, s.baudrate, s.timeout, s.dtr, s.rts = port, 115200, 0.2, False, False
    s.open()
    time.sleep(0.3)
    s.reset_input_buffer()
    rest = b""
    if mode == "dump":
        start, length, out = int(sys.argv[3], 16), int(sys.argv[4], 16), sys.argv[5]
        length = (length + 31) & ~31
        s.write(f"dump {start:X} {length:X}\r\n".encode())
    elif mode == "get":
        name, out = sys.argv[3], sys.argv[4]
        s.write(f"get {name}\r\n".encode())
        # learn the length from the DUMPSTART line
        t0, buf = time.time(), b""
        while b"DUMPSTART" not in buf and time.time() - t0 < 10:
            buf += s.read(256)
        while b"\n" not in buf[buf.find(b"DUMPSTART"):] and time.time() - t0 < 10:
            buf += s.read(256)
        try:
            head = buf[buf.index(b"DUMPSTART"):]
            line = head.split(b"\n")[0].split()
            start, length = int(line[1], 16), int(line[2], 16)
            rest = head[head.index(b"\n") + 1:]  # data lines that arrived together with the header
        except ValueError:
            sys.exit("no DUMPSTART from device: " + buf.decode("utf-8", "replace"))
    else:
        sys.exit(__doc__)
    ok, data, dev, missing, bad = receive(s, start, length, initial=rest)
    s.close()
    open(out, "wb").write(data)
    print(f"{out}: {len(data)} bytes, MD5 {hashlib.md5(data).hexdigest()}")
    print(f"missing lines {missing}, bad lines {bad}, device: {dev} -> {'OK' if ok else 'ERROR'}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
