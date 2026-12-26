# STM32L452 Scoreboard PCB Hardware Description

## Purpose and interpretation rules

This document describes the electrical connections shown in `Score_Board_Display.pdf` (schematic dated **2026-09-23**). It intentionally does not describe the scoreboard's application behavior.

Use these rules when generating firmware:

- Treat the tables in this document as the board-support-package pin map.
- GPIO reset signals for the TLC59116 devices are active-low.
- TLC59116 addresses below are 7-bit I2C addresses. Do not left-shift them in board-level constants; only shift if a specific low-level API requires an 8-bit address byte.
- The suffixes `NH`, `NA`, `SH`, and `SA` are interpreted as Name Home, Name Away, Score Home, and Score Away.
- The 2026-09-23 schematic is a revision of the board first documented from the 2026-08-26 schematic. The differences are listed in **Revision changes (2026-08-26 to 2026-09-23)**. Firmware written for boards built to the 2026-08-26 schematic must not assume the new pin map, and vice versa.
- Some connections still appear electrically incorrect or unconfirmed. They are recorded exactly as drawn and listed in **Schematic issues requiring confirmation**. Firmware must not assume those problems have been corrected on the PCB.
- A hardware-validation pass on 2026-08-27 (on a board built to the 2026-08-26 schematic) found two errors in the as-drawn I2C tables (away-score bus, middle name-digit address). Those tables were corrected in place; the findings are summarized in **Hardware validation corrections**. The 2026-09-23 schematic draws both items the same way as the corrected tables.

## Revision changes (2026-08-26 to 2026-09-23)

| # | Item | 2026-08-26 schematic | 2026-09-23 schematic | Firmware impact |
| ---: | --- | --- | --- | --- |
| 1 | CAN signal direction | Net `CAN_RX` (PB12) went to ATA6561 TXD, net `CAN_TX` (PB13) to RXD (crossed) | PB12 `CAN_RX` receives from ATA6561 RXD (pin 4); PB13 `CAN_TX` drives ATA6561 TXD (pin 1) | CAN1 is usable with the default pins (PB12 = RX, PB13 = TX, AF10; AF9 on these pins is the TSC, which drives them low) |
| 2 | ATA6561 VCC | +9 V (above absolute maximum) | +5 V from the new U15 regulator | None |
| 3 | Regulators | U13 TPS62172DSGR, 3.3 V only | U13 TPS62142RGTR (3.3 V) and U15 TPS62143RGTR (5 V); power-rail LEDs D9-D11 and test points TP1-TP4 added | None |
| 4 | 16 MHz oscillator | `CLK` went to PC14-OSC32_IN | `CLK` goes to PH0-OSC_IN (pin 5) | HSE bypass at 16 MHz is now valid; HSI16 still works |
| 5 | Away-score reset | `RESET_CH7` on PB14 | `RESET_CH7` on **PB1** (pin 27); PB14 is now unconnected | Firmware must drive PB1 for the away-score driver reset |
| 6 | Status LEDs | None | `MCU_LED` (PA5), `RX_LED` (PC4), `TX_LED` (PC5) | Optional; active-high |
| 7 | USB data-line nets | PA11 = `USB_D_N`, PA12 = `USB_D_P` | PA11 = `USB_D_P`, PA12 = `USB_D_N` (as drawn) | See issue 4 below; USB is not used by current firmware |

Checked against the 2026-09-23 schematic and unchanged: I2C bus assignment and pins, all TLC59116 addresses (including `U9_SA` on I2C2 and the `0x62` strap on `U5_NH`/`U5_NA`), reset GPIOs other than `RESET_CH7`, all three segment-output maps, the J2 pinout, the SWD header, NRST, and the BOOT0 strap.

## Hardware validation corrections

Recorded 2026-08-27 during first bring-up of the 2026-08-26 board (PlatformIO + ST-Link, segment-sweep test firmware). The corrected values below match what the 2026-09-23 schematic now draws. They supersede the original as-drawn values everywhere in this document.

### 1. Away-score driver is on I2C2, not I2C1

`U9_SA` (away score, address `0x60`) is physically wired to **I2C2 (PB10/PB11)**, sharing that bus with the three away-name drivers. The original tables placed it on I2C1. Confirmed by the board owner.

Consequences:

- **There is no `0x60` address collision.** `U9_SH` (`0x60`) is the only device at that address on I2C1; `U9_SA` (`0x60`) is the only device at that address on I2C2.
- Every driver is independently addressable. The reset-line "device-select" discussion (previously in the I2C4 section) does not apply and has been removed.
- I2C2 carries four drivers: `0x6F`, `0x62`, `0x6C`, `0x60`.

### 2. Middle name-digit drivers are at `0x62`, not `0x63`

`U5_NH` and `U5_NA` (home / away name digit 2) address to 7-bit **`0x62`**. The as-drawn tables recorded `0x63`.

The strap pins read (RHB pin order) A0 = 0, A1 = 1, A2 = 0, A3 = 0. In the datasheet's MSB-first `110 A3 A2 A1 A0` form that is `110 0010` = `0x62`. Only A1 is tied to 3V3; A0/A2/A3 are tied to GND. (An earlier revision of this note said `0x64`, from a misread of the strap order - that was wrong.)

Confirmed during bring-up 2026-08-27 by an I2C bus scan: on each bus exactly four drivers answer - `0x60`, `0x62`, `0x6C`, `0x6F` - and the device at `0x62` was the only one still showing the power-on `MODE1 = 0x11` (every address a prior test flash had written read back `0x00`), i.e. it was the untouched middle-digit driver. A phantom ACK also appears at `0x6B` on both buses (address acknowledges, no register transaction completes); it is not one of the four real drivers and is treated as a bus artifact.

## Hardware inventory

| Block | Display devices | LED-driver devices | MCU interface |
| --- | --- | --- | --- |
| Home name | 3 x PSA12-11SURKWA 16-segment, `U1_NH` to `U3_NH` | 3 x TLC59116IRHBR, `U4_NH` to `U6_NH` | I2C1 plus three reset GPIOs |
| Away name | 3 x PSA12-11SURKWA 16-segment, `U1_NA` to `U3_NA` | 3 x TLC59116IRHBR, `U4_NA` to `U6_NA` | I2C2 plus three reset GPIOs |
| Home score | 2 x SA18-11SURKWA 7-segment, `U7_SH` and `U8_SH` | 1 x TLC59116IRHBR, `U9_SH` | I2C1 plus one reset GPIO |
| Away score | 2 x SA18-11SURKWA 7-segment, `U7_SA` and `U8_SA` | 1 x TLC59116IRHBR, `U9_SA` | I2C2 plus one reset GPIO |
| Period | 1 x SC10-21SURKWA 7-segment, `U11` | 1 x TLC59116IRHBR, `U12` | I2C4 plus one reset GPIO |
| Status LEDs | `D14` (MCU), `D12` (CAN RX), `D13` (CAN TX) | none (direct GPIO through 680 Ohm) | PA5, PC4, PC5 |

The PCB therefore contains nine TLC59116 constant-current, 16-channel LED drivers.

## MCU

- Device: `STM32L452RCT6`, reference `U10`, LQFP64.
- MCU and digital logic voltage: 3.3 V.
- The STM32L452 contains classic CAN 2.0B hardware. It does not contain an FDCAN peripheral and does not support CAN FD frames.
- No UART is connected to an external connector in the schematic.

### MCU signal assignment

| MCU pin | Package pin | Schematic net | Required role |
| --- | ---: | --- | --- |
| PB8 | 61 | `SCL1` | I2C1 SCL, shared by home-name drivers and the home-score driver |
| PB9 | 62 | `SDA1` | I2C1 SDA, shared by home-name drivers and the home-score driver |
| PB10 | 29 | `SCL2` | I2C2 SCL, shared by away-name drivers and the away-score driver |
| PB11 | 30 | `SDA2` | I2C2 SDA, shared by away-name drivers and the away-score driver |
| PC0 | 8 | `SCL4` | I2C4 SCL, period-display bus |
| PC1 | 9 | `SDA4` | I2C4 SDA, period-display bus |
| PC10 | 51 | `RESET_CH0` | Active-low reset for home-name digit 1 driver |
| PC11 | 52 | `RESET_CH1` | Active-low reset for home-name digit 2 driver |
| PC12 | 53 | `RESET_CH2` | Active-low reset for home-name digit 3 driver |
| PC13 | 2 | `RESET_CH3` | Active-low reset for home-score driver |
| PB15 | 36 | `RESET_CH4` | Active-low reset for away-name digit 1 driver |
| PC6 | 37 | `RESET_CH5` | Active-low reset for away-name digit 2 driver |
| PC7 | 38 | `RESET_CH6` | Active-low reset for away-name digit 3 driver |
| PB1 | 27 | `RESET_CH7` | Active-low reset for away-score driver (was PB14 on the 2026-08-26 board) |
| PA2 | 16 | `RESET_CH8` | Active-low reset for period driver |
| PA5 | 21 | `MCU_LED` | Drives `D14` through `R10` (680 Ohm) to ground; high = lit |
| PC4 | 24 | `RX_LED` | Drives `D12` through `R27` (680 Ohm) to ground; high = lit |
| PC5 | 25 | `TX_LED` | Drives `D13` through `R28` (680 Ohm) to ground; high = lit |
| PB12 | 33 | `CAN_RX` | CAN1_RX (AF10), fed by ATA6561 RXD pin 4 |
| PB13 | 34 | `CAN_TX` | CAN1_TX (AF10), drives ATA6561 TXD pin 1 |
| PA11 | 44 | `USB_D_P` | Connected to the USB-C D+ pins as drawn; see issue 4 |
| PA12 | 45 | `USB_D_N` | Connected to the USB-C D- pins as drawn; see issue 4 |
| PA13 | 46 | `SWDIO` | SWD data |
| PA14 | 49 | `SWCLK` | SWD clock |
| PH0-OSC_IN | 5 | `CLK` | 16 MHz external clock input from the active oscillator (HSE bypass) |
| NRST | 7 | `NRST` | MCU hardware reset |
| PH3-BOOT0 | 60 | `BOOT` | Boot-mode strap, pulled low |

All other GPIO pins shown in the MCU bank are unconnected (PB14, PC14-OSC32_IN, PC15-OSC32_OUT, and PH1-OSC_OUT included).

## I2C buses and LED-driver addressing

All three I2C buses use discrete 4.7 kOhm pull-ups to 3.3 V on both SCL and SDA. TLC59116 logic VCC is 3.3 V. Every TLC59116 has a 1 uF local VCC bypass capacitor.

The TLC59116 7-bit hardware address is binary `110 A3 A2 A1 A0`.

### I2C1: home-name and home-score displays

- MCU: PB8/SCL and PB9/SDA.
- Pull-ups: R9 and R17, 4.7 kOhm to 3.3 V.

| Driver | Physical digit | A3 A2 A1 A0 | 7-bit address | Reset net | MCU GPIO |
| --- | --- | --- | ---: | --- | --- |
| `U4_NH` | Home name digit 1 | 1 1 1 1 | `0x6F` | `RESET_D1` / `RESET_CH0` | PC10 |
| `U5_NH` | Home name digit 2 | 0 0 1 0 | `0x62` | `RESET_D2` / `RESET_CH1` | PC11 |
| `U6_NH` | Home name digit 3 | 1 1 0 0 | `0x6C` | `RESET_D3` / `RESET_CH2` | PC12 |
| `U9_SH` | Home score | 0 0 0 0 | `0x60` | `RESET_CH3` | PC13 |

All four I2C1 addresses are distinct. The identical address values on I2C2 below are not collisions because I2C1 and I2C2 are independent physical buses.

### I2C2: away-name and away-score displays

- MCU: PB10/SCL and PB11/SDA.
- Pull-ups: R18 and R19, 4.7 kOhm to 3.3 V.

| Driver | Physical digit | A3 A2 A1 A0 | 7-bit address | Reset net | MCU GPIO |
| --- | --- | --- | ---: | --- | --- |
| `U4_NA` | Away name digit 1 | 1 1 1 1 | `0x6F` | `RESET_D1` / `RESET_CH4` | PB15 |
| `U5_NA` | Away name digit 2 | 0 0 1 0 | `0x62` | `RESET_D2` / `RESET_CH5` | PC6 |
| `U6_NA` | Away name digit 3 | 1 1 0 0 | `0x6C` | `RESET_D3` / `RESET_CH6` | PC7 |
| `U9_SA` | Away score | 0 0 0 0 | `0x60` | `RESET_CH7` | **PB1** |

All four I2C2 addresses are distinct.

### I2C4: period display

- MCU: PC0/SCL and PC1/SDA.
- Pull-ups: R20 and R21, 4.7 kOhm to 3.3 V.
- The period driver has A3:A0 tied low and therefore uses 7-bit address `0x60`.

| Driver | Display block | Address | Reset net | MCU GPIO |
| --- | --- | ---: | --- | --- |
| `U12` | Period | `0x60` | `RESET_CH8` | PA2 |

The period driver's `0x60` address does not conflict with anything because I2C4 is a separate physical bus. With `U9_SA` on I2C2 (see **Hardware validation corrections**), each of `U9_SH`, `U9_SA`, and `U12` is the sole `0x60` device on its own bus, so no address collision exists and no reset-line device-select scheme is needed.

### LED-driver reset and current configuration

- Every TLC59116 RESET pin has its own 4.7 kOhm pull-up to 3.3 V, so each driver normally leaves reset when the MCU pin is high or high-impedance. An MCU reset pin that is left undriven therefore does not hold its driver in reset.
- Assert reset by driving the corresponding GPIO low.
- Every TLC59116 REXT pin uses 4.7 kOhm to ground.
- At the TLC59116 full/default current-gain setting, 4.7 kOhm corresponds to approximately 4.0 mA target sink current per enabled channel: `(1.25 V / 4.7 kOhm) x 15`.
- LED brightness is controlled by the TLC59116 registers/PWM. The MCU does not directly drive any segment.
- No individual series resistor is placed between a TLC59116 output and an LED segment.

## Segment-output mapping

TLC59116 outputs are current sinks. A segment is illuminated by enabling the driver output connected to that segment, provided the display common connection is electrically compatible.

### 16-segment name digit mapping

The PSA12-11SURKWA is a 16-segment alphanumeric digit (the datasheet title, not "14-segment"). The mapping below is identical for all six name digits. Substitute the digit number for `n`. The segment letters are the Kingbright datasheet names; physical positions:

| Datasheet seg | Position | Datasheet seg | Position |
| --- | --- | --- | --- |
| `a` | top-left horizontal | `b` | top-right horizontal |
| `f` | bottom-left horizontal | `e` | bottom-right horizontal |
| `h` | upper-left vertical | `c` | upper-right vertical |
| `g` | lower-left vertical | `d` | lower-right vertical |
| `u` | centre-left horizontal | `p` | centre-right horizontal |
| `k` | diagonal, top-left to centre | `n` | diagonal, top-right to centre |
| `t` | diagonal, bottom-left to centre | `r` | diagonal, bottom-right to centre |
| `m` | centre vertical, upper half | `s` | centre vertical, lower half |

| TLC59116 output | Display segment |
| ---: | --- |
| OUT0 | `Dn_F` |
| OUT1 | `Dn_G` |
| OUT2 | `Dn_T` |
| OUT3 | `Dn_S` |
| OUT4 | `Dn_U` |
| OUT5 | `Dn_H` |
| OUT6 | `Dn_K` |
| OUT7 | `Dn_M` |
| OUT8 | `Dn_A` |
| OUT9 | `Dn_B` |
| OUT10 | `Dn_N` |
| OUT11 | `Dn_C` |
| OUT12 | `Dn_P` |
| OUT13 | `Dn_R` |
| OUT14 | `Dn_D` |
| OUT15 | `Dn_E` |

The PSA12-11SURKWA decimal-point pin is not connected. Its common-anode pins are tied to +9 V.

### Two-digit score mapping

The mapping below is identical for the home-score driver `U9_SH` and away-score driver `U9_SA`.

| TLC59116 output | Display/segment |
| ---: | --- |
| OUT0 | Digit 2, G |
| OUT1 | Digit 2, F |
| OUT2 | Digit 2, A |
| OUT3 | Digit 2, B |
| OUT4 | Unconnected |
| OUT5 | Digit 2, C |
| OUT6 | Digit 2, D |
| OUT7 | Digit 2, E |
| OUT8 | Digit 1, C |
| OUT9 | Digit 1, D |
| OUT10 | Digit 1, E |
| OUT11 | Unconnected |
| OUT12 | Digit 1, G |
| OUT13 | Digit 1, F |
| OUT14 | Digit 1, A |
| OUT15 | Digit 1, B |

Both SA18-11SURKWA displays are common-anode devices with their common pins tied to +9 V. Decimal points are unconnected.

### Period mapping

| TLC59116 output | Display segment |
| ---: | --- |
| OUT0 | C |
| OUT1 | D |
| OUT2 | E |
| OUT3-OUT11 | Unconnected |
| OUT12 | G |
| OUT13 | F |
| OUT14 | A |
| OUT15 | B |

The SC10-21SURKWA decimal point is unconnected. The schematic connects both of its common pins to +9 V, but the attached SC10-21SURKWA datasheet identifies the part as common-cathode. See the hardware warning below.

## CAN interface

### External connector J2

J2 is a JST B5B-PH-K-S(LF)(SN), 5-position connector.

| J2 pin | Connection |
| ---: | --- |
| 1 | `CAN_N`, routed to ATA6561 CANL |
| 2 | `CAN_P`, routed to ATA6561 CANH |
| 3 | Ground |
| 4 | +9 V input before the R16/FB1 input filter |
| 5 | Ground |

There is no 120 Ohm CAN termination resistor on the display PCB. D2 and D3 shunt the two CAN lines to ground as protection devices. (The Controller PCB carries a 120 Ohm resistor, `R31`, across CANH/CANL on its own transceiver.)

### ATA6561 transceiver U14

- Device: ATA6561-GBQW-N.
- Pin 7 CANH -> `CAN_P` -> J2 pin 2.
- Pin 6 CANL -> `CAN_N` -> J2 pin 1.
- Pin 5 VIO -> 3.3 V, with C24 = 100 nF to ground.
- Pin 3 VCC -> **+5 V** (U15 output), with C23 = 100 nF to ground.
- Pin 8 STBY -> ground, permanently selecting normal operation. The MCU cannot command standby.
- Pins 2 and exposed pad 9 -> ground.
- Pin 1 TXD <- schematic net `CAN_TX` <- MCU PB13 (CAN1_TX).
- Pin 4 RXD -> schematic net `CAN_RX` -> MCU PB12 (CAN1_RX).

The TXD/RXD connections follow normal convention (MCU CAN_TX -> transceiver TXD, transceiver RXD -> MCU CAN_RX) and match the STM32 alternate functions on PB12/PB13. Boards built to the 2026-08-26 schematic had these two connections crossed and VCC on +9 V; see **Revision changes**.

### CAN activity LEDs

`D12` (`RX_LED`, PC4) and `D13` (`TX_LED`, PC5) are ordinary GPIO-driven indicator LEDs, each through a 680 Ohm resistor to ground. They are not hardware-tied to the transceiver RXD/TXD lines, so they light only if firmware drives them.

## USB-C interface

- Connector: J3, USB4120-03-C.
- USB-C A6/B6 (D+) are tied together and connect to net `USB_D_P`, which the schematic routes to MCU PA11 (pin 44). A7/B7 (D-) are tied together and connect to net `USB_D_N`, routed to MCU PA12 (pin 45). See issue 4: this is the opposite of the STM32L452 silicon roles.
- D+ and D- each have a shunt protection device to ground: D5 on `USB_D_P`, D4 on `USB_D_N`.
- CC1 and CC2 each have a 5.1 kOhm pull-down to ground (R23 and R24), configuring the board as a USB sink/device.
- All connector ground pins and all shield pins are tied directly to PCB ground.
- USB VBUS pins A4, A9, B4, and B9 are intentionally unconnected in the schematic. The board is self-powered from J2 and does not use USB VBUS.
- SBU1 and SBU2 are unconnected.
- There are no USB D+/D- series resistors shown.

## Clock, reset, boot, and debug

### Clock source

- Y1 is an ECS-2520MV-160-CN-TR, 16 MHz active oscillator.
- Y1 VDD (pin 4) and TRI_STATE (pin 1) are tied to 3.3 V.
- Y1 GND is grounded and C10 = 100 nF bypasses its supply.
- Y1 output (pin 3) passes through R5 = 22 Ohm to net `CLK`.
- `CLK` connects to MCU pin 5, PH0-OSC_IN, which is the high-speed external clock input. PH1-OSC_OUT, PC14-OSC32_IN and PC15-OSC32_OUT are unconnected.

Because the source is an active oscillator driving OSC_IN directly, configure HSE in **bypass** mode (`RCC_HSE_BYPASS`), not crystal mode. The frequency is 16 MHz; the HAL default `HSE_VALUE` is 8 MHz and must be set to `16000000U` if HSE is used. The internal HSI16 remains a valid clock source.

### MCU reset and boot strap

- NRST has C17 = 100 nF to ground.
- BOOT0/PH3 is pulled to ground through R6 = 4.7 kOhm, selecting normal Flash boot by default.

### SWD header J1

- Header: FTSH-107-01-L-DV-K-A-P-TR, 2 x 7 positions.
- J1 pin 3 -> 3.3 V target reference.
- J1 pin 4 -> SWDIO -> MCU PA13.
- J1 pin 6 -> SWCLK -> MCU PA14.
- J1 pin 12 -> NRST.
- J1 pins 5 and 7 -> ground.
- Other header positions are shown unconnected.
- D1 protects the 3.3 V reference line to ground. D6, D7, and D8 protect NRST, SWCLK, and SWDIO to ground.

## Power distribution

### Input rail

- Nominal external input is +9 V through J2 pin 4.
- J2 pins 3 and 5 are ground.
- The +9 V input passes through R16 = 0.1 Ohm and ferrite bead FB1 (annotated "~20 kHz cutoff" on the schematic).
- C21 and C22 are each 22 uF from the filtered +9 V rail to ground.
- The filtered +9 V rail feeds the LED-display common pins and the inputs of both buck regulators (U13 and U15). It no longer feeds the CAN transceiver.

### 3.3 V regulator

- U13: TPS62142RGTR, 3.3 V, 2 A buck regulator (3 V to 17 V input, 16-pin VQFN).
- PVIN, AVIN, and EN are tied to +9 V, so the regulator is always enabled when +9 V is present.
- Input capacitor C20 = 22 uF.
- Switching inductor L1 = 2.2 uH.
- Output capacitors C18 = 100 nF and C19 = 22 uF.
- Soft-start capacitor C27 = 390 pF.
- VOS senses the 3.3 V output directly.
- FB, DEF, FSW, AGND, PGND, and the exposed pad are grounded.
- PG is unconnected.

### 5 V regulator

- U15: TPS62143RGTR, 5 V, 2 A buck regulator (same package and 3 V to 17 V input range).
- PVIN, AVIN, and EN are tied to +9 V, so the regulator is always enabled when +9 V is present.
- Input capacitor C30 = 22 uF.
- Switching inductor L2 = 2.2 uH.
- Output capacitors C28 = 100 nF and C29 = 22 uF.
- Soft-start capacitor C31 = 390 pF.
- VOS senses the 5 V output directly.
- FB, DEF, FSW, AGND, PGND, and the exposed pad are grounded.
- PG is unconnected.
- The only load on the 5 V rail is the ATA6561 VCC pin (plus the rail LED).

### Rail indicators and test points

- Power-rail LEDs: D9 on 3.3 V (R8 = 680 Ohm), D10 on 5 V (R22 = 1 kOhm), D11 on +9 V (R25 = 1.8 kOhm), each to ground.
- Test points: TP1 = 3.3 V, TP2 = ground, TP3 = +9 V, TP4 = 5 V.

### 3.3 V loads and MCU decoupling

- 3.3 V powers every STM32 VDD pin, VDDUSB, VDDA/VREF+, and VBAT.
- MCU grounds VSS, VSSA/VREF-, and the other shown ground pins.
- MCU supply decoupling is C14 = 4.7 uF plus C11, C12, C13, C25, and C26 = 100 nF each.
- 3.3 V also powers all TLC59116 VCC pins, ATA6561 VIO, and the 16 MHz oscillator.

## Firmware-facing summary

```text
MCU = STM32L452RCT6

I2C1: PB8=SCL, PB9=SDA
  home_name_1: address=0x6F, reset=PC10 active-low
  home_name_2: address=0x62, reset=PC11 active-low
  home_name_3: address=0x6C, reset=PC12 active-low
  home_score:  address=0x60, reset=PC13 active-low

I2C2: PB10=SCL, PB11=SDA
  away_name_1: address=0x6F, reset=PB15 active-low
  away_name_2: address=0x62, reset=PC6  active-low
  away_name_3: address=0x6C, reset=PC7  active-low
  away_score:  address=0x60, reset=PB1  active-low   (PB14 on the 2026-08-26 board)

I2C4: PC0=SCL, PC1=SDA
  period: address=0x60, reset=PA2 active-low

Every bus has distinct addresses; the shared 0x60 across buses is not a conflict.
Reset pins have external 4.7k pull-ups; an undriven reset GPIO leaves its driver running.

CAN_2_0B: PB12=CAN1_RX (from ATA6561 RXD), PB13=CAN1_TX (to ATA6561 TXD), AF10 (not AF9: that is TSC on these pins)
  Transceiver VCC = +5 V, VIO = 3V3, STBY tied low (always normal mode)
  No termination on this PCB
CLK: 16 MHz active oscillator -> PH0-OSC_IN (use HSE bypass; HSI16 also valid)
LEDs (active-high, 680 ohm to LED, LED to ground): MCU_LED=PA5, RX_LED=PC4, TX_LED=PC5
USB_FS: PA11 = net USB_D_P, PA12 = net USB_D_N (as drawn - see issue 4); self-powered; VBUS not connected
SWD: PA13=SWDIO, PA14=SWCLK, plus NRST
```

## Schematic issues requiring confirmation

These observations affect hardware operation and should be resolved before firmware is expected to compensate:

1. **No CAN FD:** STM32L452RCT6 supports CAN 2.0B, not FDCAN/CAN FD. Firmware should use the STM32 CAN peripheral/HAL CAN API, not HAL FDCAN.
2. **Period-display polarity mismatch:** The attached SC10-21SURKWA datasheet specifies common cathode, while the schematic ties both common pins to +9 V and drives the segments with TLC59116 current sinks. That topology requires a common-anode display and will not operate correctly with the named common-cathode part. The board owner has since fixed the period display on their board and reports it works (2026-09-23); the schematic still shows the original topology, so treat this as a schematic-versus-board discrepancy until the schematic is updated.
3. **USB VBUS absent:** USB device firmware cannot rely on VBUS sensing or bus power because connector VBUS is unconnected.
4. **USB D+/D- appear swapped against the MCU pins:** The schematic routes the connector's D+ pins (`USB_D_P`) to PA11 and the D- pins (`USB_D_N`) to PA12. On the STM32L452, PA11 is USB_DM (D-) and PA12 is USB_DP (D+). As drawn, D+ and D- reach the opposite MCU pins. The 2026-08-26 schematic had them the other way round. Confirm against the layout before relying on USB.
5. **Stale regulator sheet title (documentation only):** The regulator sheet is still titled "TPS62172DSGR 3.3V Regulator", but the parts drawn on it are U13 TPS62142RGTR (3.3 V) and U15 TPS62143RGTR (5 V).

Resolved by the 2026-09-23 schematic (kept here for traceability):

- ATA6561 VCC connected to +9 V (above the 5.5 V absolute maximum) - now on +5 V.
- ATA6561 TXD/RXD crossed against the MCU CAN pins - now wired in normal convention.
- 16 MHz oscillator connected to the PC14-OSC32_IN input instead of PH0-OSC_IN - now on PH0-OSC_IN.

## Schematic Work Arounds

For boards built to the 2026-09-23 schematic:

- The period display works on the board owner's fixed board (see issue 2), so firmware may drive it: `U12` on I2C4 (PC0/PC1, AF2), address `0x60`, reset on PA2. On a board without that fix, driving it reverse-biases each segment (the SC10-21SURKWA has a 5 V per-chip reverse-voltage limit), so don't.
- CAN is usable; no workaround is needed. Use classic CAN 2.0B on PB12/PB13 with AF10.
- Either HSI16 or HSE bypass is valid. CAN bit timing is more tolerant of oscillator error with HSE bypass (an active oscillator) than with HSI16, which is only about +/-1 % at room temperature.
- Do not rely on USB until issue 4 is resolved.

For boards built to the 2026-08-26 schematic:

- Ignore the CAN functionality; any important data can be passed over USB.
- Do not attempt to drive the period display.
- Use the internal clock and ignore the external clock.
- `RESET_CH7` is on PB14, not PB1 (the driver still runs if the pin is left undriven, because of its pull-up).

## Source documents

- `Score_Board_Display.pdf`, schematic dated 2026-09-23.
- TI `TLC59116` datasheet supplied with the schematic.
- Microchip `ATA6560/ATA6561`, DS20005991B.
- Kingbright `PSA12-11SURKWA`, `SA18-11SURKWA`, and `SC10-21SURKWA` datasheets.
- TI `TPS6214x` family datasheet (TPS62142 = 3.3 V, TPS62143 = 5 V); not included in HW_Docs. The earlier TPS62172 datasheet no longer applies to this revision.
- ST product documentation confirms that STM32L452xx provides CAN 2.0B rather than FDCAN.
