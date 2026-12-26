/*
 * Fixed output delay for the game content, e.g. to line the board up with a
 * TV or stream that runs behind live. Every change to names, scores, period
 * and the goal animation is held back by the same delay; error codes bypass
 * it so faults show immediately. The delay is saved in NVS.
 */
#pragma once

#include <Arduino.h>
#include "display_link.h"

void delayBegin(void);

/* Feed the live content and goal count every loop; returns them as they were
 * delay ms ago (content.error is ignored on input and left 0 on output). */
void delayApply(const DisplayContent &live, uint32_t liveGoals, DisplayContent &out, uint32_t &outGoals);

uint32_t delayGetMs(void);
bool delaySetMs(uint32_t ms); /* false if the NVS write failed (the delay still applies) */

static constexpr uint32_t DISPLAY_DELAY_MAX_MS = 3600UL * 1000UL;
