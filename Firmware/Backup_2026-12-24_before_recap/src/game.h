/*
 * 02 / Game tracking and API recovery (ESP32_NHL_State_Diagram.drawio, page 2).
 *
 * Runs in its own FreeRTOS task so that the blocking HTTPS requests never
 * stall USB, LEDs or CAN. Only one NHL request is in flight at a time. Every
 * accepted sample is published as a GameView; the Arduino loop turns it into
 * a display snapshot.
 */
#pragma once

#include <Arduino.h>

struct GameView {
    bool valid;              /* false until there is something to show */
    uint32_t gameId;
    char home[4];            /* 3 chars + NUL, ' ' = dark digit */
    char away[4];
    uint8_t homeScore;       /* SB_SCORE_BLANK = dark */
    uint8_t awayScore;
    char period;             /* ' ', '1'..'9', 'o' (OT), 'S' (shootout), 'F' (final) */
    bool live;               /* LIVE/CRIT: marked stale after STALE_AFTER_MS without success */
    uint32_t lastSuccessMs;
    char status[8];          /* FUT PRE LIVE CRIT OVER FINAL OFF PPD CNCL SUSP NEXT NOGAME */
};

void gameBegin(void);
bool gameGetView(GameView &out);
uint32_t gameGoalCount(void);      /* increments on every fresh in-game goal */
const char *gameStateName(void);
void gameStatusLine(char *buf, size_t len);

String gameTeam(void);                  /* DEFAULT_TEAM, fixed at build time */
