# Score Board

A scale model of the jumbotron that hangs over centre ice at Rogers Place, the Edmonton Oilers' home rink. It follows Oilers games live: it connects to Wi-Fi, reads game data from the NHL's web API, and shows the teams, score and period on all four sides. When a goal is scored, an orange light runs around its LEDs.

The enclosure, circuit boards and firmware are all custom.

![The finished scoreboard, lit up, showing UTA and EDM](Build%20Photos/20261218_214053.jpg)

## What it does

The period digit shows `1` to `9`, `o` for overtime, `S` for a shootout and `F` for final. Live scores that are more than 30 s old are dimmed. While the board is dark between games, it stays dark through errors unless a game is due.

<details>
<summary>Full behaviour diagram</summary>

![State diagram of the scoreboard's behaviour](README%20Images/scoreboard-behaviour.png)

The editable version, with detailed firmware states on pages 01 to 03, is [Scoreboard_Behaviour.drawio](Scoreboard_Behaviour.drawio).

</details>

## How it fits together

```text
NHL web API
    |  Wi-Fi
Controller board (ESP32-C5) --- 32 RGB LEDs, 16 on each face
    |  CAN bus, 500 kbit/s, plus 9 V power
    +-- S1: display board (STM32L452)
    +-- S2: display board
    +-- S3: display board
    +-- S4: display board
```

One controller board gets the game data and decides what to show. It sends the same content to four identical display boards, one per side. Each display board turns the text and numbers into lit segments and confirms every update. If one board stops responding, the others keep working.

- Message format: [CAN_PROTOCOL.md](Firmware/CAN_PROTOCOL.md)
- Wiring block diagram: [score board electrical.drawio](score%20board%20electrical.drawio)

## Enclosure

The model is about 430 x 430 x 390 mm, not counting the four posts on top. It has a top level with the "Rogers Place" signs, a middle level, four sloped side panels and a base. M3 screws and heat-set inserts hold it together.

![Render of the enclosure with one side panel removed](README%20Images/enclosure-open-render.jpg)

*Render from the CAD assembly with one side panel removed. The CAD file includes only one of the four display boards.*

![Exploded render of the enclosure](README%20Images/enclosure-exploded-render.jpg)

*Exploded render from the same file. Colours were chosen to tell the parts apart and don't match the real build.*

The STEP files are in [3D Models](3D%20Models/), and the printed artwork for the banner and side panels is in [Decal Photos](Decal%20Photos/).

## Circuit boards

### Controller board

![Render of the controller board, top side](README%20Images/controller-pcba-top-render.jpg)

![Render of the controller board, bottom side](README%20Images/controller-pcba-bottom-render.jpg)

| Function | Part |
| --- | --- |
| Processor and Wi-Fi | ESP32-C5HR8 with 32 Mbit of external flash, and a U.FL connector for a 2.4/5 GHz antenna |
| LEDs | 32 addressable RGB LEDs: 16 on the top face, 16 on the bottom |
| Display connectors | Four 5-pin JST PH connectors with CAN and 9 V. Each has its own power switch and resettable fuse |
| CAN transceiver | ATA6561 |
| Power | 12 V input with a fuse and filter, regulated to 9 V, 5 V, 3.3 V and a separate 3.3 V analog supply |
| USB-C | Firmware updates, Wi-Fi setup and diagnostics |

### Display board

![Render of the display board, front](README%20Images/display-pcba-front-render.jpg)

![Render of the display board, back](README%20Images/display-pcba-back-render.jpg)

| Function | Part |
| --- | --- |
| Processor | STM32L452RCT6 |
| Team names | Six 16-segment digits (PSA12-11SURKWA), three per team |
| Scores | Four 7-segment digits (SA18-11SURKWA), two per team |
| Period | One 7-segment digit (SA10-21SURKWA) |
| LED drivers | Nine TLC59116 16-channel drivers on three I2C buses |
| CAN transceiver | ATA6561 |
| Power | 9 V from the controller, regulated to 5 V and 3.3 V |

Files: [Altium project](PCBA/Score_Board_Display/), [schematic PDF](Firmware/Display/HW_Docs/Score_Board_Display.pdf), [hardware description and pin map](Firmware/Display/HW_Docs/STM32L452_Scoreboard_Hardware_Description.md)

## Setting up Wi-Fi

1. Connect a computer to the controller's USB-C port.
2. Open a serial terminal at 115200 baud.
3. Enter your network details. Put the name in quotes if it contains spaces.

   ```text
   wifi set "Network Name" password
   ```

The details are saved once the board has connected, so this is only needed again if the network changes.

Other useful commands:

| Command | What it does |
| --- | --- |
| `help` | Lists every command |
| `status` | Shows the state of Wi-Fi, game tracking and the displays |
| `delay 32.5` | Holds updates back by 32.5 s, to match a TV or stream that runs behind. `delay off` turns it off |
| `display` | Shows which display boards are responding |
| `display expect 1234` | Sets which connectors should have a board |
| `errors` | Lists active errors and what each code means |
| `error test 201` | Shows an error code for 30 s as a test |
| `wifi clear` | Erases the saved Wi-Fi details |

## Building and flashing

Both firmwares use [PlatformIO](https://platformio.org/).

**Controller**, over USB-C. Close any serial terminal first.

```text
cd Firmware/Controller
pio run -e controller -t upload
```

Don't erase the flash unless you want to enter the Wi-Fi details again.

**Display boards**, one at a time with an ST-Link on the SWD header.

```text
cd Firmware/Display
pio run -e scoreboard_display -t upload
```

The message format is shared through `Firmware/common/scoreboard_proto.h`. If you change it, reflash the controller and all four display boards.

The main settings are in [Controller/src/config.h](Firmware/Controller/src/config.h), including the team (`DEFAULT_TEAM`), how often scores are checked and how long each screen lasts.

## Error codes

| Codes | Problem | Shown on |
| --- | --- | --- |
| 101 to 112 | Wi-Fi or time | Displays and USB. 103 to 105 are USB only |
| 201 to 207 | NHL data | Displays and USB |
| 301 to 304 | Display board on S1 to S4 not responding | USB only |
| 310 | No display boards responding | USB only |
| 320, 321 | Controller CAN fault | USB only |
| 330, 331 | Display board can't hear the controller | That display board |
| 340 | LED driver on a display board not answering | USB only |

[CAN_PROTOCOL.md](Firmware/CAN_PROTOCOL.md#error-codes) describes each code.

## Known hardware issues

**These issues are not fixed in the current files.** The 3D models, schematics, PCB layouts and BOMs in this folder still contain them, so correct them before making new parts or boards.

### Enclosure

- **Heat-set inserts:** when the enclosure is printed in 9600 Resin, the heat-set inserts fail and can crack the part.

### Controller board

- **CAN transceiver supply:** the ATA6561's VCC pin is connected to 9 V, which is above its 5.5 V maximum. It should be supplied from 5 V.
- **External flash pinout:** the connections between the ESP32-C5 and its external flash are wrong. The flash chip select goes to `SPICS1`, and `SPICS0` is left unconnected.
- **Display power switches:** the circuit that switches 9 V to each display connector has an error. The P-channel MOSFET (`Q2`) is drawn with its drain and source swapped, so its body diode passes power even when the switch is off.
- **Flash speed:** running the flash memory at 80 MHz gave corrupted reads, so the firmware runs it at 40 MHz.

### Display boards

- **Period digit:** BOM error. The BOM lists the common-cathode SC10-21SURKWA, but the board needs the common-anode version, SA10-21SURKWA.
- **USB:** the two USB data lines are swapped in the schematic, so the port doesn't work without rework. Program the board with an ST-Link instead.

---

*A personal project, not affiliated with the NHL, the Edmonton Oilers or Rogers Place.*
