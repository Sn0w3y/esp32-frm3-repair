// Low-level S12X BDM host (bit-banged, cycle-counted, runs from IRAM).
//
// BDM serial protocol (RM chapter 7.4.6):
//  - 16 target clock cycles per bit, the host generates the falling edge of every bit
//  - host -> target: '1' = low for ~4 cycles, '0' = low for 13 cycles; target samples at cycle 10
//  - target -> host: host pulls low >= 2 cycles and releases before cycle 7, samples at cycle 10
//  - hardware read commands need >= 150 bus cycles between address and data
//  - interface times out after 512 cycles without a falling edge
//  - SYNC: host holds low >= 128 cycles, target answers with a 128-cycle low pulse
#include "bdm.h"
#include "soc/gpio_struct.h"
#include "soc/gpio_sig_map.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"

namespace bdm {

static const uint32_t BK = 1UL << PIN_BKGD;
static const uint32_t RS = 1UL << PIN_RESET;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_cpuMhz = 240;
static uint8_t s_sampleCyc = 10;

struct Timing {
  bool valid = false;
  uint32_t syncTicks = 0;  // measured SYNC low time (= 128 target cycles) in CPU ticks
  uint32_t tc256 = 0;      // CPU ticks per target cycle * 256
  uint32_t t4 = 0, t13 = 0, tbit = 0, tAddrWait = 0, tsample = 0;
};
static DRAM_ATTR Timing T;

// ---------------------------------------------------------------- pin primitives
static inline uint32_t IRAM_ATTR ccount() {
  uint32_t c;
  __asm__ __volatile__("rsr %0, ccount" : "=a"(c));
  return c;
}
static inline void IRAM_ATTR waitUntil(uint32_t t) {
  while ((int32_t)(ccount() - t) < 0) {
  }
}
// The output value is always pre-set to 0: "drive low" = enable the output driver.
static inline void IRAM_ATTR bkLow() { GPIO.enable_w1ts = BK; }
static inline void IRAM_ATTR bkRelease() { GPIO.enable_w1tc = BK; }
static inline void IRAM_ATTR bkSpeedupRelease() {
  GPIO.out_w1ts = BK;     // short active-high speed-up pulse
  GPIO.enable_w1tc = BK;  // release (high-Z)
  GPIO.out_w1tc = BK;     // pre-set output value 0 again
}
static inline int IRAM_ATTR bkRead() { return (GPIO.in >> PIN_BKGD) & 1; }
static inline void rsLow() { GPIO.enable_w1ts = RS; }
static inline void rsRelease() { GPIO.enable_w1tc = RS; }

static void __attribute__((noinline)) IRAM_ATTR txBits(uint32_t v, int n) {
  uint32_t t = ccount();
  for (int i = n - 1; i >= 0; --i) {
    bkLow();
    waitUntil(t + (((v >> i) & 1) ? T.t4 : T.t13));
    bkSpeedupRelease();
    t += T.tbit;
    waitUntil(t);
  }
}

static uint32_t __attribute__((noinline)) IRAM_ATTR rxBits(int n) {
  uint32_t v = 0, t = ccount();
  for (int i = 0; i < n; ++i) {
    bkLow();
    waitUntil(t + T.t4);  // >= 2 cycles low, release before cycle 7
    bkRelease();
    waitUntil(t + T.tsample);
    v = (v << 1) | (uint32_t)bkRead();
    t += T.tbit;
    waitUntil(t);
  }
  return v;
}

static uint32_t __attribute__((noinline)) IRAM_ATTR readRaw(uint32_t cmdAddr) {
  portENTER_CRITICAL(&mux);
  txBits(cmdAddr, 24);
  uint32_t t = ccount();
  waitUntil(t + T.tAddrWait);
  uint32_t d = rxBits(16);
  portEXIT_CRITICAL(&mux);
  return d;
}

static void __attribute__((noinline)) IRAM_ATTR writeRawCrit(uint32_t cmdAddr, uint16_t data) {
  portENTER_CRITICAL(&mux);
  txBits(cmdAddr, 24);
  txBits(data, 16);
  uint32_t t = ccount();
  waitUntil(t + T.tAddrWait);
  portEXIT_CRITICAL(&mux);
}

static const char *__attribute__((noinline)) IRAM_ATTR syncRaw(uint32_t &ticks) {
  if (!bkRead()) return "BKGD is stuck LOW (wrong pad? short? target unpowered?)";
  const uint32_t us = s_cpuMhz;
  const char *err = nullptr;
  uint32_t t1 = 0, t2 = 0;
  portENTER_CRITICAL(&mux);
  uint32_t t0 = ccount();
  bkLow();
  waitUntil(t0 + 2000 * us);  // 2 ms low = SYNC request
  bkSpeedupRelease();
  uint32_t t = ccount();
  while (!bkRead())
    if (ccount() - t > 200 * us) { err = "BKGD does not return HIGH after the SYNC request"; break; }
  if (!err) {
    t = ccount();
    while (bkRead())
      if (ccount() - t > 10000 * us) { err = "no SYNC response (BDM not active, wrong pad or no clock)"; break; }
    t1 = ccount();
  }
  if (!err) {
    while (!bkRead())
      if (ccount() - t1 > 20000 * us) { err = "SYNC response does not end (BKGD stays LOW)"; break; }
    t2 = ccount();
  }
  portEXIT_CRITICAL(&mux);
  if (!err) ticks = t2 - t1;
  return err;
}

// ---------------------------------------------------------------- public API
static uint32_t cyc(uint32_t n) { return (uint32_t)(((uint64_t)n * T.tc256) >> 8); }

static void setTiming(uint32_t syncTicks) {
  T.syncTicks = syncTicks;
  T.tc256 = syncTicks * 2;  // /128 cycles * 256
  T.t4 = cyc(4);
  T.t13 = cyc(13);
  T.tbit = cyc(18);        // 16 cycles minimum + margin
  T.tAddrWait = cyc(200);  // >= 150 bus cycles, < 512 (timeout)
  T.tsample = cyc(s_sampleCyc);
  T.valid = true;
}

void pinsSafe() {
  gpio_config_t c = {};
  c.pin_bit_mask = BK | RS;
  c.mode = GPIO_MODE_INPUT;
  c.pull_up_en = GPIO_PULLUP_ENABLE;
  c.pull_down_en = GPIO_PULLDOWN_DISABLE;
  c.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&c);
  GPIO.out_w1tc = BK | RS;
  GPIO.enable_w1tc = BK | RS;
  esp_rom_gpio_connect_out_signal(PIN_BKGD, SIG_GPIO_OUT_IDX, false, false);
  esp_rom_gpio_connect_out_signal(PIN_RESET, SIG_GPIO_OUT_IDX, false, false);
  GPIO.enable_w1tc = BK | RS;
}

void begin() {
  pinsSafe();
  s_cpuMhz = getCpuFrequencyMhz();
}

int bkgdLevel() { return bkRead(); }
int resetLevel() { return (GPIO.in >> PIN_RESET) & 1; }
bool synced() { return T.valid; }
void invalidate() { T.valid = false; }
uint32_t cpuMHz() { return s_cpuMhz; }
uint8_t sampleCycle() { return s_sampleCyc; }
void setSampleCycle(uint8_t c) {
  s_sampleCyc = c;
  if (T.valid) T.tsample = cyc(c);
}
double bdmClockMHz() { return T.valid ? 128.0 * s_cpuMhz / T.syncTicks : 0.0; }

const char *sync() {
  uint32_t ticks = 0;
  const char *e = syncRaw(ticks);
  if (!e) setTiming(ticks);
  return e;
}

bool readWord(uint8_t op, uint16_t addr, uint16_t &w) {
  if (!T.valid || !bkRead()) return false;
  w = (uint16_t)readRaw(((uint32_t)op << 16) | addr);
  delayMicroseconds(100);
  return true;
}

bool readByte(uint8_t op, uint16_t addr, uint8_t &b) {
  uint16_t w;
  if (!readWord(op, addr, w)) return false;
  b = (addr & 1) ? (w & 0xFF) : (w >> 8);
  return true;
}

void writeRaw(uint8_t op, uint16_t addr, uint16_t data) {
  if (!T.valid || !bkRead()) return;
  writeRawCrit(((uint32_t)op << 16) | addr, data);
  delayMicroseconds(50);
}

bool setGlobalPage(uint8_t page, bool enable) {
  uint8_t v = (enable ? 0x80 : 0x00) | (page & 0x7F);
  writeRaw(WRITE_BD_BYTE, BDMGPR, (uint16_t)v << 8);  // even address -> high byte
  uint8_t rb = 0;
  return readByte(READ_BD_BYTE, BDMGPR, rb) && rb == v;
}

bool readGlobal(uint32_t addr, uint8_t *buf, size_t len, uint32_t &retries, uint32_t &errors) {
  if (!T.valid || (addr & 1) || (len & 1)) return false;
  int curPage = -1;
  for (size_t i = 0; i < len; i += 2) {
    uint32_t a = addr + i;
    int page = (a >> 16) & 0x7F;
    if (page != curPage) {
      if (!setGlobalPage(page, true)) { errors++; return false; }
      curPage = page;
    }
    uint16_t ad = (uint16_t)(a & 0xFFFF), w1 = 0, w2 = 0, w = 0;
    bool ok1 = readWord(READ_WORD, ad, w1), ok2 = readWord(READ_WORD, ad, w2);
    if (ok1 && ok2 && w1 == w2) {
      w = w1;
    } else {
      retries++;
      bool good = false;
      for (int k = 0; k < 4 && !good; ++k) {
        uint16_t w3 = 0;
        if (readWord(READ_WORD, ad, w3) && ((ok1 && w3 == w1) || (ok2 && w3 == w2))) { w = w3; good = true; }
        else if (ok1 && ok2) { w1 = w2; w2 = w3; }
      }
      if (!good) { errors++; w = w1; }
    }
    buf[i] = w >> 8;
    buf[i + 1] = w & 0xFF;
  }
  setGlobalPage(0, false);
  return true;
}

const char *enterViaReset() {
  pinsSafe();
  T.valid = false;
  rsLow();
  bkLow();
  delay(20);
  rsRelease();
  uint32_t t = millis();
  while (!resetLevel()) {
    if (millis() - t > 500) {
      bkRelease();
      return "RESET stays LOW after release (held by a reset/supervisor IC on the board?)";
    }
  }
  delay(5);  // MODC is latched on the rising RESET edge – keep BKGD low a bit longer
  portENTER_CRITICAL(&mux);
  bkSpeedupRelease();
  portEXIT_CRITICAL(&mux);
  delay(20);
  return nullptr;
}

// Power-on entry: hold BKGD low, wait until the target is powered, keep it low while the board's
// reset supervisor releases RESET, then release BKGD -> special single-chip mode, BDM active.
// Power detection without the ESP pull-up: charge the line high for a moment and read it back.
// Unpowered target (or a level shifter whose high side is unpowered) pulls it back LOW.
PowerEntry enterViaPowerOn(uint32_t timeoutMs, uint32_t &detectMs) {
  pinsSafe();
  T.valid = false;
  gpio_pullup_dis((gpio_num_t)PIN_BKGD);
  delay(5);
  int pre;
  portENTER_CRITICAL(&mux);
  bkSpeedupRelease();
  { uint32_t t = ccount(); waitUntil(t + 3 * s_cpuMhz); }
  pre = bkRead();
  portEXIT_CRITICAL(&mux);
  if (pre) { gpio_pullup_en((gpio_num_t)PIN_BKGD); return PowerEntry::ALREADY_POWERED; }
  bkLow();
  uint32_t t0 = millis();
  bool on = false;
  while (millis() - t0 < timeoutMs) {
    int v;
    portENTER_CRITICAL(&mux);
    bkSpeedupRelease();
    uint32_t t = ccount();
    waitUntil(t + 3 * s_cpuMhz);
    v = bkRead();
    bkLow();
    portEXIT_CRITICAL(&mux);
    if (v) { on = true; break; }
    delay(2);
  }
  if (!on) { bkRelease(); gpio_pullup_en((gpio_num_t)PIN_BKGD); return PowerEntry::TIMEOUT; }
  detectMs = millis() - t0;
  delay(300);  // reset supervisor releases RESET while BKGD is still low
  gpio_pullup_en((gpio_num_t)PIN_BKGD);
  portENTER_CRITICAL(&mux);
  bkSpeedupRelease();
  portEXIT_CRITICAL(&mux);
  delay(20);
  return PowerEntry::OK;
}

}  // namespace bdm
