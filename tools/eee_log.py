#!/usr/bin/env python3
"""Decode/analyse an FRM3 D-Flash dump (S12XE EEPROM-emulation log) into the 4 KB EEPROM image.

Usage:  python eee_log.py <dflash_32k.bin> [eeprom_out.bin] [--lamps] [--history]

Log format (128 blocks x 256 bytes):
  block header 4 bytes : FACF xxxx = valid, FFFF FFFF = empty, FFFF xxxx = new
  63 records x 4 bytes : (0xB800 | word_index) + 2 data bytes, 0xF800 mask = empty slot
Two decoders:
  ring  - replays the circular log starting after the newest block (community algorithm, see README credits);
          right for logs the module has written over its lifetime (many updates of the same word)
  all   - applies every valid record regardless of order; exact for a fresh log written in one go
          (no duplicate word indices), e.g. right after a repair
"""
import hashlib
import sys
from collections import Counter, defaultdict

NB, BS, HS, CS, CPB, EE = 128, 256, 4, 4, 63, 4096
EMPTY, NEW, VALID, LAST, INVALID = "empty", "new", "valid", "last", "INVALID"

# Lamp numbers of the FRM_70 diagnostic description (also used for MINI R5x FRM3)
LAMPS = ["FL_LINKS", "FL_RECHTS", "AL_LINKS", "AL_RECHTS", "BEGRL_LINKS", "BEGRL_RECHTS", "NSW_LINKS", "NSW_RECHTS",
         "FRA_LINKS_VORN", "FRA_RECHTS_VORN", "FRA_LINKS_HINTEN", "FRA_RECHTS_HINTEN", "R56_CS_ORANGE", "R56_CS_BLAU",
         "BREMSLICHT_LINKS", "BREMSLICHT_RECHTS", "BREMSLICHT_MITTE", "SL_BL_LINKS_1", "SL_BL_RECHTS_1",
         "E70_SL_BL_LINKS_2_R56_SML_LV_RH", "E70_SL_BL_RECHTS_2_R56_SML_RV_LH", "KZL", "INNENBELEUCHTUNG",
         "NSL_LINKS", "NSL_RECHTS", "RFL_LINKS", "RFL_RECHTS"]


def be16(b, o):
    return (b[o] << 8) | b[o + 1]


def classify(df):
    types, first_empty, bad = [INVALID] * NB, [-1] * NB, Counter()
    for b in range(NB):
        h0, h1 = be16(df, b * BS), be16(df, b * BS + 2)
        if h0 == 0xFFFF:
            types[b] = EMPTY if h1 == 0xFFFF else NEW
        elif h0 == 0xFACF:
            types[b] = VALID
    for b in range(NB):
        if types[b] != VALID:
            continue
        cb = b * BS + HS
        for i in range(CPB):
            c = be16(df, cb + i * CS) & 0xF800
            if c == 0xF800:
                types[b], first_empty[b] = LAST, i
                break
            if c != 0xB800:
                bad[b] += 1
    return types, first_empty, bad


def decode_ring(df):
    types, first_empty, bad = classify(df)
    lasts = [b for b in range(NB) if types[b] == LAST]
    endblock = lasts[0] if len(lasts) == 1 else -1
    if endblock < 0:
        best, bl, cs, cl = 0, 0, 0, 0
        for i in range(NB * 2):
            j = i % NB
            if types[j] in (EMPTY, NEW):
                if cl == 0:
                    cs = j
                cl += 1
                if cl > bl:
                    bl, best = cl, cs
            else:
                cl = 0
            if cl >= NB:
                break
        endblock = (best - 1) % NB if bl else NB - 1
    ee, hist = bytearray(b"\xff" * EE), defaultdict(list)
    for step in range(NB):
        b = (endblock + 1 + step) % NB
        if types[b] not in (VALID, LAST):
            continue
        cb = b * BS + HS
        for i in range(first_empty[b] if types[b] == LAST else CPB):
            info = be16(df, cb + i * CS)
            if info & 0xF800 != 0xB800:
                continue
            w = info & 0x07FF
            ee[w * 2:w * 2 + 2] = df[cb + i * CS + 2:cb + i * CS + 4]
            hist[w].append(be16(df, cb + i * CS + 2))
    return bytes(ee), dict(types=types, lasts=lasts, endblock=endblock, bad=bad, hist=hist)


def decode_all(df):
    ee, seen, dup, bad, n = bytearray(b"\xff" * EE), Counter(), 0, 0, 0
    for b in range(NB):
        o = b * BS
        if be16(df, o) != 0xFACF:
            continue
        for i in range(CPB):
            e = df[o + HS + i * CS:o + HS + i * CS + 4]
            if e == b"\xff\xff\xff\xff":
                continue
            info = be16(e, 0)
            if info & 0xF800 != 0xB800:
                bad += 1
                continue
            w = info & 0x07FF
            ee[w * 2:w * 2 + 2] = e[2:4]
            n += 1
            dup += 1 if seen[w] else 0
            seen[w] += 1
    return bytes(ee), dict(entries=n, words=len(seen), duplicates=dup, bad=bad)


def info(ee):
    vin = "".join(chr(c) if 0x20 <= c < 0x7F else "?" for c in ee[0xFD3:0xFD3 + 17])
    return (f"magic {ee[0:4].hex().upper()} ({'ok' if ee[:4] == bytes.fromhex('DEADBEEF') else 'NOT DEADBEEF'}), "
            f"VIN {vin}, production date {ee[0xFBE]:02x}.{ee[0xFBD]:02x}.{ee[0xFBB]:02x}{ee[0xFBC]:02x}")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        sys.exit(__doc__)
    df = open(args[0], "rb").read()
    if len(df) != NB * BS:
        sys.exit("expected a 32768-byte D-Flash dump")
    ring, meta = decode_ring(df)
    alle, meta_all = decode_all(df)
    t = meta["types"]
    print(f"{args[0]}  MD5 {hashlib.md5(df).hexdigest()}")
    print("block types:", dict(Counter(t)))
    sym = {EMPTY: ".", NEW: "n", VALID: "V", LAST: "L", INVALID: "X"}
    for r in range(0, NB, 64):
        print(f"  {r:3d}-{r + 63:3d}: " + "".join(sym[x] for x in t[r:r + 64]))
    print(f"end block {meta['endblock']}, 'last' blocks {meta['lasts']}, blocks with invalid records {dict(meta['bad'])}")
    print(f"collect-all: {meta_all['entries']} records, {meta_all['words']} words, {meta_all['duplicates']} duplicates")
    fresh = meta_all["duplicates"] == 0 and meta_all["bad"] == 0
    ee = alle if fresh and alle[:4] == bytes.fromhex("DEADBEEF") and ring != alle else ring
    print(f"decoder used: {'collect-all (fresh log)' if ee is alle and ee != ring else 'ring replay'}")
    print("EEPROM:", info(ee))
    if "--history" in sys.argv:
        print("most frequently written EEPROM words (offset: count, last values):")
        for w, v in sorted(meta["hist"].items(), key=lambda kv: -len(kv[1]))[:15]:
            print(f"  0x{w * 2:03X}: {len(v):5d}x  {' '.join('%04X' % x for x in v[-6:])}")
    if "--lamps" in sys.argv:
        print("Lamp short-circuit data (verified by disassembly for FRM3R software 116030 only – other software")
        print("versions may use a different layout!): status 0xA4E+n (bit7 = output locked), counter 0xA71+n")
        for n in range(32):
            st, cnt = ee[0xA4E + n], ee[0xA71 + n]
            name = LAMPS[n] if n < len(LAMPS) else "-"
            flag = "LOCKED" if st != 0xFF and st & 0x80 else ""
            if st or cnt:
                print(f"  0x{n:02X} {name:32s} status 0x{st:02X} counter {cnt:3d} {flag}")
        for n in range(3):
            st, cnt = ee[0xA6E + n], ee[0xA91 + n]
            if st or cnt:
                print(f"  group2[{n}]{'':27s} status 0x{st:02X} counter {cnt:3d} {'LOCKED' if st != 0xFF and st & 0x80 else ''}")
    if len(args) > 1:
        open(args[1], "wb").write(ee)
        print(f"EEPROM written: {args[1]}  MD5 {hashlib.md5(ee).hexdigest()}")


if __name__ == "__main__":
    main()
