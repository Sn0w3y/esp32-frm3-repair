# Technical notes

All references are to the **NXP MC9S12XE-Family Reference Manual Rev. 1.25** unless stated otherwise.

## Chip
| | |
|---|---|
| MCU | MC9S12XEQ384MAG (LQFP-144), sold as XEQ384 but built on the XEQ512 die |
| PARTID (0x001A) | 0xC482 = mask set 2M25J or 3M25J (RM table 1-6) |
| BDM family ID (0x7FFF0F) | 0xC1 |
| Security | FSEC (0x0101) = 0xFE → SEC = 10 = unsecured, the flash is readable |
| Memory (global) | P-Flash 0x78_0000–0x79_FFFF + 0x7C_0000–0x7F_FFFF (384K variant, RM table 1-5), D-Flash 0x10_0000–0x10_7FFF (32 KB), EEE buffer RAM 0x13_F000–0x13_FFFF (4 KB), EEE NV info 0x12_0000 |

## BDM (chapter 7)
- 16 target cycles per bit; host '1' = low ~4 cycles, '0' = low 13 cycles; target samples at cycle 10.
- Target → host: host pulls low ≥ 2 cycles, releases before cycle 7, samples at cycle 10.
- Hardware read commands need ≥ 150 bus cycles between address and data (200 used), timeout after 512 cycles.
- After reset in special mode the BDM clock is the bus clock = OSCCLK / 2 (5.00 MHz with a 10 MHz crystal).
- The ESP32-S3 bit-bangs BKGD with the CPU cycle counter from IRAM inside a critical section. Every word is
  read twice; mismatches are re-read and decided by majority.
- Global accesses use the BDM global page register **BDMGPR (0x7FFF08, BGAE | page)** with READ_WORD /
  WRITE_WORD – no PPAGE/EPAGE juggling needed.

## Entering BDM without a RESET line
Holding BKGD low while the module is powered up, then releasing it ~300 ms later, latches MODC = 0 at the
rising edge of RESET → special single-chip mode, BDM active, CPU halted. Power-on detection: the line is
charged high for 3 µs and read back – an unpowered target pulls it low through its clamp diodes (or through the
level shifter's pull-up to the unpowered 5 V rail).

## Watchdog (COP) – chapter 11
In special mode the COP is running and resets the chip ~1.4 s after reset because the halted CPU never services
it. After a COP reset the chip comes back in **normal** mode (BKGD is high by then) and the module software runs.
Fix: write **COPCTL (0x003C) = 0x60** right after entry – RSBCK = 1 stops COP/RTI in active BDM, WRTMASK = 1 keeps
CR/WCOP unchanged. RSBCK is writable anytime in special modes.

## Do not read the D-Flash while the module software runs
Reads taken in normal mode (module software running, EEE engine active) were inconsistent – runs of `00`
instead of `FF`. RM 26.4.2: reading a flash block while a command runs on it (CCIF = 0) returns invalid data
with all-zero fields. Always read in special mode with the CPU halted and the COP frozen.

## Flash clock – FCLKDIV (chapter 26.3.2.1)
FDIV **divides OSCCLK** (not the bus clock) down to a FCLK of ~1 MHz (table 26-9). Row n covers
1.05·n … 1.05·(n+1) MHz. With a 10 MHz crystal FDIV = 0x09. The firmware measures the BDM clock via SYNC,
derives OSCCLK = 2 × BDM clock and refuses to run flash commands if FCLK would end up outside 0.8–1.05 MHz.
FCLKDIV is write-once per reset. (Deriving FDIV from the bus clock would give FDIV = 4 → 2 MHz FCLK on a
10 MHz crystal, i.e. wrong program/erase timing.)

## EEE (EEPROM emulation) – chapter 26.4.2.15 / .19 / .21
- **EEE query (0x15)** returns DFPART, ERPART, ECOUNT, dead/ready sector counts. Unpartitioned (lost) state:
  `DFPART = ERPART = ECOUNT = 0xFFFF, dead = ready = 0`. A healthy FRM3 reports `DFPART = 0, ERPART = 16`.
- **Full Partition D-Flash (0x0F)**, FCCOB = `0F00 / DFPART / ERPART`, FCCOBIX = 2 at launch: erases the whole
  D-Flash plus the EEE NV information register and programs DFPART/ERPART (each twice) at 0x12_0000.
  Only available in special single-chip mode.
- **Enable EEE (0x13)**: afterwards every write to the buffer RAM EEE partition (0x13_F000…) is tagged and
  copied into the D-Flash log by the memory controller. **ETAG (0x010C)** counts the outstanding words;
  ETAG = 0 and FSTAT.MGBUSY = 0 means everything is in flash. Writing 4 KB took ~1.1 s.
- During reset the memory controller loads the buffer RAM from the D-Flash log by itself – reading
  0x13_F000 after a power cycle is the final proof that the module will find its EEPROM.
- Each command is loaded into FCCOB, **read back and compared**, and only then launched (FSTAT = 0x80).
  Writes are restricted to COPCTL, FCLKDIV, FCCOBIX, FSTAT and FCCOB (plus BDMGPR and the EEE buffer RAM).

## D-Flash log format
- 128 blocks × 256 bytes. Header: `FACF xxxx` valid, `FFFF FFFF` empty, `FFFF xxxx` new.
- 63 records × 4 bytes: `(0xB800 | word index)` + 2 data bytes; mask `0xF800` = empty slot.
- **Old logs** (written by the module over years) contain many updates of the same words. They are decoded by
  replaying the ring from the block after the newest ("last") block – the community algorithm.
  Test module: 99 valid, 1 last, 3 new, 25 empty blocks; 6251 records for 1382 distinct words.
  Headers there were mostly `FACF FFFE`.
- **Fresh logs** written by the EEE engine right after a repair look different: headers `FACF 0000/0001`,
  the first record sits in block 127 slot 1 (slot 0 stays empty), several pre-formatted blocks
  (`FACF 0000`, no records), and **only words ≠ 0xFFFF get a record** (1330 records for 1330 non-FFFF words).
  The ring decoder misreads such a log (it stops at the first empty slot of a block), so the firmware and
  `eee_log.py` additionally decode by applying every valid record – exact as long as no word index repeats.

## FRM3 EEPROM contents (best effort)
- `DE AD BE EF` at 0x000, VIN at 0xFD3 (17 chars), production date at 0xFBB–0xFBE (BCD).
- Coding data mostly in 0x280–0x4B3 (read-only for the module software).
- Frequently rewritten operating data around 0x9B2–0xA2C.

### Lamp short-circuit lock (software 116030 of the tested FRM3R – may differ elsewhere!)
Found by disassembling the P-Flash (Capstone M680X/CPU12 plus own decoding of the S12X `0x18`-prefixed global
instructions, see `tools/research/s12x_dis.py`). The module software accesses the EEPROM through GPAGE = 0x13
(global address 0x13_F000 + offset).

| EEPROM | content |
|---|---|
| 0xA4E + n (n = 0…31) | status per lamp output, **bit 7 = output locked** (set by `ORAB #$80 / GSTAB $FA4E,X`) |
| 0xA71 + n (n = 0…31) | highest event count per output (copied from RAM 0x38DD + n when larger) |
| 0xA6E / 0xA91 + n (n = 0…2) | the same for three more outputs |

n is the lamp number of the FRM_70 diagnostic description (0x00 high beam left, 0x02 low beam left, 0x08 front
indicator left, …; MINI-specific outputs such as `R56_CS_ORANGE`, `R56_SML_…` are part of it). The software's reset routine
for one output clears both bytes and the RAM copies – that is what the diagnostic job
"reset short-circuit lock" does. `python tools/eee_log.py dflash.bin --lamps` prints the table.

## Things that did not work (so you don't have to try)
- 3.3 V on the FRM3 VCC pad: the MCU itself runs from 3.13 V, but the board's reset supervisor holds RESET low.
- 4.0 V: still held in reset. 5.0 V: released.
- Without the COP freeze the special mode lasts only ~1.4 s.
