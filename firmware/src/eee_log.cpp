// FRM3 D-Flash EEE log decoder – plain C++, no Arduino dependencies (unit-testable on the host).
#include "eee_log.h"
#include <string.h>

namespace frm3 {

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
  memset(ee, 0xFF, EEE_IMAGE_SIZE);
  static uint8_t seen[EEE_IMAGE_SIZE / 2];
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
      if (w * 2 + 1 >= (int)EEE_IMAGE_SIZE) continue;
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
  memset(ee, 0xFF, EEE_IMAGE_SIZE);
  static uint8_t seen[EEE_IMAGE_SIZE / 2];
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

}  // namespace frm3
