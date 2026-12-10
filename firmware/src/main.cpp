// ESP32-S3 standalone FRM3 repair tool
// Reads, backs up and repairs the EEPROM emulation (EEE) of BMW/MINI FRM3 footwell modules
// (Freescale/NXP MC9S12XEQ384) through the BDM interface.
//
// Wiring (see docs/hardware.md):  GPIO4 -> BKGD, GND -> GND, FRM3 VCC pad <- 5.00 V bench supply
// Optional: GPIO6 -> RESET (only for the 'reset' entry method)
#include <Arduino.h>
#include <LittleFS.h>
#include "bdm.h"
#include "frm3.h"
#include "console.h"

#define FW_VERSION "1.0.0"

static const int PIN_RGB = 48;     // WS2812 on ESP32-S3-DevKitC-1 style boards
static const int PIN_BUTTON = 0;   // BOOT button: hold 2 s -> autofix

// ---------------------------------------------------------------- console (USB-Serial-JTAG + UART0)
class DualPrint : public Print {
 public:
  size_t write(uint8_t c) override { Serial0.write(c); Serial.write(c); return 1; }
  size_t write(const uint8_t *b, size_t n) override { Serial0.write(b, n); Serial.write(b, n); return n; }
};
static DualPrint dual;
Print &con = dual;

// ---------------------------------------------------------------- status LED
enum class Led { OFF, WAIT_ON, SWITCH_OFF, WORKING, WRITING, OK, NOTHING_TO_DO, ERROR };
static void led(Led s) {
  switch (s) {
    case Led::OFF: neopixelWrite(PIN_RGB, 0, 0, 0); break;
    case Led::WAIT_ON: neopixelWrite(PIN_RGB, 0, 0, 40); break;        // blue: switch the supply ON
    case Led::SWITCH_OFF: neopixelWrite(PIN_RGB, 40, 0, 40); break;    // magenta: switch the supply OFF
    case Led::WORKING: neopixelWrite(PIN_RGB, 40, 30, 0); break;       // yellow: reading / backup
    case Led::WRITING: neopixelWrite(PIN_RGB, 40, 0, 20); break;       // pink: writing – do not power off
    case Led::OK: neopixelWrite(PIN_RGB, 0, 40, 0); break;             // green: repaired + verified
    case Led::NOTHING_TO_DO: neopixelWrite(PIN_RGB, 0, 30, 30); break; // cyan: partition fine, backup saved
    case Led::ERROR: neopixelWrite(PIN_RGB, 40, 0, 0); break;          // red: error
  }
}

// ---------------------------------------------------------------- helpers
static uint32_t crc32(const uint8_t *d, size_t n, uint32_t crc = 0) {
  crc = ~crc;
  while (n--) {
    crc ^= *d++;
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

static uint8_t dfA[frm3::DFLASH_SIZE], dfB[frm3::DFLASH_SIZE];
static uint8_t eeImg[frm3::EEE_SIZE];
static bool eeImgValid = false;
static uint8_t eeLines[128];

// ---------------------------------------------------------------- storage (LittleFS)
static bool fsOk = false;

static int nextIndex() {
  int maxIdx = 0;
  File root = LittleFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    String n = f.name();
    int us = n.lastIndexOf('_'), dot = n.lastIndexOf('.');
    if (us > 0 && dot > us) maxIdx = max(maxIdx, (int)n.substring(us + 1, dot).toInt());
  }
  return maxIdx + 1;
}

static bool saveFile(const String &name, const uint8_t *d, size_t n) {
  if (!fsOk) return false;
  File f = LittleFS.open("/" + name, "w");
  if (!f) return false;
  size_t w = f.write(d, n);
  f.close();
  // read back and verify
  f = LittleFS.open("/" + name, "r");
  uint32_t c = 0;
  uint8_t buf[512];
  size_t total = 0;
  while (f && f.available()) {
    size_t r = f.read(buf, sizeof(buf));
    c = crc32(buf, r, c);
    total += r;
  }
  if (f) f.close();
  bool ok = w == n && total == n && c == crc32(d, n);
  con.printf("  saved %s (%u bytes, CRC32 %08lX) %s\n", name.c_str(), (unsigned)n, (unsigned long)crc32(d, n),
             ok ? "verified" : "VERIFY FAILED");
  return ok;
}

// Hex line format shared by 'dump' and 'get': "@AAAAAA <64 hex> CC" (CC = two's complement sum)
static void printLine(uint32_t a, const uint8_t *line) {
  char txt[100];
  uint8_t sum = (uint8_t)((a >> 16) + (a >> 8) + a);
  int n = snprintf(txt, sizeof(txt), "@%06lX ", (unsigned long)a);
  for (int i = 0; i < 32; ++i) { n += snprintf(txt + n, sizeof(txt) - n, "%02X", line[i]); sum += line[i]; }
  snprintf(txt + n, sizeof(txt) - n, " %02X\n", (uint8_t)(0x100 - sum));
  Serial.print(txt);
}

// ---------------------------------------------------------------- BDM entry
static bool doSync(bool verbose) {
  const char *e = bdm::sync();
  if (e) { con.printf("SYNC error: %s\n", e); return false; }
  if (verbose) {
    double f = bdm::bdmClockMHz();
    con.printf("SYNC: BDM clock %.3f MHz -> oscillator ~%.2f MHz\n", f, 2 * f);
  }
  return true;
}

// Power-on entry incl. watchdog freeze and identification. Returns false on any problem.
static bool startViaPower(frm3::ChipInfo &ci, bool waitForOff) {
  uint32_t det = 0;
  uint32_t t0 = millis();
  for (;;) {
    led(Led::WAIT_ON);
    con.println(">>> Switch the bench supply ON now (LED blue) <<<");
    auto r = bdm::enterViaPowerOn(120000, det);
    if (r == bdm::PowerEntry::OK) break;
    if (r == bdm::PowerEntry::TIMEOUT) { con.println("No power detected within 120 s."); led(Led::ERROR); return false; }
    // already powered
    if (!waitForOff || millis() - t0 > 180000) {
      con.println("BKGD reads HIGH: the FRM is already powered (or BKGD is not connected). Switch the supply OFF and retry.");
      led(Led::ERROR);
      return false;
    }
    led(Led::SWITCH_OFF);
    con.println(">>> Switch the bench supply OFF (LED magenta) <<<");
    while (millis() - t0 < 180000) {
      uint32_t d;
      delay(1000);
      // probe: enterViaPowerOn returns ALREADY_POWERED immediately while the target is on
      if (bdm::enterViaPowerOn(1, d) != bdm::PowerEntry::ALREADY_POWERED) break;
    }
  }
  led(Led::WORKING);
  con.printf("Power detected after %lu ms\n", (unsigned long)det);
  if (!doSync(true)) { led(Led::ERROR); return false; }
  frm3::freezeCop(true);  // COP would reset the chip ~1.4 s after reset otherwise
  if (!frm3::identify(ci, true)) { led(Led::ERROR); return false; }
  return true;
}

// ---------------------------------------------------------------- read helpers
static bool readDflashStable(int passes) {
  uint32_t rt = 0, er = 0;
  con.printf("Reading D-Flash %dx ...\n", passes);
  if (!bdm::readGlobal(frm3::DFLASH_GLOBAL, dfA, frm3::DFLASH_SIZE, rt, er) || er) {
    con.printf("  read 1 failed (errors %lu)\n", (unsigned long)er);
    return false;
  }
  for (int p = 2; p <= passes; ++p) {
    if (!bdm::readGlobal(frm3::DFLASH_GLOBAL, dfB, frm3::DFLASH_SIZE, rt, er) || er) {
      con.printf("  read %d failed\n", p);
      return false;
    }
    if (memcmp(dfA, dfB, frm3::DFLASH_SIZE) != 0) { con.printf("  read %d differs from read 1 -> unstable!\n", p); return false; }
  }
  con.printf("  %d identical reads, CRC32 %08lX, retries %lu\n", passes, (unsigned long)crc32(dfA, frm3::DFLASH_SIZE),
             (unsigned long)rt);
  return true;
}

static bool backupPflash(int idx) {
  if (!fsOk) return false;
  String name = "pflash_" + String(idx) + ".bin";
  static uint8_t chunk[4096], chk[4096];
  uint32_t rt = 0, er = 0, c = 0;
  con.println("Reading P-Flash 512 KB (pass 1 -> file) ...");
  File f = LittleFS.open("/" + name, "w");
  if (!f) return false;
  for (uint32_t off = 0; off < frm3::PFLASH_SIZE; off += sizeof(chunk)) {
    if (!bdm::readGlobal(frm3::PFLASH_GLOBAL + off, chunk, sizeof(chunk), rt, er) || er) { f.close(); return false; }
    f.write(chunk, sizeof(chunk));
    c = crc32(chunk, sizeof(chunk), c);
    if ((off & 0x1FFFF) == 0) con.printf("  %lu KB\n", (unsigned long)(off / 1024));
  }
  f.close();
  con.println("Reading P-Flash (pass 2 -> compare) ...");
  f = LittleFS.open("/" + name, "r");
  for (uint32_t off = 0; off < frm3::PFLASH_SIZE; off += sizeof(chunk)) {
    if (!bdm::readGlobal(frm3::PFLASH_GLOBAL + off, chunk, sizeof(chunk), rt, er) || er) { f.close(); return false; }
    f.read(chk, sizeof(chk));
    if (memcmp(chunk, chk, sizeof(chunk)) != 0) { con.printf("  mismatch at 0x%06lX\n", (unsigned long)off); f.close(); return false; }
  }
  f.close();
  con.printf("  saved %s (512 KB, CRC32 %08lX), 2 identical passes\n", name.c_str(), (unsigned long)c);
  return true;
}

static bool decodeImage(const uint8_t *df, bool verbose) {
  frm3::DecodeResult r = frm3::decodeRing(df, eeImg);
  if (!(r.ok && frm3::eepromLooksValid(eeImg))) {
    frm3::DecodeResult a = frm3::decodeAll(df, eeImg);  // fresh log written in one go
    if (a.ok && frm3::eepromLooksValid(eeImg)) r = a;
  }
  eeImgValid = r.ok && frm3::eepromLooksValid(eeImg);
  if (verbose) {
    con.printf("Decode (%s): %s, entries %lu, words %lu, end block %d%s%s\n", r.method, r.ok ? "ok" : "FAILED",
               (unsigned long)r.entries, (unsigned long)r.words, r.endblock, r.corrupt ? ", CORRUPT RECORDS" : "",
               r.duplicates ? ", duplicates" : "");
    frm3::printEepromInfo(eeImg);
    con.printf("EEPROM image CRC32 %08lX\n", (unsigned long)crc32(eeImg, sizeof(eeImg)));
  }
  return eeImgValid && !r.corrupt;
}

// ---------------------------------------------------------------- autofix (standalone)
static bool autofix(bool force) {
  con.println("\n===== AUTOFIX =====");
  frm3::ChipInfo ci;
  if (!startViaPower(ci, true)) return false;
  if (!ci.supportedPart() || !ci.unsecured() || !ci.special() || !ci.bdmActive() || !ci.partIdStable) {
    con.println("ABORT: unsupported chip, secured, or not in active BDM.");
    led(Led::ERROR);
    return false;
  }
  if (!frm3::setFlashClock(true)) { led(Led::ERROR); return false; }
  frm3::Partition p;
  if (!frm3::eeeQuery(p, true)) { led(Led::ERROR); return false; }

  // 1) backup (always)
  if (!readDflashStable(3)) { led(Led::ERROR); return false; }
  int idx = nextIndex();
  if (!saveFile("dflash_" + String(idx) + ".bin", dfA, sizeof(dfA))) {
    con.println("ABORT: backup could not be stored on the ESP32 – nothing written.");
    led(Led::ERROR);
    return false;
  }
  bool decOk = decodeImage(dfA, true);

  if (p.frm3Ok()) {
    con.println("Partition is intact – no repair needed. Backup saved.");
    led(Led::NOTHING_TO_DO);
    return true;
  }
  if (!p.lost()) { con.println("ABORT: unexpected partition values – please investigate manually."); led(Led::ERROR); return false; }
  if (!eeImgValid) { con.println("ABORT: D-Flash log could not be decoded to a valid FRM3 EEPROM."); led(Led::ERROR); return false; }
  if (!decOk && !force) {
    con.println("ABORT: the log contains corrupt records. Inspect the backup, then use 'autofix force'.");
    led(Led::ERROR);
    return false;
  }
  saveFile("eeprom_" + String(idx) + ".bin", eeImg, sizeof(eeImg));

  // 2) repair
  con.println("Writing – DO NOT switch the power off!");
  led(Led::WRITING);
  if (!frm3::restoreEeprom(eeImg, true)) { con.println("REPAIR FAILED – backups are on the ESP32 ('files')."); led(Led::ERROR); return false; }

  // 3) verify the new log
  led(Led::WORKING);
  if (!readDflashStable(2)) { led(Led::ERROR); return false; }
  static uint8_t chk[frm3::EEE_SIZE];
  frm3::DecodeResult a = frm3::decodeAll(dfA, chk);
  bool same = memcmp(chk, eeImg, sizeof(chk)) == 0;
  con.printf("New log: %lu records, duplicates %lu, decoded == image: %s\n", (unsigned long)a.entries,
             (unsigned long)a.duplicates, same ? "YES" : "NO");
  saveFile("dflash_" + String(idx) + "_after.bin", dfA, sizeof(dfA));
  if (!same || a.duplicates || a.corrupt) { led(Led::ERROR); return false; }
  con.println("===== AUTOFIX OK – EEPROM restored and verified. Power-cycle the FRM and run 'verify'. =====");
  led(Led::OK);
  return true;
}

// Post-repair check after a real power cycle: partition, EEE RAM (loaded by the chip itself) vs. D-Flash log.
static bool verifyAfterPowerCycle() {
  con.println("\n===== VERIFY =====");
  frm3::ChipInfo ci;
  if (!startViaPower(ci, true)) return false;
  frm3::setFlashClock(false);
  frm3::Partition p;
  bool okPart = frm3::eeeQuery(p, true) && p.frm3Ok();
  static uint8_t ram[frm3::EEE_SIZE], dec[frm3::EEE_SIZE];
  bool okRam = frm3::readEeeRam(ram);
  bool okDf = readDflashStable(2);
  frm3::DecodeResult a = frm3::decodeAll(dfA, dec);
  frm3::DecodeResult r = frm3::decodeRing(dfA, eeImg);
  bool same = okRam && okDf && (memcmp(ram, dec, sizeof(ram)) == 0 || memcmp(ram, eeImg, sizeof(ram)) == 0);
  con.printf("EEE RAM CRC32 %08lX, magic %s\n", (unsigned long)crc32(ram, sizeof(ram)), frm3::eepromLooksValid(ram) ? "ok" : "BAD");
  con.printf("Partition %s, EEE RAM matches D-Flash log: %s (%s/%s)\n", okPart ? "OK" : "BAD", same ? "YES" : "NO",
             a.method, r.method);
  frm3::flashStatus();
  bool ok = okPart && same && frm3::eepromLooksValid(ram);
  led(ok ? Led::OK : Led::ERROR);
  con.println(ok ? "===== VERIFY OK =====" : "===== VERIFY FAILED =====");
  return ok;
}

// ---------------------------------------------------------------- commands
static void help() {
  con.println();
  con.println("ESP32 FRM3 repair, firmware " FW_VERSION);
  con.println("Standalone: hold BOOT for 2 s (or type 'autofix'), then follow the LED.");
  con.println("  blue = switch supply ON, magenta = switch supply OFF, yellow = working,");
  con.println("  pink = writing (do not power off), green = OK, cyan = nothing to repair, red = error");
  con.println("Commands:");
  con.println("  autofix [force]   backup + decode + repair (only if partition is lost) + verify");
  con.println("  verify            after power cycle: partition, EEE RAM vs. D-Flash log");
  con.println("  start             power-on entry into BDM (hold BKGD low, switch supply on)");
  con.println("  reset             entry via RESET wire on GPIO6 (needs a free RESET line)");
  con.println("  sync | ident      measure BDM clock | identify chip");
  con.println("  cop | clock       freeze watchdog in BDM | set flash clock (FCLKDIV)");
  con.println("  eeequery | flash  EEE partition query (cmd 0x15) | flash status registers");
  con.println("  backup [full]     D-Flash 3x (+ P-Flash 2x with 'full') -> ESP32 flash");
  con.println("  decode [file]     decode D-Flash (file or last read) -> EEPROM image in RAM");
  con.println("  repair <crc32> YES  write the EEPROM image in RAM (DESTRUCTIVE)");
  con.println("  eeline <off> <hex> | eecrc   upload EEPROM image from PC | show its CRC");
  con.println("  dump <addr> <len> global memory as hex lines (USB)");
  con.println("  files | get <f> | rm <f> | put <f> / pl <hex> / putend <crc32> | format YES");
  con.println("  rb|rw|rbd <hex>   read byte/word/BDM byte   sample <6..12>  pins  measure  release");
  con.println("  shiftertest       test a bidirectional level shifter between GPIO4 and GPIO6 (no target)");
  con.println();
}

static void cmdFiles() {
  if (!fsOk) { con.println("LittleFS not mounted"); return; }
  File root = LittleFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile()) con.printf("  %-28s %8u\n", f.name(), (unsigned)f.size());
  con.printf("  used %u / %u bytes\n", (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());
}

static void cmdGet(const String &name) {
  File f = LittleFS.open("/" + name, "r");
  if (!f) { con.println("no such file"); return; }
  Serial.setTxTimeoutMs(2000);
  size_t len = f.size();
  Serial.printf("DUMPSTART %06lX %06lX\n", 0UL, (unsigned long)((len + 31) & ~31u));
  uint8_t line[32];
  uint32_t c = 0;
  for (uint32_t a = 0; a < len; a += 32) {
    memset(line, 0xFF, sizeof(line));
    f.read(line, min((size_t)32, len - a));
    printLine(a, line);
    c = crc32(line, 32, c);
  }
  f.close();
  Serial.printf("DUMPENDE %08lX FEHLER 0 WIEDERHOLT 0\n", (unsigned long)c);
  Serial.setTxTimeoutMs(0);
}

static void cmdDump(uint32_t start, uint32_t len) {
  if (!bdm::synced()) { con.println("run 'start' first"); return; }
  start &= ~1u;
  len = (len + 31) & ~31u;
  if (!len || start + len > 0x800000) { con.println("invalid range"); return; }
  Serial.setTxTimeoutMs(2000);
  Serial.printf("DUMPSTART %06lX %06lX\n", (unsigned long)start, (unsigned long)len);
  uint8_t line[32];
  uint32_t c = 0, rt = 0, er = 0;
  for (uint32_t a = start; a < start + len; a += 32) {
    if (!bdm::readGlobal(a, line, 32, rt, er)) { er++; memset(line, 0xFF, 32); }
    printLine(a, line);
    c = crc32(line, 32, c);
  }
  Serial.printf("DUMPENDE %08lX FEHLER %lu WIEDERHOLT %lu\n", (unsigned long)c, (unsigned long)er, (unsigned long)rt);
  Serial.setTxTimeoutMs(0);
}

static File putFile;
static uint32_t putCrc = 0, putBytes = 0;

static void cmdShifterTest() {
  // GPIO4 on one side, GPIO6 on the other side of a level shifter channel, no target connected
  bdm::pinsSafe();
  gpio_set_drive_capability((gpio_num_t)bdm::PIN_BKGD, GPIO_DRIVE_CAP_0);
  gpio_set_drive_capability((gpio_num_t)bdm::PIN_RESET, GPIO_DRIVE_CAP_0);
  pinMode(bdm::PIN_BKGD, INPUT_PULLUP); pinMode(bdm::PIN_RESET, INPUT_PULLUP);
  delay(5);
  int a1 = digitalRead(bdm::PIN_BKGD), b1 = digitalRead(bdm::PIN_RESET);
  pinMode(bdm::PIN_RESET, OUTPUT); digitalWrite(bdm::PIN_RESET, LOW); delayMicroseconds(100);
  int a2 = digitalRead(bdm::PIN_BKGD); pinMode(bdm::PIN_RESET, INPUT_PULLUP); delay(2);
  pinMode(bdm::PIN_BKGD, OUTPUT); digitalWrite(bdm::PIN_BKGD, LOW); delayMicroseconds(100);
  int b3 = digitalRead(bdm::PIN_RESET); pinMode(bdm::PIN_BKGD, INPUT_PULLUP); delay(2);
  bdm::pinsSafe();
  gpio_set_drive_capability((gpio_num_t)bdm::PIN_BKGD, GPIO_DRIVE_CAP_2);
  gpio_set_drive_capability((gpio_num_t)bdm::PIN_RESET, GPIO_DRIVE_CAP_2);
  con.printf("idle %d/%d (expect 1/1), GPIO6 low -> GPIO4=%d (expect 0), GPIO4 low -> GPIO6=%d (expect 0): %s\n", a1, b1,
             a2, b3, (a1 && b1 && !a2 && !b3) ? "PASS" : "FAIL");
}

static void cmdMeasure() {
  bdm::pinsSafe();
  gpio_pullup_dis((gpio_num_t)bdm::PIN_BKGD);
  gpio_pullup_dis((gpio_num_t)bdm::PIN_RESET);
  delay(10);
  uint32_t bk = 0, rs = 0;
  for (int i = 0; i < 16; ++i) { bk += analogReadMilliVolts(bdm::PIN_BKGD); rs += analogReadMilliVolts(bdm::PIN_RESET); }
  bdm::pinsSafe();
  con.printf("Without ESP pull-ups: BKGD = %lu mV, RESET = %lu mV (ADC saturates ~3.1 V)\n", (unsigned long)(bk / 16),
             (unsigned long)(rs / 16));
}

static void handle(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line, arg = "";
  int sp = line.indexOf(' ');
  if (sp > 0) { cmd = line.substring(0, sp); arg = line.substring(sp + 1); arg.trim(); }
  cmd.toLowerCase();
  uint16_t addr = (uint16_t)strtoul(arg.c_str(), nullptr, 16);
  frm3::ChipInfo ci;
  frm3::Partition p;

  if (cmd == "help" || cmd == "?") help();
  else if (cmd == "autofix") autofix(arg == "force");
  else if (cmd == "verify") verifyAfterPowerCycle();
  else if (cmd == "start") { if (startViaPower(ci, false)) led(Led::OK); }
  else if (cmd == "reset") {
    const char *e = bdm::enterViaReset();
    if (e) con.printf("error: %s\n", e);
    else if (doSync(true)) { frm3::freezeCop(true); frm3::identify(ci, true); }
  }
  else if (cmd == "sync") doSync(true);
  else if (cmd == "ident") frm3::identify(ci, true);
  else if (cmd == "cop") frm3::freezeCop(true);
  else if (cmd == "clock") frm3::setFlashClock(true);
  else if (cmd == "eeequery") { frm3::setFlashClock(true); frm3::eeeQuery(p, true); }
  else if (cmd == "flash") frm3::flashStatus();
  else if (cmd == "backup") {
    if (!bdm::synced()) { con.println("run 'start' first"); return; }
    if (!readDflashStable(3)) return;
    int idx = nextIndex();
    saveFile("dflash_" + String(idx) + ".bin", dfA, sizeof(dfA));
    if (arg == "full") backupPflash(idx);
  }
  else if (cmd == "decode") {
    if (arg.length()) {
      File f = LittleFS.open("/" + arg, "r");
      if (!f || f.size() != frm3::DFLASH_SIZE) { con.println("need a 32 KB D-Flash file"); return; }
      f.read(dfA, sizeof(dfA));
      f.close();
    }
    decodeImage(dfA, true);
  }
  else if (cmd == "repair") {
    int s2 = arg.indexOf(' ');
    uint32_t want = strtoul(arg.c_str(), nullptr, 16);
    String yes = s2 > 0 ? arg.substring(s2 + 1) : "";
    yes.trim();
    uint32_t have = crc32(eeImg, sizeof(eeImg));
    int lines = 0;
    for (int i = 0; i < 128; ++i) lines += eeLines[i];
    if (yes != "YES") { con.println("usage: repair <crc32 of image> YES"); return; }
    if (!eeImgValid && lines != 128) { con.println("no EEPROM image in RAM (use 'decode' or 'eeline')"); return; }
    if (have != want) { con.printf("CRC32 of image is %08lX, not %08lX\n", (unsigned long)have, (unsigned long)want); return; }
    if (!frm3::eepromLooksValid(eeImg)) { con.println("image does not start with DEADBEEF"); return; }
    led(Led::WRITING);
    bool ok = frm3::restoreEeprom(eeImg, true);
    led(ok ? Led::OK : Led::ERROR);
    con.println(ok ? "REPAIR OK" : "REPAIR FAILED");
  }
  else if (cmd == "eeline") {
    int s3 = arg.indexOf(' ');
    uint32_t off = strtoul(arg.c_str(), nullptr, 16);
    String hx = s3 > 0 ? arg.substring(s3 + 1) : "";
    hx.trim();
    if (off > 0xFE0 || (off & 31) || hx.length() != 64) { con.println("eeline error"); return; }
    for (int i = 0; i < 32; ++i) eeImg[off + i] = (uint8_t)strtoul(hx.substring(2 * i, 2 * i + 2).c_str(), nullptr, 16);
    eeLines[off / 32] = 1;
    eeImgValid = false;
    con.println("ok");
  }
  else if (cmd == "eecrc") {
    int n = 0;
    for (int i = 0; i < 128; ++i) n += eeLines[i];
    con.printf("EEPROM image: %d/128 uploaded lines, CRC32 %08lX\n", n, (unsigned long)crc32(eeImg, sizeof(eeImg)));
  }
  else if (cmd == "dump") {
    int s2 = arg.indexOf(' ');
    cmdDump(strtoul(arg.c_str(), nullptr, 16), s2 > 0 ? strtoul(arg.substring(s2 + 1).c_str(), nullptr, 16) : 0);
  }
  else if (cmd == "files") cmdFiles();
  else if (cmd == "get") cmdGet(arg);
  else if (cmd == "rm") con.println(LittleFS.remove("/" + arg) ? "removed" : "failed");
  else if (cmd == "format") { if (arg == "YES") { LittleFS.format(); con.println("formatted"); } else con.println("usage: format YES"); }
  else if (cmd == "put") { putFile = LittleFS.open("/" + arg, "w"); putCrc = 0; putBytes = 0; con.println(putFile ? "ok" : "failed"); }
  else if (cmd == "pl") {
    if (!putFile) { con.println("no open file"); return; }
    uint8_t b[96];
    int n = 0;
    for (int i = 0; i + 1 < (int)arg.length() && n < 96; i += 2) b[n++] = (uint8_t)strtoul(arg.substring(i, i + 2).c_str(), nullptr, 16);
    putBytes += putFile.write(b, n);
    putCrc = crc32(b, n, putCrc);
    con.println("ok");
  }
  else if (cmd == "putend") {
    if (!putFile) { con.println("no open file"); return; }
    putFile.close();
    uint32_t want = strtoul(arg.c_str(), nullptr, 16);
    con.printf("file closed, %lu bytes, CRC32 %08lX %s\n", (unsigned long)putBytes, (unsigned long)putCrc, putCrc == want ? "OK" : "MISMATCH");
  }
  else if (cmd == "sample") {
    uint32_t c = strtoul(arg.c_str(), nullptr, 10);
    if (c >= 6 && c <= 12) { bdm::setSampleCycle(c); con.printf("sample at cycle %lu\n", (unsigned long)c); }
    else con.println("sample 6..12");
  }
  else if (cmd == "pins") con.printf("BKGD=%d RESET=%d\n", bdm::bkgdLevel(), bdm::resetLevel());
  else if (cmd == "measure") cmdMeasure();
  else if (cmd == "release") { bdm::pinsSafe(); con.println("BKGD/RESET released (high-Z)"); }
  else if (cmd == "shiftertest") cmdShifterTest();
  else if (cmd == "rb" || cmd == "rw" || cmd == "rbd") {
    if (!bdm::synced()) { con.println("run 'start' or 'sync' first"); return; }
    if (cmd == "rw") {
      uint16_t w;
      if (bdm::readWord(bdm::READ_WORD, addr & 0xFFFE, w)) con.printf("[%04X] = %04X\n", addr & 0xFFFE, w);
      else con.println("read error");
    } else {
      uint8_t b;
      if (bdm::readByte(cmd == "rbd" ? bdm::READ_BD_BYTE : bdm::READ_BYTE, addr, b)) con.printf("[%04X] = %02X\n", addr, b);
      else con.println("read error");
    }
  }
  else con.printf("unknown command '%s' – type 'help'\n", cmd.c_str());
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  bdm::begin();  // BKGD/RESET high-impedance first
  led(Led::OFF);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Serial0.begin(115200);
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  delay(300);
  fsOk = LittleFS.begin(true);
  help();
  con.printf("CPU %lu MHz, LittleFS %s\n> ", (unsigned long)bdm::cpuMHz(), fsOk ? "ok" : "NOT available");
}

void loop() {
  static String buf;
  static uint32_t pressedSince = 0;
  while (Serial.available() || Serial0.available()) {
    char c = Serial.available() ? (char)Serial.read() : (char)Serial0.read();
    if (c == '\r' || c == '\n') {
      if (buf.length()) {
        con.println();
        handle(buf);
        buf = "";
        con.print("> ");
      }
    } else if (c == 8 || c == 127) {
      if (buf.length()) buf.remove(buf.length() - 1);
    } else if (buf.length() < 240) {
      buf += c;
      con.print(c);
    }
  }
  // BOOT button held for 2 s -> autofix
  if (digitalRead(PIN_BUTTON) == LOW) {
    if (!pressedSince) pressedSince = millis();
    if (millis() - pressedSince > 2000) {
      pressedSince = 0;
      while (digitalRead(PIN_BUTTON) == LOW) delay(10);
      autofix(false);
      con.print("> ");
    }
  } else pressedSince = 0;
  delay(2);
}
