#pragma once
#include <Arduino.h>

// Console output goes to the native USB port (USB-Serial-JTAG) and UART0 at the same time,
// so it works no matter which USB-C socket of the dev board is used.
extern Print &con;
