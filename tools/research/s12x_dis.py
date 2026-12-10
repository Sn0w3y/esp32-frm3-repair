#!/usr/bin/env python3
"""Small S12X disassembler for FRM3 P-Flash dumps (research helper).

Capstone (M680X, CPU12 mode) handles the HCS12 instruction set; the S12X global-memory instructions
(prefix 0x18, e.g. GLDAB/GSTAB/GLDD, used by the FRM3 software for EEPROM access via GPAGE = 0x13)
are decoded here directly. EEPROM offsets are annotated (global 0x13_F000 + offset).

Usage:  python s12x_dis.py <pflash_dump_from_0x780000.bin> <file_offset_hex> <length_hex>
        pip install capstone
The dump is expected to start at global 0x78_0000 (as written by frm3_read.py dump 780000 80000);
file offset -> PPAGE = 0xE0 + offset // 0x4000, shown at the CPU address the page is mapped to.
"""
import sys

from capstone import CS_ARCH_M680X, CS_MODE_M680X_CPU12, Cs

G_EXT = {0xB6: "gldaa", 0xF6: "gldab", 0xFC: "gldd", 0xFE: "gldx", 0xFD: "gldy", 0x7A: "gstaa", 0x7B: "gstab",
         0x7C: "gstd", 0x7E: "gstx", 0x7D: "gsty", 0xB1: "gcmpa", 0xF1: "gcmpb", 0xBC: "gcpd", 0x72: "ginc",
         0x73: "gcom", 0x79: "grol"}
G_IDX = {0xA6: "gldaa", 0xE6: "gldab", 0xEC: "gldd", 0xEE: "gldx", 0xED: "gldy", 0x6A: "gstaa", 0x6B: "gstab",
         0x6C: "gstd", 0x6E: "gstx", 0x6D: "gsty", 0x62: "ginc", 0x63: "gcom"}
md = Cs(CS_ARCH_M680X, CS_MODE_M680X_CPU12)


def idx_len(pb):
    """Length of the CPU12 indexed postbyte plus extension bytes."""
    if (pb & 0x20) == 0:
        return 1                                  # n5,r
    if (pb & 0xE7) == 0xE3:
        return 3                                  # [n16,r]
    if (pb & 0xE4) == 0xE0:
        return 2 if (pb & 0x02) == 0 else 3       # n9,r / n16,r
    return 1                                      # accumulator offset, auto inc/dec, [D,r]


def dis(buf, base, start, end):
    i = start
    while i < end:
        b = buf[i:i + 6]
        if b[0] == 0x18 and b[1] in G_EXT:
            a = b[2] << 8 | b[3]
            note = f"   ; EEPROM 0x{a - 0xF000:03X}" if a >= 0xF000 else ""
            print(f"  {base + i - start:04X}: {b[:4].hex(' '):14s} {G_EXT[b[1]]} ${a:04X}{note}")
            i += 4
            continue
        if b[0] == 0x18 and b[1] in G_IDX:
            pb = b[2]
            ln = 2 + idx_len(pb)
            reg = "XYSP"[(pb >> 3) & 3] if pb & 0x20 else "XYSP"[(pb >> 6) & 3]
            if ln == 5 and (pb & 0xE7) == 0xE2:
                n = buf[i + 3] << 8 | buf[i + 4]
                note = f"   ; EEPROM 0x{n - 0xF000:03X}+{reg}" if n >= 0xF000 else ""
                print(f"  {base + i - start:04X}: {buf[i:i + ln].hex(' '):14s} {G_IDX[b[1]]} ${n:04X},{reg}{note}")
            else:
                print(f"  {base + i - start:04X}: {buf[i:i + ln].hex(' '):14s} {G_IDX[b[1]]} [indexed pb={pb:02X}]")
            i += ln
            continue
        ins = next(md.disasm(buf[i:i + 8], base + i - start), None)
        if ins is None:
            print(f"  {base + i - start:04X}: {b[:1].hex():14s} db")
            i += 1
            continue
        print(f"  {ins.address:04X}: {ins.bytes.hex(' '):14s} {ins.mnemonic} {ins.op_str}")
        i += ins.size


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    pf = open(sys.argv[1], "rb").read()
    fo, n = int(sys.argv[2], 16), int(sys.argv[3], 16)
    page = 0xE0 + fo // 0x4000
    local = (0xC000 if page == 0xFF else 0x8000) + (fo % 0x4000)
    print(f"file 0x{fo:X} = PPAGE {page:02X}, CPU address 0x{local:04X}")
    dis(pf, local, fo, fo + n)
