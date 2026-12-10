# Hardware

## ESP32 side
Any ESP32-S3 board works; the firmware assumes the common **ESP32-S3-DevKitC-1 (N16R8)** layout:

| ESP32-S3 | use |
|---|---|
| GPIO4 | **BKGD** (BDM data line) |
| GPIO6 | RESET (optional, only for the `reset` entry method) |
| GND | common ground with the FRM3 **and** the bench supply |
| GPIO48 | on-board WS2812 RGB status LED |
| GPIO0 | BOOT button – hold 2 s to start the autofix |

Both USB-C sockets work (native USB and the UART bridge), the console runs on both at 115200 baud.

Do **not** connect the ESP32's 5V or 3V3 pins to the FRM3.

## FRM3 side
The module is powered **directly on its VCC test pad from a bench supply: 5.00 V, current limit ~0.2 A**.
Nothing is connected to the vehicle connector (no 12 V).

Why 5 V: the board's voltage regulator has a reset supervisor that keeps the MCU in reset while VCC is below
roughly 4.5 V (observed: held at 3.3 V and 4.0 V, released at 5.0 V).

The four BDM pads (VCC, GND, BKGD, RESET) are test pads on the back side of the PCB. Pictures of their
positions are easy to find in the FRM repair community. Verify them with a multimeter against the
MCU pins (MC9S12XEQ384 in LQFP-144, NXP RM table 1-9):

| signal | LQFP-144 pin | check (unpowered, continuity) |
|---|---|---|
| BKGD/MODC | 25 | no continuity to GND or VCC |
| RESET | 54 | no continuity to GND |
| VDDX (5 V) | 26, 53 (VDDR 55) | 26/53/55 connected together |
| VSSX (GND) | 27, 52 | continuity to GND |

Pin 1 is marked by the small dot; pins are counted counter-clockwise, 36 per side. Note that RESET (54) sits
right next to VDDX2 (53) and VSSX2 (52) – watch out for solder bridges.

The LQFP-112 package (suffix MAL) has different pin numbers (BKGD 23, RESET 42) – FRM3 boards seen so far use
the 144-pin package (suffix MAG).

## BKGD connection options
The S12X runs at 5 V, the ESP32-S3 at 3.3 V and its pins are **not 5 V tolerant**.

1. **1 kΩ series resistor (recommended minimum)** – GPIO4 → 1 kΩ → BKGD. Limits the current of the chip's
   5 V speed-up pulses into the ESP32's clamp diodes. The host side drives 3.3 V, which is above the S12X input
   high threshold (0.65 × 5 V = 3.25 V), and the chip's own pull-up then pulls the line to 5 V.
2. **Direct connection** – worked in practice (BKGD has only a 25–50 kΩ pull-up, so the static current into
   the ESP32 pin is tens of µA), but it is outside the ESP32 specification.
3. **Bidirectional level shifter** (BSS138-type module or a discrete N-MOSFET: gate to 3.3 V, source to GPIO4,
   drain to BKGD, 1–4.7 kΩ pull-up from BKGD to the 5 V supply). Fully in spec. The firmware's power
   detection also works through it: with the supply off the 5 V side is pulled to 0 V, so the ESP32 side reads LOW.
   Any logic-level N-MOSFET will do, e.g. the dual MOSFET (8205A) from a TP4056/DW01A charger board after
   removing the DW01A and tying both gates to 3.3 V.

The firmware tunes the read sample point automatically (family ID must read as 0xC1), so slower edges through
a resistor or shifter are tolerated.

## RESET wire (optional)
Not needed. The firmware enters BDM by holding BKGD low while the supply is switched on; the reset supervisor
releases RESET a few milliseconds later and the MCU latches special single-chip mode. A RESET wire on GPIO6 is
only used by the `reset` command and only works when nothing on the board holds RESET low.

## Measured on the test module
- current draw in BDM: ~20–30 mA at 5.00 V
- BDM clock 5.00 MHz after reset → 10.00 MHz crystal (bus = OSCCLK/2 in special mode)
- one D-Flash read (32 KB, every word read twice): ~10 s; P-Flash 512 KB: ~150 s
