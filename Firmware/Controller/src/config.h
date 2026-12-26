/*
 * Controller pin map and timing defaults.
 *
 * Timings follow ESP32_NHL_State_Diagram.drawio (the "proposed defaults" in
 * that diagram); change them here.
 */
#pragma once

#include <Arduino.h>
#include "driver/gpio.h"

/* ===================================================================== */
/* Pin map (Controller/HW_Docs/Score_Board_Controller.pdf)               */
/* ===================================================================== */
static constexpr gpio_num_t PIN_CAN_TX = GPIO_NUM_9;
static constexpr gpio_num_t PIN_CAN_RX = GPIO_NUM_10;
static constexpr uint8_t PIN_PWR_CTRL[4] = {8, 7, 6, 25}; /* connector S1..S4 = display node 1..4 */
static constexpr uint8_t PIN_LED_BOTTOM = 23;             /* LED_CTRL1, 16x addressable RGB */
static constexpr uint8_t PIN_LED_TOP = 24;                /* LED_CTRL2, 16x addressable RGB */
static constexpr uint16_t LEDS_PER_STRIP = 16;
static constexpr uint8_t PIN_LED_MCU = 26;                /* "MCU" indicator, active high */
static constexpr uint8_t PIN_LED_WIFI = 27;               /* "WIFI" indicator, active high */

/* ===================================================================== */
/* 01 / Connectivity and time                                            */
/* ===================================================================== */
static constexpr uint32_t WIFI_CONNECT_DEADLINE_MS = 20000;
static constexpr uint32_t TIME_SYNC_DEADLINE_MS = 15000;
static constexpr uint8_t RETRY_FAST_ATTEMPTS = 5;         /* delays 2/4/8/16 s + jitter between them */
static constexpr uint32_t RETRY_SLOW_PROBE_MS = 300000;   /* then one attempt every 300 s */
static constexpr uint32_t RETRY_JITTER_MS = 1000;
static constexpr uint32_t TIME_HOLDOVER_MS = 24UL * 3600UL * 1000UL;

/* ===================================================================== */
/* 02 / Game tracking                                                    */
/* ===================================================================== */
static constexpr const char *NHL_API_HOST = "https://api-web.nhle.com";
static constexpr const char *DEFAULT_TEAM = "EDM";         /* Edmonton Oilers: the only team tracked */
static constexpr uint32_t HTTP_TIMEOUT_MS = 8000;         /* connect, and longest pause while reading */
static constexpr uint32_t HTTP_BODY_DEADLINE_MS = 45000;  /* whole reply */
static constexpr uint32_t SCHEDULE_REFRESH_MS = 30UL * 60UL * 1000UL;
static constexpr int32_t PREGAME_THRESHOLD_S = 60 * 60;   /* start tracking a game 60 min before */
static constexpr uint32_t POLL_PREGAME_MS = 60000;
static constexpr uint32_t POLL_LIVE_MS = 5000;
static constexpr uint32_t POLL_BREAK_MS = 15000;          /* intermission */
static constexpr uint32_t FINAL_HOLD_MS = 30UL * 60UL * 1000UL;
static constexpr uint32_t FINAL_CHECK_MS = 30000;
static constexpr int32_t RECENT_FINAL_S = 6 * 3600;       /* tracked game that ended while offline: still shown if it started <= 6 h ago */
static constexpr uint32_t STALE_AFTER_MS = 30000;
static constexpr uint32_t API_BACKOFF_MAX_MS = 60000;
static constexpr uint32_t API_SLOW_PROBE_MS = 300000;
static constexpr uint8_t API_SCHEMA_ERRORS_BEFORE_SLOW = 3;
static constexpr uint8_t API_TRANSIENT_ERRORS_BEFORE_SHOW = 3; /* consecutive timeouts/5xx before error 201/202 shows */
static constexpr uint32_t API_DEFAULT_RETRY_AFTER_MS = 60000;
static constexpr uint32_t GOAL_ANIMATION_MS = 6000;
static constexpr uint8_t RECAP_GAMES = 10;                /* recent results shown once after power-up */
static constexpr uint32_t RECAP_SHOW_MS = 30000;          /* each result */

/* ===================================================================== */
/* 03 / Display delivery                                                 */
/* ===================================================================== */
static constexpr uint32_t DISPLAY_SLOT_WINDOW_MS = 500;   /* per-connector power-up/announce window */
static constexpr uint32_t DISPLAY_READY_DEADLINE_MS = 2000;
static constexpr uint32_t DISPLAY_ACK_DEADLINE_MS = 250;
static constexpr uint8_t DISPLAY_MAX_SENDS = 3;
static constexpr uint32_t DISPLAY_REPROBE_MS = 10000;
static constexpr uint32_t DISPLAY_BUS_RETRY_MS = 10000;

/* ===================================================================== */
/* LEDs                                                                  */
/* ===================================================================== */
static constexpr uint8_t ERROR_FLASH_COUNT = 5;
static constexpr uint32_t ERROR_FLASH_ON_MS = 250;
static constexpr uint32_t ERROR_FLASH_OFF_MS = 250;
static constexpr uint32_t STATUS_PERIOD_MS = 10000;       /* status line over USB */
