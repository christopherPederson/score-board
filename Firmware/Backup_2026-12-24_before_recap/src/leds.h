/*
 * Top/bottom RGB strips and the two indicator LEDs.
 *
 * A pending error flash (errorTakeFlashRequest) always wins: 5 blue flashes,
 * then the requested mode resumes (callers request LED_OFF while an error is
 * active, so the strips stay dark).
 */
#pragma once

#include <Arduino.h>

enum class LedMode {
    OFF,
    SOLID_BLUE,   /* PROVISION: waiting for credentials */
    BLUE_RING,    /* connecting / first time sync */
    READY,        /* bottom red, top white (full brightness) */
    GOAL_RING,    /* orange ring after a fresh goal */
};

void ledsInit(void);
void ledsService(LedMode mode, bool wifiConnected);
bool ledsFlashing(void);
