#include "errors.h"

#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static portMUX_TYPE errMux = portMUX_INITIALIZER_UNLOCKED;
static uint16_t active[ERR_SLOT_COUNT];
static volatile bool flashRequested = false;
static SemaphoreHandle_t usbMutex;

struct CodeName {
    uint16_t code;
    const char *name;
};

static const CodeName CODE_NAMES[] = {
    {ErrCode::WIFI_CONNECT_FAILED, "Wi-Fi connection failed"},
    {ErrCode::WIFI_LOST, "Wi-Fi connection lost"},
    {ErrCode::CRED_SAVE_FAILED, "Wi-Fi credentials could not be saved (connected, not saved)"},
    {ErrCode::CRED_ERASE_FAILED, "Wi-Fi credentials could not be erased"},
    {ErrCode::NVS_UNAVAILABLE, "settings storage (NVS) unreadable"},
    {ErrCode::NTP_FAILED, "NTP time sync failed"},
    {ErrCode::TIME_HOLDOVER_EXPIRED, "time holdover expired (no NTP sync for 24 h)"},
    {ErrCode::NHL_NO_RESPONSE, "NHL API not reachable / timed out"},
    {ErrCode::NHL_SERVER_ERROR, "NHL API server error (5xx)"},
    {ErrCode::NHL_RATE_LIMITED, "NHL API rate limit (429)"},
    {ErrCode::NHL_REQUEST_REJECTED, "NHL API rejected the request"},
    {ErrCode::NHL_BAD_DATA, "NHL API returned invalid data"},
    {ErrCode::NHL_UNKNOWN_STATUS, "NHL API returned an unknown game status"},
    {ErrCode::NHL_WRONG_GAME, "NHL API returned a different game"},
    {301, "display on connector S1 not responding"},
    {302, "display on connector S2 not responding"},
    {303, "display on connector S3 not responding"},
    {304, "display on connector S4 not responding"},
    {ErrCode::DISPLAY_NONE, "no display boards responding"},
    {ErrCode::CAN_BUS_OFF, "CAN bus-off"},
    {ErrCode::CAN_FAULT, "CAN controller fault"},
    {ErrCode::DISPLAY_NO_CONTROLLER, "display: no data from controller for 15 s (shown by the display itself)"},
    {ErrCode::DISPLAY_BUS_STUCK, "display: cannot sync to CAN, bus held dominant (shown by the display itself)"},
    {ErrCode::DISPLAY_DRIVER_FAULT, "display: LED driver not responding on I2C"},
};

static const char *const SLOT_NAMES[ERR_SLOT_COUNT] = {"test", "wifi", "time", "nhl-api", "display"};

void errorsInit(void)
{
    usbMutex = xSemaphoreCreateMutex();
}

static void usbWrite(const char *s, size_t n)
{
    if (usbMutex)
        xSemaphoreTake(usbMutex, portMAX_DELAY);
    Serial.write((const uint8_t *)s, n);
    if (usbMutex)
        xSemaphoreGive(usbMutex);
}

static void vlog(const char *prefix, const char *fmt, va_list ap)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "\r%s", prefix); /* \r: write over a "> " prompt */
    if (n < 0)
        return;
    int m = vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    if (m < 0)
        return;
    size_t len = strnlen(buf, sizeof(buf) - 3);
    buf[len++] = '\r';
    buf[len++] = '\n';
    usbWrite(buf, len);
}

void usbLog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog("", fmt, ap);
    va_end(ap);
}

const char *errorName(uint16_t code)
{
    for (const CodeName &c : CODE_NAMES)
        if (c.code == code)
            return c.name;
    return "error";
}

void errorRaise(ErrorSlot slot, uint16_t code, const char *fmt, ...)
{
    if (slot >= ERR_SLOT_COUNT || code == 0)
        return;
    portENTER_CRITICAL(&errMux);
    active[slot] = code;
    if (slot != ERR_SLOT_DISPLAY)
        flashRequested = true;
    portEXIT_CRITICAL(&errMux);

    char prefix[96];
    snprintf(prefix, sizeof(prefix), "[ERROR %03u] %s: ", (unsigned)code, errorName(code));
    va_list ap;
    va_start(ap, fmt);
    vlog(prefix, fmt, ap);
    va_end(ap);
}

void errorClear(ErrorSlot slot)
{
    if (slot >= ERR_SLOT_COUNT)
        return;
    portENTER_CRITICAL(&errMux);
    uint16_t was = active[slot];
    active[slot] = 0;
    portEXIT_CRITICAL(&errMux);

    if (was)
        usbLog("[CLEARED %03u] %s: recovered", (unsigned)was, errorName(was));
}

void errorNotice(uint16_t code, const char *fmt, ...)
{
    char prefix[96];
    snprintf(prefix, sizeof(prefix), "[NOTICE %03u] %s: ", (unsigned)code, errorName(code));
    va_list ap;
    va_start(ap, fmt);
    vlog(prefix, fmt, ap);
    va_end(ap);
}

uint16_t errorActive(ErrorSlot slot)
{
    if (slot >= ERR_SLOT_COUNT)
        return 0;
    portENTER_CRITICAL(&errMux);
    uint16_t c = active[slot];
    portEXIT_CRITICAL(&errMux);
    return c;
}

uint16_t errorDisplayed(void)
{
    uint16_t c = 0;
    portENTER_CRITICAL(&errMux);
    for (uint8_t i = 0; i < ERR_SLOT_COUNT && c == 0; i++)
        if (i != ERR_SLOT_DISPLAY)
            c = active[i];
    portEXIT_CRITICAL(&errMux);
    return c;
}

uint16_t errorFirst(void)
{
    uint16_t c = errorDisplayed();
    return c ? c : errorActive(ERR_SLOT_DISPLAY);
}

bool errorTakeFlashRequest(void)
{
    portENTER_CRITICAL(&errMux);
    bool f = flashRequested;
    flashRequested = false;
    portEXIT_CRITICAL(&errMux);
    return f;
}

void errorPrintTable(void)
{
    bool any = false;
    for (uint8_t i = 0; i < ERR_SLOT_COUNT; i++) {
        uint16_t c = errorActive((ErrorSlot)i);
        if (c) {
            usbLog("  active  %-8s %03u  %s", SLOT_NAMES[i], (unsigned)c, errorName(c));
            any = true;
        }
    }
    if (!any)
        usbLog("  no active errors");
    usbLog("Error codes:");
    for (const CodeName &c : CODE_NAMES)
        usbLog("  %03u  %s", (unsigned)c.code, c.name);
}
