/*
 * 03 / CAN display delivery (ESP32_NHL_State_Diagram.drawio, page 3).
 *
 * Starts at boot and keeps running through network outages. Never blocks: a
 * missing or silent display board only degrades delivery, it never holds up
 * NHL polling, USB or LEDs. Wire format: ../../CAN_PROTOCOL.md.
 */
#pragma once

#include <Arduino.h>

/* What every display board should currently show. */
struct DisplayContent {
    uint32_t gameId;
    char home[3];
    char away[3];
    uint8_t homeScore;  /* SB_SCORE_BLANK = dark */
    uint8_t awayScore;
    char period;        /* ' ' = dark */
    uint16_t error;     /* != 0: boards show "ERR" + this code on the name digits */
    uint8_t flags;      /* SB_FLAG_* */
    bool active;        /* content of an active game; controller-only, not sent */
};

void displayBegin(void);
void displayService(const DisplayContent &content);
const char *displayStateName(void);
void displayPrintStatus(void);
void displayStatusLine(char *buf, size_t len);

/* Connectors (bit 0 = S1) that must have a board; a missing one is error 30x. */
bool displaySetExpected(uint8_t mask);
uint8_t displayExpected(void);

/* Bench debugging (CLI) */
void displayCanProbe(void);           /* read the CAN pins with the TWAI stopped */
void displayCanSwap(bool on);         /* swap TX/RX pins (saved in NVS) */
void displayPower(uint8_t slot, bool on);
