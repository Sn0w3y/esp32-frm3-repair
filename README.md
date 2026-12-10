# ESP32 FRM3 Repair

[![build](https://github.com/Sn0w3y/esp32-frm3-repair/actions/workflows/build.yml/badge.svg)](https://github.com/Sn0w3y/esp32-frm3-repair/actions/workflows/build.yml)

Standalone repair tool for bricked **BMW / MINI FRM3 footwell modules** (Freescale/NXP **MC9S12XEQ384**),
built on a cheap **ESP32-S3** board. It talks to the microcontroller through its one-wire **BDM** debug
interface, backs up the flash, decodes the emulated EEPROM and restores it through the chip's own EEE engine.

> Typical FRM3 failure: after a flat battery, jump start or a voltage drop during coding the module is dead
> (no lights, indicators, windows, no diagnosis). The EEPROM data itself is usually still intact in the
> D-Flash – what is lost is the **EEE partition information**, so the chip can no longer start its EEPROM
> emulation. This tool detects exactly that and fixes it.

**Status:**
- The repair procedure (same BDM layer and the same flash command sequence) was carried out and verified on a
  MINI R56 FRM3R (PL3 FRM3R, Lear, MC9S12XEQ384MAG, mask set 2M25J/3M25J, 10 MHz crystal): partition lost
  (`FFFF/FFFF`) → restored → after a power cycle the chip loads the original EEPROM from the new log.
- The on-device log decoder is unit-tested on that module's real logs (before and after the repair, both decode
  to the identical EEPROM) – see `firmware/test/`.
- Release 1.0 (refactored code, standalone autofix with LittleFS backups) runs on an ESP32-S3-N16R8: on-device
  decoding of both logs, LittleFS backups, file up-/download and all safety guards were tested on hardware
  (without a module attached). Reports from complete autofix runs and other FRM3 variants are welcome.

## Features
- **Standalone autofix** – hold the BOOT button for 2 s, follow the RGB LED, no PC needed:
  power-on entry into BDM → chip checks → EEE partition query → **3 identical D-Flash reads stored on the
  ESP32** → on-device log decoding → repair (only if the partition is really lost) → verification
- Backups (D-Flash, optionally P-Flash) are kept in the ESP32's 16 MB flash (LittleFS) and can be downloaded later
- No RESET wire needed: BDM entry by holding BKGD low while you switch the bench supply on
- Watchdog (COP) frozen in BDM, flash clock derived from the **measured** oscillator frequency
- Every flash command is read back before launch; register writes are limited to a small whitelist
- PC tools (Python) for dumps, decoding/analysis and manual/PC-assisted repair

## What you need
| | |
|---|---|
| ESP32-S3 dev board | e.g. ESP32-S3-DevKitC-1 **N16R8** (16 MB flash, WS2812 RGB LED on GPIO48, BOOT button) |
| Bench power supply | **5.00 V**, current limit ~0.2 A (the FRM3 draws ~20–30 mA in BDM) |
| 3–4 wires / pogo pins | to the VCC, GND and BKGD pads on the back of the FRM3 PCB |
| recommended | 1 kΩ series resistor in the BKGD line, or a BSS138 level shifter (see [hardware](docs/hardware.md)) |

## Quick start
1. Build and flash the firmware (`firmware/`, PlatformIO): `pio run -t upload`
2. Wire it up ([docs/hardware.md](docs/hardware.md)): bench supply 5.00 V → FRM3 **VCC** pad, supply GND +
   ESP32 GND → FRM3 **GND** pad, ESP32 **GPIO4** → FRM3 **BKGD** pad. Nothing on the vehicle connector.
3. Bench supply **OFF**, ESP32 powered via USB (PC or power bank).
4. **Hold BOOT for 2 s** (or type `autofix` in a serial terminal, 115200 baud). When the LED turns **blue**,
   switch the bench supply **ON**. Wait.
5. Result: **green** = repaired and verified · **cyan** = partition was fine, nothing written, backup saved ·
   **red** = error (see console output, nothing is written unless all checks pass).
6. Power-cycle and run `verify` (LED blue → supply ON → green).
7. Download the backups: `python tools/frm3_read.py <port> get dflash_1.bin dflash_1.bin`

Full walkthrough incl. the manual/PC path: [docs/procedure.md](docs/procedure.md).
Background, register details and findings: [docs/technical-notes.md](docs/technical-notes.md).

### LED codes
| LED | meaning |
|---|---|
| blue | switch the bench supply **ON** now |
| magenta | the FRM3 is already powered – switch the supply **OFF** first |
| yellow | reading / backing up |
| pink | **writing – do not switch off** |
| green | OK |
| cyan | partition intact, nothing to repair (backup saved) |
| red | error – details on the serial console |

## Repository layout
```
firmware/   ESP32-S3 firmware (PlatformIO, Arduino): BDM host, FRM3 logic, CLI, autofix
            test/ host unit test for the EEE log decoder
tools/      Python: frm3_term.py, frm3_read.py, frm3_put.py, eee_log.py, research/s12x_dis.py
docs/       hardware, procedure, technical notes
```

## Safety
- Writing is **destructive for the D-Flash**. The autofix only writes after three identical D-Flash reads were
  stored and verified on the ESP32, and only if the EEE query reports the lost-partition state (`FFFF/FFFF`).
- The P-Flash (module software) is never written by this tool.
- Feeding 5 V directly into the BKGD line of an ESP32 is outside the ESP32 specification. It worked here
  because the S12X BKGD pin only has a weak pull-up (25–50 kΩ), but a 1 kΩ series resistor or a level
  shifter is the better choice.
- Use at your own risk. Keep your backups.

## Credits
- [MSkjel/arduino_frm3_bdm](https://github.com/MSkjel/arduino_frm3_bdm) (MIT) – Arduino-based FRM3 BDM tool;
  pointed out the COP freeze via COPCTL and the EEE-engine restore workflow.
- [tomvleeuwen/dflash_to_eeprom](https://gitlab.com/tomvleeuwen/dflash_to_eeprom) – the D-Flash log decoding
  algorithm (re-implemented here).
- NXP MC9S12XE-Family Reference Manual Rev. 1.25 – BDM (chapter 7), CRG/COP (chapter 11),
  384K flash module (chapter 26).

## License
MIT – see [LICENSE](LICENSE). Not affiliated with BMW, MINI, Lear or NXP. Firmware dumps of the module are
not part of this repository and must not be shared.

---

## Kurzfassung (Deutsch)
Standalone-Reparatur für „tote“ FRM3-Fußraummodule (BMW/MINI, MC9S12XEQ384) mit einem ESP32-S3.
Ursache ist fast immer die verlorene **EEE-Partition** (z. B. nach Starthilfe); die EEPROM-Daten im D-Flash sind
meist noch da. Ablauf: Labornetzteil 5,00 V an VCC-Pad, GND verbinden, GPIO4 an BKGD (besser über 1 kΩ),
Netzteil aus, **BOOT 2 s halten**, bei **blauer LED** Netzteil einschalten → **grün** = repariert und geprüft,
**türkis** = nichts zu tun, **rot** = Fehler. Sicherungen (D-Flash 3× gelesen) liegen danach auf dem ESP32.
Details in [docs/](docs/).
