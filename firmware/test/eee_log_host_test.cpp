// Host unit test for the on-device EEE log decoder (firmware/src/eee_log.cpp).
// Build:  g++ -std=c++17 -O2 -I../src ../src/eee_log.cpp eee_log_host_test.cpp -o eee_log_host_test
// Run:    ./eee_log_host_test <dflash_32k.bin> [expected_eeprom_4k.bin]
// Uses the same selection logic as the firmware: ring replay first, collect-all for fresh logs.
#include <cstdio>
#include <cstring>
#include <vector>
#include "eee_log.h"

static uint32_t crc32(const uint8_t *d, size_t n) {
  uint32_t c = ~0u;
  while (n--) { c ^= *d++; for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
  return ~c;
}

static std::vector<uint8_t> load(const char *p) {
  std::vector<uint8_t> v;
  FILE *f = fopen(p, "rb");
  if (!f) return v;
  uint8_t b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n);
  fclose(f);
  return v;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s dflash.bin [expected_eeprom.bin]\n", argv[0]); return 2; }
  auto df = load(argv[1]);
  if (df.size() != 0x8000) { fprintf(stderr, "need 32768 bytes\n"); return 2; }
  uint8_t ring[0x1000], all[0x1000];
  frm3::DecodeResult r = frm3::decodeRing(df.data(), ring);
  frm3::DecodeResult a = frm3::decodeAll(df.data(), all);
  printf("ring: ok=%d corrupt=%d entries=%u words=%u endblock=%d crc=%08X magic=%d\n", r.ok, r.corrupt, r.entries,
         r.words, r.endblock, crc32(ring, sizeof ring), frm3::eepromLooksValid(ring));
  printf("all : ok=%d corrupt=%d entries=%u words=%u dups=%u crc=%08X magic=%d\n", a.ok, a.corrupt, a.entries, a.words,
         a.duplicates, crc32(all, sizeof all), frm3::eepromLooksValid(all));
  const uint8_t *chosen = (r.ok && frm3::eepromLooksValid(ring)) ? ring : ((a.ok && frm3::eepromLooksValid(all)) ? all : nullptr);
  if (!chosen) { printf("RESULT: no valid image\n"); return 1; }
  printf("RESULT: %s, CRC32 %08X\n", chosen == ring ? "ring replay" : "collect-all", crc32(chosen, 0x1000));
  if (argc > 2) {
    auto exp = load(argv[2]);
    bool same = exp.size() == 0x1000 && memcmp(exp.data(), chosen, 0x1000) == 0;
    printf("matches %s: %s\n", argv[2], same ? "YES" : "NO");
    return same ? 0 : 1;
  }
  return 0;
}
