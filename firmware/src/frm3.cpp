#include "frm3.h"
#include "bdm.h"
#include "console.h"

namespace frm3 {

// S12XE registers (local addresses)
static constexpr uint16_t MODE = 0x000B;
static constexpr uint16_t PARTID = 0x001A;
static constexpr uint16_t COPCTL = 0x003C;   // WCOP RSBCK WRTMASK - - CR2 CR1 CR0
static constexpr uint16_t FCLKDIV = 0x0100;  // FDIVLD | FDIV[6:0] (divides OSCCLK, write-once per reset)
static constexpr uint16_t FSEC = 0x0101;
static constexpr uint16_t FCCOBIX = 0x0102;
static constexpr uint16_t FCNFG = 0x0104;
static constexpr uint16_t FSTAT = 0x0106;    // CCIF - ACCERR FPVIOL MGBUSY - MGSTAT1 MGSTAT0
static constexpr uint16_t FERSTAT = 0x0107;  // ERSERIF PGMERIF - EPVIOLIF ERSVIF1 ERSVIF0 DFDIF SFDIF
static constexpr uint16_t FPROT = 0x0108;
static constexpr uint16_t EPROT = 0x0109;
static constexpr uint16_t FCCOBHI = 0x010A;
static constexpr uint16_t FCCOBLO = 0x010B;
static constexpr uint16_t ETAGHI = 0x010C;   // outstanding EEE words
static constexpr uint16_t ETAGLO = 0x010D;

static bool rd(uint16_t a, uint8_t &v) { return bdm::readByte(bdm::READ_BYTE, a, v); }

// Register writes are limited to this whitelist – never flash contents, never anything else.
static bool wr(uint16_t a, uint8_t v) {
  switch (a) {
    case COPCTL: case FCLKDIV: case FCCOBIX: case FSTAT: case FCCOBHI: case FCCOBLO: break;
    default: con.printf("REFUSED: write to 0x%04X is not allowed\n", a); return false;
  }
  if (!bdm::synced() || !bdm::bkgdLevel()) return false;
  bdm::writeRaw(bdm::WRITE_BYTE, a, (a & 1) ? v : ((uint16_t)v << 8));
  return true;
}

const char *maskSet(uint16_t p) {
  switch (p) {
    case 0xC480: return "0M25J";
    case 0xC481: return "1M25J";
    case 0xC482: return "2M25J/3M25J";
    case 0xC483: return "0M12S/1M12S";
    default: return "unknown (not an MC9S12XEQ384/512 die?)";
  }
}

bool identify(ChipInfo &ci, bool verbose) {
  ci = ChipInfo();
  uint8_t b = 0;
  static const uint8_t tryCyc[] = {10, 11, 12, 9, 8};  // tune the read sample point if needed
  for (uint8_t c : tryCyc) {
    bdm::setSampleCycle(c);
    if (bdm::readByte(bdm::READ_BD_BYTE, bdm::FAMILY_ID, b) && b == 0xC1) { ci.familyOk = true; break; }
  }
  if (!ci.familyOk) {
    bdm::setSampleCycle(10);
    if (verbose) con.println("Family ID never read as 0xC1 -> wiring/timing problem.");
    return false;
  }
  bdm::readByte(bdm::READ_BD_BYTE, bdm::BDMSTS, ci.bdmsts);
  rd(MODE, ci.mode);
  uint16_t p[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) bdm::readWord(bdm::READ_WORD, PARTID, p[i]);
  ci.partId = p[0];
  ci.partIdStable = p[0] == p[1] && p[1] == p[2];
  rd(FSEC, ci.fsec);
  if (verbose) {
    con.printf("Family ID 0xC1 (S12X), read sample at cycle %u\n", bdm::sampleCycle());
    con.printf("BDMSTS = 0x%02X  ENBDM=%d BDMACT=%d\n", ci.bdmsts, ci.bdmsts >> 7 & 1, ci.bdmsts >> 6 & 1);
    con.printf("MODE   = 0x%02X  %s\n", ci.mode, ci.special() ? "special single chip" : "NOT special single chip");
    con.printf("PARTID = 0x%04X  mask set %s %s\n", ci.partId, maskSet(ci.partId), ci.partIdStable ? "" : "(UNSTABLE READ!)");
    con.printf("FSEC   = 0x%02X  %s\n", ci.fsec, ci.unsecured() ? "UNSECURED (readable)" : "SECURED");
  }
  return true;
}

bool freezeCop(bool verbose) {
  if (!wr(COPCTL, 0x60)) return false;  // RSBCK=1 (stop COP/RTI in active BDM), WRTMASK=1 (keep CR/WCOP)
  uint8_t v = 0;
  rd(COPCTL, v);
  if (verbose) con.printf("COPCTL = 0x%02X -> watchdog %s in BDM\n", v, (v & 0x40) ? "frozen" : "STILL RUNNING");
  return (v & 0x40) != 0;
}

// FDIV row n of RM table 26-9 covers OSCCLK 1.05*n .. 1.05*(n+1) MHz (n >= 2).
static uint8_t fdivFor(double oscMHz) { return (uint8_t)(oscMHz / 1.05); }

bool setFlashClock(bool verbose) {
  uint8_t v = 0;
  rd(FCLKDIV, v);
  double osc = 2.0 * bdm::bdmClockMHz();  // special mode after reset: bus = OSCCLK/2, BDM clock = bus
  if (!(v & 0x80)) {
    if (osc < 3.2 || osc > 50.0) { con.printf("Oscillator %.2f MHz out of range – FCLKDIV not set\n", osc); return false; }
    wr(FCLKDIV, fdivFor(osc));
    rd(FCLKDIV, v);
  }
  uint8_t fdiv = v & 0x7F;
  double fclk = osc / (fdiv + 1);
  if (verbose)
    con.printf("FCLKDIV = 0x%02X (OSCCLK %.2f MHz / %u = FCLK %.3f MHz)\n", v, osc, fdiv + 1, fclk);
  return (v & 0x80) && fclk >= 0.8 && fclk <= 1.05;
}

static bool waitCcif(uint32_t ms, uint8_t &fs) {
  uint32_t t0 = millis();
  do { if (!rd(FSTAT, fs)) fs = 0; } while (!(fs & 0x80) && millis() - t0 < ms);
  return (fs & 0x80) != 0;
}

// Loads FCCOB[0..n-1], reads everything back and launches only on an exact match.
static bool runCommand(const uint16_t *w, uint8_t n, uint32_t timeoutMs, const char *name, bool verbose) {
  uint8_t fs = 0;
  if (!waitCcif(100, fs)) { con.printf("%s: flash controller busy (FSTAT=0x%02X)\n", name, fs); return false; }
  wr(FSTAT, 0x30);  // clear ACCERR/FPVIOL (bit7 = 0 launches nothing)
  for (uint8_t i = 0; i < n; ++i) { wr(FCCOBIX, i); wr(FCCOBHI, w[i] >> 8); wr(FCCOBLO, w[i] & 0xFF); }
  for (uint8_t i = 0; i < n; ++i) {
    uint8_t hi = 0, lo = 0;
    wr(FCCOBIX, i); rd(FCCOBHI, hi); rd(FCCOBLO, lo);
    if ((((uint16_t)hi << 8) | lo) != w[i]) {
      con.printf("%s: FCCOB%u reads %02X%02X instead of %04X – NOT launched\n", name, i, hi, lo, w[i]);
      return false;
    }
  }
  wr(FCCOBIX, n - 1);
  uint8_t ix = 0xFF;
  rd(FCCOBIX, ix);
  if ((ix & 7) != n - 1) { con.printf("%s: FCCOBIX=%u – NOT launched\n", name, ix & 7); return false; }
  wr(FSTAT, 0x80);  // launch
  bool done = waitCcif(timeoutMs, fs);
  if (verbose || !done || (fs & 0x33))
    con.printf("%s: FSTAT=0x%02X (CCIF=%d ACCERR=%d FPVIOL=%d MGSTAT=%d%d)\n", name, fs, fs >> 7 & 1, fs >> 5 & 1,
               fs >> 4 & 1, fs >> 1 & 1, fs & 1);
  return done && !(fs & 0x33);
}

bool eeeQuery(Partition &p, bool verbose) {
  const uint16_t q[1] = {0x1500};
  if (!runCommand(q, 1, 200, "EEE query", false)) return false;
  uint16_t r[5] = {0};
  for (uint8_t i = 1; i <= 4; ++i) {
    uint8_t hi = 0, lo = 0;
    wr(FCCOBIX, i); rd(FCCOBHI, hi); rd(FCCOBLO, lo);
    r[i] = ((uint16_t)hi << 8) | lo;
  }
  p.dfpart = r[1]; p.erpart = r[2]; p.ecount = r[3]; p.dead = r[4] >> 8; p.ready = r[4] & 0xFF;
  if (verbose) {
    con.printf("EEE query: DFPART=0x%04X ERPART=0x%04X ECOUNT=0x%04X DEAD=%u READY=%u\n", p.dfpart, p.erpart, p.ecount,
               p.dead, p.ready);
    if (p.lost()) con.println("  -> PARTITION LOST (reset values): EEE cannot start = typical bricked FRM3");
    else if (p.frm3Ok()) con.println("  -> partition OK (DFPART=0, ERPART=16 = full 4 KB EEE)");
    else con.println("  -> unusual partition – investigate manually");
  }
  return true;
}

void flashStatus() {
  uint8_t fs = 0, fe = 0, fp = 0, ep = 0, fc = 0;
  rd(FSTAT, fs); rd(FERSTAT, fe); rd(FPROT, fp); rd(EPROT, ep); rd(FCNFG, fc);
  con.printf("FSTAT=0x%02X (CCIF=%d ACCERR=%d FPVIOL=%d MGBUSY=%d MGSTAT=%d%d)\n", fs, fs >> 7 & 1, fs >> 5 & 1,
             fs >> 4 & 1, fs >> 3 & 1, fs >> 1 & 1, fs & 1);
  con.printf("FERSTAT=0x%02X (ERSERIF=%d PGMERIF=%d EPVIOLIF=%d DFDIF=%d SFDIF=%d)\n", fe, fe >> 7 & 1, fe >> 6 & 1,
             fe >> 4 & 1, fe >> 1 & 1, fe & 1);
  con.printf("FPROT=0x%02X EPROT=0x%02X FCNFG=0x%02X\n", fp, ep, fc);
}

static uint16_t etag() {
  uint8_t h = 0, l = 0;
  rd(ETAGHI, h); rd(ETAGLO, l);
  return ((uint16_t)h << 8) | l;
}

bool readEeeRam(uint8_t *buf) {
  uint32_t rt = 0, er = 0;
  return bdm::readGlobal(EEE_GLOBAL, buf, EEE_SIZE, rt, er) && er == 0;
}

bool restoreEeprom(const uint8_t *img, bool verbose) {
  ChipInfo ci;
  uint8_t cop = 0, fs = 0, fe = 0xFF;
  if (!identify(ci, false) || !ci.supportedPart() || !ci.special() || !ci.bdmActive()) {
    con.println("ABORT: chip not in active BDM / special mode or unsupported PARTID");
    return false;
  }
  rd(COPCTL, cop); rd(FSTAT, fs); rd(FERSTAT, fe);
  if (!(cop & 0x40)) { con.println("ABORT: watchdog not frozen"); return false; }
  if (!setFlashClock(verbose)) { con.println("ABORT: flash clock (FCLKDIV) not valid"); return false; }
  if (!(fs & 0x80) || (fe & 0xC0)) { con.printf("ABORT: FSTAT=0x%02X FERSTAT=0x%02X\n", fs, fe); return false; }

  con.println("[R1] Full Partition D-Flash: DFPART=0, ERPART=16 (ERASES D-Flash) ...");
  const uint16_t fp[3] = {0x0F00, 0x0000, 0x0010};
  if (!runCommand(fp, 3, 15000, "Full Partition", verbose)) return false;
  Partition p;
  if (!eeeQuery(p, verbose) || !p.frm3Ok()) { con.println("ERROR: partition not 0/16 after Full Partition"); return false; }

  con.println("[R2] Enable EEPROM emulation ...");
  const uint16_t en[1] = {0x1300};
  if (!runCommand(en, 1, 2000, "Enable EEE", verbose)) return false;

  con.println("[R3] Writing 4096 bytes to EEE buffer RAM 0x13_F000 ...");
  if (!bdm::setGlobalPage(0x13, true)) { con.println("ERROR: BDMGPR"); return false; }
  for (int i = 0; i < 2048; ++i)
    bdm::writeRaw(bdm::WRITE_WORD, (uint16_t)(0xF000 + 2 * i), ((uint16_t)img[2 * i] << 8) | img[2 * i + 1]);
  bdm::setGlobalPage(0, false);

  con.println("[R4] Waiting for the EEE engine (ETAG=0, MGBUSY=0) ...");
  uint32_t t0 = millis(), lastp = 0;
  uint16_t et = 0;
  do {
    et = etag(); rd(FSTAT, fs);
    if (verbose && millis() - lastp > 1000) { lastp = millis(); con.printf("  ETAG=%u FSTAT=0x%02X\n", et, fs); }
  } while ((et != 0 || (fs & 0x08)) && millis() - t0 < 60000);
  rd(FERSTAT, fe);
  con.printf("  done after %lu ms: ETAG=%u FSTAT=0x%02X FERSTAT=0x%02X\n", (unsigned long)(millis() - t0), et, fs, fe);
  if (et != 0 || (fs & 0x08) || (fe & 0xC0)) { con.println("ERROR: EEE engine did not finish cleanly"); return false; }

  con.println("[R5] Comparing EEE buffer RAM with the image ...");
  static uint8_t back[EEE_SIZE];
  if (!readEeeRam(back)) { con.println("ERROR: read back failed"); return false; }
  int diffs = 0;
  for (size_t i = 0; i < EEE_SIZE; ++i) diffs += back[i] != img[i];
  con.printf("  differing bytes: %d\n", diffs);
  eeeQuery(p, verbose);
  return diffs == 0;
}

// ---------------------------------------------------------------- EEE log decoder
// 32 KB = 128 blocks of 256 bytes. Header (4 bytes): FACF xxxx = valid, FFFF FFFF = empty, FFFF xxxx = new.
// 63 records of 4 bytes follow: (0xB800 | word_index) + 2 data bytes; 0xF800 mask = empty slot.
static constexpr int NB = 128, BS = 256, HS = 4, CS = 4, CPB = 63;
enum BT : uint8_t { EMPTY, NEW, VALID, LAST, INVALID };
static inline uint16_t be16(const uint8_t *b, int o) { return (uint16_t)(b[o] << 8 | b[o + 1]); }

DecodeResult decodeRing(const uint8_t *df, uint8_t *ee) {
  DecodeResult r;
  r.method = "ring replay";
  BT types[NB];
  int firstEmpty[NB];
  for (int b = 0; b < NB; ++b) {
    firstEmpty[b] = -1;
    uint16_t h0 = be16(df, b * BS), h1 = be16(df, b * BS + 2);
    if (h0 == 0xFFFF) types[b] = (h1 == 0xFFFF) ? EMPTY : NEW;
    else if (h0 == 0xFACF) types[b] = VALID;
    else { types[b] = INVALID; r.corrupt = true; }
  }
  int lastCount = 0, lastIdx = -1;
  for (int b = 0; b < NB; ++b) {
    if (types[b] != VALID) continue;
    int cb = b * BS + HS;
    for (int i = 0; i < CPB; ++i) {
      uint16_t c = be16(df, cb + i * CS) & 0xF800;
      if (c == 0xF800) { types[b] = LAST; firstEmpty[b] = i; lastCount++; lastIdx = b; break; }
      if (c != 0xB800) r.corrupt = true;
    }
  }
  int endblock = (lastCount == 1) ? lastIdx : -1;
  if (endblock < 0) {  // fallback: block before the longest empty/new run
    int best = 0, bl = 0, cs = 0, cl = 0;
    for (int i = 0; i < NB * 2; ++i) {
      int j = i % NB;
      if (types[j] == EMPTY || types[j] == NEW) {
        if (cl == 0) cs = j;
        if (++cl > bl) { bl = cl; best = cs; }
      } else cl = 0;
      if (cl >= NB) break;
    }
    endblock = bl ? (best + NB - 1) % NB : NB - 1;
  }
  r.endblock = endblock;
  memset(ee, 0xFF, EEE_SIZE);
  static uint8_t seen[EEE_SIZE / 2];
  memset(seen, 0, sizeof(seen));
  for (int step = 0; step < NB; ++step) {
    int b = (endblock + 1 + step) % NB;
    if (types[b] != VALID && types[b] != LAST) continue;
    int cb = b * BS + HS;
    int lim = (types[b] == LAST) ? firstEmpty[b] : CPB;
    for (int i = 0; i < lim; ++i) {
      uint16_t info = be16(df, cb + i * CS);
      if ((info & 0xF800) != 0xB800) continue;
      uint16_t w = info & 0x07FF;
      if (w * 2 + 1 >= (int)EEE_SIZE) continue;
      ee[w * 2] = df[cb + i * CS + 2];
      ee[w * 2 + 1] = df[cb + i * CS + 3];
      r.entries++;
      if (!seen[w]) { seen[w] = 1; r.words++; }
    }
  }
  r.ok = r.words >= 16;
  return r;
}

DecodeResult decodeAll(const uint8_t *df, uint8_t *ee) {
  DecodeResult r;
  r.method = "collect all records";
  memset(ee, 0xFF, EEE_SIZE);
  static uint8_t seen[EEE_SIZE / 2];
  memset(seen, 0, sizeof(seen));
  for (int b = 0; b < NB; ++b) {
    int o = b * BS;
    if (be16(df, o) != 0xFACF) continue;
    for (int i = 0; i < CPB; ++i) {
      const uint8_t *e = df + o + HS + i * CS;
      if (e[0] == 0xFF && e[1] == 0xFF && e[2] == 0xFF && e[3] == 0xFF) continue;
      uint16_t info = be16(e, 0);
      if ((info & 0xF800) != 0xB800) { r.corrupt = true; continue; }
      uint16_t w = info & 0x07FF;
      ee[w * 2] = e[2];
      ee[w * 2 + 1] = e[3];
      r.entries++;
      if (seen[w]) r.duplicates++; else { seen[w] = 1; r.words++; }
    }
  }
  r.ok = r.words >= 16 && r.duplicates == 0 && !r.corrupt;
  return r;
}

bool eepromLooksValid(const uint8_t *ee) { return ee[0] == 0xDE && ee[1] == 0xAD && ee[2] == 0xBE && ee[3] == 0xEF; }

void printEepromInfo(const uint8_t *ee) {
  char vin[18];
  for (int i = 0; i < 17; ++i) { uint8_t c = ee[0xFD3 + i]; vin[i] = (c >= 0x20 && c < 0x7F) ? c : '?'; }
  vin[17] = 0;
  // Field offsets as known from community FRM3 tools (best effort, may differ between software versions)
  con.printf("EEPROM: magic %02X%02X%02X%02X (%s), VIN %s, production date %02x.%02x.%02x%02x\n", ee[0], ee[1], ee[2],
             ee[3], eepromLooksValid(ee) ? "ok" : "NOT DEADBEEF", vin, ee[0xFBE], ee[0xFBD], ee[0xFBB], ee[0xFBC]);
}

}  // namespace frm3
