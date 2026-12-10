// FRM3 D-Flash EEE log decoder (host-testable, no Arduino dependencies)
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace frm3 {

constexpr size_t EEE_IMAGE_SIZE = 0x1000;  // 4 KB EEPROM image

struct DecodeResult {
  bool ok = false;
  bool corrupt = false;
  int endblock = -1;
  uint32_t entries = 0;
  uint32_t words = 0;       // distinct EEPROM words written
  uint32_t duplicates = 0;  // (collect-all only)
  const char *method = "";
};

// 32 KB log -> 4 KB image. Ring replay: community algorithm for logs written by the module over its lifetime.
DecodeResult decodeRing(const uint8_t *df, uint8_t *ee);
// Apply every valid record regardless of order: exact for a fresh log written in one go (no duplicates).
DecodeResult decodeAll(const uint8_t *df, uint8_t *ee);
// FRM3 EEPROM images start with DE AD BE EF.
bool eepromLooksValid(const uint8_t *ee);

}  // namespace frm3
