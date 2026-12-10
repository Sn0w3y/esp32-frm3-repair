// Low-level S12X BDM (Background Debug Mode) host for ESP32-S3.
// Reference: NXP MC9S12XE-Family Reference Manual Rev. 1.25, chapter 7 (S12XBDMV2).
#pragma once
#include <Arduino.h>

namespace bdm {

constexpr int PIN_BKGD = 4;   // -> target BKGD pad
constexpr int PIN_RESET = 6;  // -> target RESET pad (optional, only for 'reset' entry)

// BDM hardware commands (RM table 7-6)
constexpr uint8_t READ_BD_BYTE = 0xE4;
constexpr uint8_t READ_BYTE = 0xE0;
constexpr uint8_t READ_WORD = 0xE8;
constexpr uint8_t WRITE_BD_BYTE = 0xC4;
constexpr uint8_t WRITE_BYTE = 0xC0;
constexpr uint8_t WRITE_WORD = 0xC8;

// BDM register addresses (local, in BDM space)
constexpr uint16_t BDMSTS = 0xFF01;
constexpr uint16_t BDMGPR = 0xFF08;
constexpr uint16_t FAMILY_ID = 0xFF0F;  // 0xC1 for S12X

void begin();                 // pins high-impedance, CPU clock
void pinsSafe();              // BKGD/RESET high-impedance with pull-ups
int bkgdLevel();
int resetLevel();

bool synced();                // valid timing from a SYNC measurement
const char *sync();           // measure SYNC pulse, set timing; nullptr = OK
double bdmClockMHz();         // after sync
void invalidate();
void setSampleCycle(uint8_t cyc);  // read sample point (target cycles), default 10
uint8_t sampleCycle();

bool readWord(uint8_t op, uint16_t addr, uint16_t &w);
bool readByte(uint8_t op, uint16_t addr, uint8_t &b);
void writeRaw(uint8_t op, uint16_t addr, uint16_t data);  // no checks – use frm3:: wrappers

bool setGlobalPage(uint8_t page, bool enable);             // BDMGPR (volatile)
// Robust read of the global address space (each word read twice, majority vote on mismatch).
bool readGlobal(uint32_t addr, uint8_t *buf, size_t len, uint32_t &retries, uint32_t &errors);

// Entry into special single-chip mode (BDM active, CPU halted)
const char *enterViaReset();  // needs RESET wire and a RESET line that is not held by the board
enum class PowerEntry { OK, ALREADY_POWERED, TIMEOUT };
// Hold BKGD low and wait until the target gets power (user switches the bench supply on).
PowerEntry enterViaPowerOn(uint32_t timeoutMs, uint32_t &detectMs);

uint32_t cpuMHz();

}  // namespace bdm
