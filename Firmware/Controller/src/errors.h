/*
 * Error registry.
 *
 * Every error state in the state diagrams (CONNECT_BACKOFF, TIME_BACKOFF,
 * API_BACKOFF, DISPLAY_DEGRADED, DISPLAY_BUS_RECOVERY) raises a 3-digit code
 * here. Raising an error:
 *   1. prints "[ERROR nnn] ..." over USB,
 *   2. flashes both LED strips blue 5 times, then leaves them off while the
 *      error is active,
 *   3. shows "ERR" on the home name digits and the code on the away name
 *      digits of every display board, until the error is cleared.
 * Display/CAN errors (ERR_SLOT_DISPLAY) only do 1: a missing board must not
 * take down the LEDs or the boards that still work.
 * While the board is dark between games, 2 and 3 are suppressed (main.cpp).
 * Notices are USB-only reports for problems that are not error states.
 *
 * Safe to call from any task.
 */
#pragma once

#include <Arduino.h>

/* One active code per slot. When several are active the displays show the
 * first one in this order. */
enum ErrorSlot : uint8_t {
    ERR_SLOT_TEST,     /* "error test" CLI command */
    ERR_SLOT_WIFI,
    ERR_SLOT_TIME,
    ERR_SLOT_API,
    ERR_SLOT_DISPLAY,
    ERR_SLOT_COUNT
};

namespace ErrCode {
enum : uint16_t {
    /* 1xx connectivity and time */
    WIFI_CONNECT_FAILED = 101,
    WIFI_LOST = 102,
    CRED_SAVE_FAILED = 103,     /* notice: CONNECTED_NOT_SAVED */
    CRED_ERASE_FAILED = 104,    /* notice */
    NVS_UNAVAILABLE = 105,      /* notice */
    NTP_FAILED = 111,
    TIME_HOLDOVER_EXPIRED = 112,
    /* 2xx NHL API */
    NHL_NO_RESPONSE = 201,
    NHL_SERVER_ERROR = 202,
    NHL_RATE_LIMITED = 203,
    NHL_REQUEST_REJECTED = 204,
    NHL_BAD_DATA = 205,
    NHL_UNKNOWN_STATUS = 206,
    NHL_WRONG_GAME = 207,
    /* 3xx displays and CAN */
    DISPLAY_MISSING_BASE = 300, /* 301..304 = display on connector S1..S4 not responding */
    DISPLAY_NONE = 310,         /* no display board responding at all */
    CAN_BUS_OFF = 320,
    CAN_FAULT = 321,
    DISPLAY_NO_CONTROLLER = 330,/* raised by a display board itself */
    DISPLAY_BUS_STUCK = 331,    /* raised by a display board itself */
    DISPLAY_DRIVER_FAULT = 340, /* notice */
};
}

void errorsInit(void);

/* Enter an error state: USB message + LED flash + code on the displays. */
void errorRaise(ErrorSlot slot, uint16_t code, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* Leave the error state for this slot (prints a recovery line if it was active). */
void errorClear(ErrorSlot slot);

/* USB-only report. */
void errorNotice(uint16_t code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

uint16_t errorActive(ErrorSlot slot);
uint16_t errorDisplayed(void);  /* code for the displays and LEDs, 0 = none (never a display/CAN error) */
uint16_t errorFirst(void);      /* first active code in any slot, for USB status */
bool errorTakeFlashRequest(void);
const char *errorName(uint16_t code);
void errorPrintTable(void);

/* Thread-safe line output over USB. */
void usbLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
