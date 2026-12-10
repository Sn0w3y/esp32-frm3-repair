#!/usr/bin/env python3
"""Upload data to the ESP32 FRM3 tool.

Usage:
  python frm3_put.py <port> file   <local.bin> <name_on_esp32>   store a file in LittleFS (e.g. a D-Flash dump
                                                                  to run 'decode <name>' on the device)
  python frm3_put.py <port> eeprom <eeprom_4k.bin>               load a 4 KB EEPROM image into RAM for
                                                                  'repair <crc32> YES' (the CRC is printed)
"""
import sys
import time
import zlib

import serial


def cmd(s, c, timeout=3.0):
    s.write((c + "\r\n").encode())
    end, buf = time.time() + timeout, b""
    while time.time() < end:
        chunk = s.read(4096)
        if chunk:
            buf += chunk
            if buf.rstrip(b" ").endswith(b"\n>"):
                break
    return buf.decode("utf-8", "replace")


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    port, mode, path = sys.argv[1], sys.argv[2], sys.argv[3]
    data = open(path, "rb").read()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    s = serial.Serial()
    s.port, s.baudrate, s.timeout, s.dtr, s.rts = port, 115200, 0.05, False, False
    s.open()
    time.sleep(0.3)
    s.reset_input_buffer()
    if mode == "file":
        name = sys.argv[4]
        if "ok" not in cmd(s, f"put {name}"):
            sys.exit("put failed")
        for off in range(0, len(data), 48):
            if "ok" not in cmd(s, "pl " + data[off:off + 48].hex().upper()).split("\n", 1)[-1]:
                sys.exit(f"upload failed at 0x{off:X}")
        r = cmd(s, f"putend {crc:08X}")
        print(r.strip().splitlines()[-2] if r.strip() else r)
    elif mode == "eeprom":
        if len(data) != 4096 or data[:4] != bytes.fromhex("DEADBEEF"):
            sys.exit("expected a 4096-byte FRM3 EEPROM image starting with DE AD BE EF")
        for off in range(0, 4096, 32):
            if "ok" not in cmd(s, f"eeline {off:X} {data[off:off + 32].hex().upper()}").split("\n", 1)[-1]:
                sys.exit(f"eeline 0x{off:X} failed")
        print(cmd(s, "eecrc").strip().splitlines()[-2])
        print(f"local CRC32 {crc:08X} -> to write it: python frm3_term.py {port} start  then  repair_{crc:08X}_YES")
    else:
        sys.exit(__doc__)
    s.close()


if __name__ == "__main__":
    main()
