/*
 * 01 / Connectivity and time (ESP32_NHL_State_Diagram.drawio, page 1).
 *
 * Runs from the Arduino loop and never blocks. ONLINE publishes "IP + usable
 * UTC" readiness to game tracking through connReady().
 */
#pragma once

#include <Arduino.h>

enum class ConnState { BOOT, PROVISION, WIFI_CONNECT, CONNECT_BACKOFF, TIME_SYNC, TIME_BACKOFF, ONLINE };

void connBegin(void);
void connService(void);

/* SET_WIFI: available in every state. Credentials stay in RAM until an IP is acquired. */
void connSetWifi(const String &ssid, const String &pass);
/* CLEAR_WIFI: goes to PROVISION only if the erase succeeded. */
bool connClearWifi(void);

ConnState connState(void);
const char *connStateName(void);
bool connReady(void);         /* thread-safe */
bool connWifiUp(void);
bool connUserConnecting(void);   /* connecting because of "wifi set", not an automatic reconnect */
String connSsid(void);
bool connCredsSaved(void);
uint32_t connRetryInMs(void); /* time to next attempt in a backoff state */
bool connTimeValid(void);
uint32_t connTimeSinceSyncMs(void);
