# Controller <-> Display CAN protocol (v2)

This is the wire contract between the controller (`Controller/src/display_link.cpp`, ESP32-C5,
bus master) and the display boards (`Display/src/main.c`, STM32L452, up to 4 on one shared bus).
The constants live in `common/scoreboard_proto.h`, which both firmwares include. If you change
anything, change that header and reflash **both** boards.

Classic CAN 2.0B, 11-bit IDs, 500 kbit/s. Controller frames use the lowest IDs, so they always win
arbitration over display replies. The display boards hold the font tables; the controller sends
text, numbers and an error code, not segment masks.

## Frames

| ID | Direction | DLC | Bytes |
| --- | --- | --- | --- |
| `0x110` SNAP_BEGIN | ctrl -> all | 8 | [0] session, [1..2] seq (LE), [3..6] game id (LE), [7] flags |
| `0x111` SNAP_BODY | ctrl -> all | 8 | [0..2] home name, [3..5] away name (ASCII), [6] home score, [7] away score |
| `0x112` SNAP_COMMIT | ctrl -> all | 8 | [0] session, [1..2] seq, [3] period char, [4..5] error code (LE), [6] ACK mask, [7] CRC-8 |
| `0x120` PROBE | ctrl -> all | 1 | [0] session |
| `0x121` ASSIGN | ctrl -> all | 6 | [0..3] board uid (LE), [4] node 1-4, [5] session |
| `0x180 + node` | display -> ctrl | 8 | ACK or HELLO, see below |
| `0x1C0 \| (uid & 0x3F)` ANNOUNCE | display -> ctrl | 8 | [0..3] uid, [4..5] LED-driver fault mask, [6] fw version, [7] 0 |

Node frame, byte 0 = type:

- `1` ACK: [1] session, [2..3] seq, [4] result (0 applied, 1 duplicate, 2 rejected), [5..6] LED-driver fault mask, [7] fw version
- `2` HELLO: [1..4] uid, [5..6] LED-driver fault mask, [7] fw version

Field values:

- Names: ASCII `A-Z`, `0-9`, `-`, space = dark digit.
- Scores: 0-99, `0xFF` = dark.
- Period: `'1'-'9'`, `'o'` overtime, `'S'` shootout, `'F'` final, `' '` dark.
- Error code: 0 = none. Otherwise the board shows `ERR` on the home name digits and the 3-digit code
  on the away name digits, with scores and period dark.
- Flags: bit 0 = stale data. The board dims to about 19 %.
- CRC-8 (polynomial 0x07, initial value 0) covers BEGIN[0..7] + BODY[0..7] + COMMIT[0..6].

## Addressing

Node 1-4 = controller connector S1-S4. The controller powers its connectors one at a time at boot.
Each display board announces its unique ID (FNV-1a hash of the STM32 96-bit UID) about every 300 ms
until an ASSIGN for that UID gives it a node number, and then replies with a HELLO. A board keeps its
node only for that session: a PROBE or COMMIT with a different session makes it announce again.
PROBE makes every assigned board answer with a HELLO; the controller sends one every 10 s while any
board is missing.

## Snapshot transaction

The controller sends BEGIN, BODY, COMMIT. A board applies the snapshot only if all three frames
arrived in order with matching session and sequence and the CRC matches. If its node bit is set in
the ACK mask, it replies with an ACK. A repeated (session, seq) is re-ACKed as a duplicate without
redrawing. The controller keeps one transaction in flight plus the newest pending snapshot, and waits
250 ms for ACKs. It retransmits to the boards that have not answered, up to 3 sends in total, then
marks them unavailable (error 301-304, or 310 if none answer). With nothing new to send, it resends
the current snapshot every 5 s as a heartbeat.

A display board that gets no valid snapshot or heartbeat for 15 s shows an error on its own:

- `ERR 331`: its CAN controller cannot sync. The RX line never goes recessive (bus held dominant, or
  a transceiver fault).
- `ERR 330`: the bus is fine, but no controller data arrives.

## Error codes

Wi-Fi, time and NHL codes (1xx, 2xx) are sent to the boards. Display and CAN codes (301-321, 340) are
reported over USB only, so one missing board does not blank the others. While the board is dark between
games nothing is sent unless a game is due.

| Code | Meaning |
| --- | --- |
| 101 / 102 | Wi-Fi connect failed / connection lost |
| 103 / 104 / 105 | notices: credentials not saved / erase failed / NVS unreadable |
| 111 / 112 | NTP sync failed / 24 h time holdover expired |
| 201-207 | NHL API: no response, 5xx, 429, rejected, bad data, unknown status, wrong game |
| 301-304 | display on connector S1-S4 not responding |
| 310 | no display boards responding |
| 320 / 321 | controller CAN bus-off / CAN controller fault |
| 330 / 331 | shown by a display itself, see above |
| 340 | notice: a display's LED driver is not answering on I2C |
