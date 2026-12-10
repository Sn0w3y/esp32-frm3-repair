# Procedure

## 0. Before you start
- Remove the FRM3 from the car, open the housing, find the VCC / GND / BKGD pads on the back side
  ([hardware.md](hardware.md)).
- Bench supply set to **5.00 V**, current limit ~0.2 A, output **off**.
- Flash the firmware once: `cd firmware && pio run -t upload` (PlatformIO), or with esptool:
  ```
  esptool --chip esp32s3 --port <PORT> --baud 460800 write_flash -z --flash_mode dio --flash_freq 80m --flash_size 16MB \
    0x0000 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
  ```
  (the four files are in `firmware/.pio/build/esp32s3/` after `pio run`; `boot_app0.bin` comes with the
  Arduino-ESP32 framework package).
- Python tools: `pip install pyserial`.

## 1. Standalone autofix
1. Connect ESP32 GND, supply GND and FRM3 GND; GPIO4 → (1 kΩ) → BKGD; supply + → VCC pad.
2. Power the ESP32 via USB. Supply stays **off**.
3. Hold **BOOT** for 2 s (or `python tools/frm3_term.py <port> autofix`).
4. LED **blue** → switch the supply **on** (you have 2 minutes). If the LED turns magenta, the FRM3 was
   already powered: switch it off, the tool waits and continues.
5. The tool now
   - enters BDM, freezes the watchdog, identifies the chip (PARTID 0xC48x, unsecured),
   - sets the flash clock from the measured oscillator frequency,
   - runs the **EEE query** (flash command 0x15),
   - reads the D-Flash **three times**, compares, stores `dflash_<n>.bin` on the ESP32 and verifies the file,
   - decodes the log to the 4 KB EEPROM image (must start with `DE AD BE EF`),
   - if the partition is fine (`DFPART=0, ERPART=16`): stops – LED cyan, nothing written,
   - if the partition is lost (`DFPART=FFFF, ERPART=FFFF`): stores `eeprom_<n>.bin`, LED pink, runs
     Full Partition (0/16), Enable EEE, writes the image into the EEE buffer RAM, waits until the EEE engine
     has flushed everything (ETAG = 0), compares the buffer RAM, re-reads the new D-Flash log and checks that it
     decodes to the same image → LED green.
6. Logs with corrupt records are not repaired automatically; inspect the backup and use `autofix force` if you
   are sure.

## 2. Verify after a power cycle
Switch the supply off, run `verify` (or `python tools/frm3_term.py <port> verify`), switch on at the blue LED.
The chip loads its EEPROM from the new log on its own during reset; the tool checks partition 0/16, compares the
EEE buffer RAM with the decoded D-Flash log and the flash error flags → LED green.

## 3. Get your backups
```
python tools/frm3_term.py <port> files
python tools/frm3_read.py <port> get dflash_1.bin dflash_1.bin
python tools/frm3_read.py <port> get eeprom_1.bin eeprom_1.bin
python tools/eee_log.py dflash_1.bin eeprom_check.bin --history --lamps
```
Keep them – they are the only copy of the module's original state.

## 4. Back into the car
Disconnect everything, close the housing, install the module with a **charged battery / battery charger**
connected (no jump start). Clear the fault memory. If the one-touch window function does not work, normalise the
windows (fully up and hold the switch for a few seconds).

## Manual / PC-assisted path
```
python tools/frm3_term.py <port> start                        # blue LED -> supply on
python tools/frm3_term.py <port> eeequery flash
python tools/frm3_term.py <port> backup_full                  # D-Flash 3x + P-Flash 2x into LittleFS
python tools/frm3_read.py <port> dump 100000 8000 dflash.bin  # or read directly to the PC
python tools/eee_log.py dflash.bin eeprom.bin
python tools/frm3_put.py <port> eeprom eeprom.bin             # prints the CRC32
python tools/frm3_term.py <port> repair_<CRC32>_YES           # DESTRUCTIVE (needs 'start' before, same session)
```
`frm3_term.py` sends `_` as a space so commands survive Windows shells.

## Useful console commands
`start`, `reset`, `sync`, `ident`, `cop`, `clock`, `eeequery`, `flash`, `backup [full]`, `decode [file]`,
`dump <addr> <len>`, `files`, `get <f>`, `rm <f>`, `rb/rw/rbd <hex>`, `sample <n>`, `measure`, `pins`,
`release`, `shiftertest` – see `help`.
