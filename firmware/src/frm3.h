// FRM3 (BMW/MINI footwell module, MC9S12XEQ384) specific logic: chip checks, flash controller
// commands (EEE query / full partition / enable EEE), EEPROM restore and the D-Flash EEE-log decoder.
#pragma once
#include <Arduino.h>

namespace frm3 {

constexpr size_t DFLASH_SIZE = 0x8000;      // 32 KB D-Flash, global 0x10_0000
constexpr uint32_t DFLASH_GLOBAL = 0x100000;
constexpr size_t EEE_SIZE = 0x1000;         // 4 KB EEE buffer RAM, global 0x13_F000
constexpr uint32_t EEE_GLOBAL = 0x13F000;
constexpr uint32_t PFLASH_GLOBAL = 0x780000;  // dump window covering 0x78_0000..0x7F_FFFF
constexpr size_t PFLASH_SIZE = 0x80000;

struct ChipInfo {
  bool familyOk = false;   // BDM family ID 0xC1
  uint8_t bdmsts = 0;
  uint8_t mode = 0xFF;     // 0x00 = special single chip
  uint16_t partId = 0;
  uint8_t fsec = 0;
  bool partIdStable = false;
  bool unsecured() const { return (fsec & 0x03) == 0x02; }
  bool special() const { return (mode & 0xE0) == 0x00; }
  bool bdmActive() const { return (bdmsts & 0xC0) == 0xC0; }
  bool supportedPart() const { return (partId & 0xFFF0) == 0xC480; }  // MC9S12XEQ384/XEQ512 die
};

struct Partition {
  uint16_t dfpart = 0, erpart = 0, ecount = 0;
  uint8_t dead = 0, ready = 0;
  bool lost() const { return dfpart == 0xFFFF && erpart == 0xFFFF; }
  bool frm3Ok() const { return dfpart == 0 && erpart == 16; }
};

const char *maskSet(uint16_t partId);
bool identify(ChipInfo &ci, bool verbose);   // reads family ID (tunes sample point), BDMSTS, MODE, PARTID, FSEC
bool freezeCop(bool verbose);                // COPCTL RSBCK=1: watchdog stops in active BDM
bool setFlashClock(bool verbose);            // FCLKDIV from measured oscillator clock (RM table 26-9)
bool eeeQuery(Partition &p, bool verbose);   // flash command 0x15 (non-destructive)
void flashStatus();

// DESTRUCTIVE: Full Partition (DFPART=0, ERPART=16) -> Enable EEE -> write 4 KB image -> wait -> compare.
bool restoreEeprom(const uint8_t *img, bool verbose);
bool readEeeRam(uint8_t *buf);               // 4 KB EEE buffer RAM

// D-Flash EEE log decoder
struct DecodeResult {
  bool ok = false;
  bool corrupt = false;
  int endblock = -1;
  uint32_t entries = 0;
  uint32_t words = 0;      // distinct EEPROM words written
  uint32_t duplicates = 0; // (collect-all only)
  const char *method = "";
};
// Ring replay (community algorithm, for logs written by the module over its lifetime)
DecodeResult decodeRing(const uint8_t *df, uint8_t *ee);
// Apply every valid record regardless of order (exact for fresh logs written in one go)
DecodeResult decodeAll(const uint8_t *df, uint8_t *ee);
bool eepromLooksValid(const uint8_t *ee);    // FRM3 image starts with DE AD BE EF
void printEepromInfo(const uint8_t *ee);

}  // namespace frm3
