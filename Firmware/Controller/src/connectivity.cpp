#include "connectivity.h"

#include <WiFi.h>
#include <Preferences.h>
#include <atomic>
#include "esp_sntp.h"
#include "config.h"
#include "errors.h"

static Preferences wifiPrefs;
static bool nvsOk = false;

static ConnState state = ConnState::BOOT;
static uint32_t stateEnteredMs = 0;
static uint32_t retryAtMs = 0;
static uint8_t wifiFailures = 0; /* consecutive failed/lost connections */
static uint8_t timeFailures = 0;
static uint8_t ntpRotation = 0;

static String ramSsid;
static String ramPass;
static bool credsDirty = false; /* RAM credentials not yet committed to NVS */
static bool userConnect = false; /* "wifi set" was typed and has not reached ONLINE yet */

static volatile bool timeEverSynced = false;
static volatile uint32_t lastSyncMs = 0;
static std::atomic<bool> ready{false};

/* configTime() keeps these pointers, so they must be static. */
static const char *const NTP_SERVERS[3] = {"pool.ntp.org", "time.google.com", "time.cloudflare.com"};

static void onTimeSync(struct timeval *)
{
    lastSyncMs = millis();
    timeEverSynced = true;
}

/* Five fast attempts (2/4/8/16 s + jitter between them), then one every 300 s. */
static uint32_t retryDelayMs(uint8_t failures)
{
    uint32_t d = (failures < RETRY_FAST_ATTEMPTS) ? (2000UL << (failures - 1)) : RETRY_SLOW_PROBE_MS;
    return d + esp_random() % RETRY_JITTER_MS;
}

static bool holdoverValid(void)
{
    return timeEverSynced && (millis() - lastSyncMs) < TIME_HOLDOVER_MS;
}

static bool linkUp(void)
{
    return WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0);
}

static void setState(ConnState s)
{
    state = s;
    stateEnteredMs = millis();
    ready = (s == ConnState::ONLINE);
}

static const char *wifiStatusName(void)
{
    switch (WiFi.status()) {
    case WL_CONNECTED:       return "connected";
    case WL_NO_SSID_AVAIL:   return "network not found";
    case WL_CONNECT_FAILED:  return "authentication failed";
    case WL_CONNECTION_LOST: return "connection lost";
    case WL_DISCONNECTED:    return "no response";
    case WL_IDLE_STATUS:     return "idle";
    case WL_STOPPED:         return "stopped";
    default:                 return "off";
    }
}

static void startWifiAttempt(void)
{
    /* WiFi.begin() is refused while an attempt is already running, so stop first. */
    WiFi.disconnect(true);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false); /* retries are paced by this state machine */
    WiFi.begin(ramSsid.c_str(), ramPass.c_str());
    usbLog("Wi-Fi: connecting to \"%s\" (attempt %u)", ramSsid.c_str(), (unsigned)wifiFailures + 1);
    setState(ConnState::WIFI_CONNECT);
}

static void startTimeSync(void)
{
    uint8_t r = ntpRotation % 3;
    configTime(0, 0, NTP_SERVERS[r], NTP_SERVERS[(r + 1) % 3], NTP_SERVERS[(r + 2) % 3]);
    usbLog("Time: syncing with %s", NTP_SERVERS[r]);
    setState(ConnState::TIME_SYNC);
}

static void enterOnline(void)
{
    timeFailures = 0;
    userConnect = false;
    errorClear(ERR_SLOT_TIME);
    setState(ConnState::ONLINE);
    time_t t = time(nullptr);
    struct tm tmv;
    gmtime_r(&t, &tmv);
    usbLog("Online: ip %s, UTC %04d-%02d-%02d %02d:%02d:%02d", WiFi.localIP().toString().c_str(),
           tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

static void onConnected(void)
{
    wifiFailures = 0;
    errorClear(ERR_SLOT_WIFI);
    usbLog("Wi-Fi: connected to \"%s\", ip %s, rssi %d dBm", ramSsid.c_str(), WiFi.localIP().toString().c_str(),
           WiFi.RSSI());

    if (credsDirty) {
        bool ok = nvsOk && wifiPrefs.putString("ssid", ramSsid) == ramSsid.length() &&
                  wifiPrefs.putString("pass", ramPass) == ramPass.length();
        if (ok) {
            credsDirty = false;
            usbLog("Wi-Fi: credentials saved");
        } else {
            errorNotice(ErrCode::CRED_SAVE_FAILED, "CONNECTED_NOT_SAVED, using the credentials in RAM until reboot");
        }
    }

    /* Sync OK / valid holdover remains -> ONLINE straight away; SNTP keeps
     * refreshing in the background either way. */
    if (holdoverValid()) {
        uint8_t r = ntpRotation % 3;
        configTime(0, 0, NTP_SERVERS[r], NTP_SERVERS[(r + 1) % 3], NTP_SERVERS[(r + 2) % 3]);
        enterOnline();
    } else {
        startTimeSync();
    }
}

static void connectFailed(void)
{
    wifiFailures = (wifiFailures < 255) ? wifiFailures + 1 : 255;
    uint32_t d = retryDelayMs(wifiFailures);
    retryAtMs = millis() + d;
    errorRaise(ERR_SLOT_WIFI, ErrCode::WIFI_CONNECT_FAILED, "\"%s\" %s (attempt %u), retry in %lu s", ramSsid.c_str(),
               wifiStatusName(), (unsigned)wifiFailures, (unsigned long)(d / 1000));
    WiFi.disconnect(true);
    setState(ConnState::CONNECT_BACKOFF);
}

static void linkLost(void)
{
    wifiFailures = 1;
    uint32_t d = retryDelayMs(wifiFailures);
    retryAtMs = millis() + d;
    errorRaise(ERR_SLOT_WIFI, ErrCode::WIFI_LOST, "%s, reconnecting in %lu s", wifiStatusName(), (unsigned long)(d / 1000));
    WiFi.disconnect(true);
    setState(ConnState::CONNECT_BACKOFF);
}

static void timeFailed(uint16_t code)
{
    timeFailures = (timeFailures < 255) ? timeFailures + 1 : 255;
    uint32_t d = retryDelayMs(timeFailures);
    retryAtMs = millis() + d;
    ntpRotation++; /* next attempt leads with an alternate server */
    errorRaise(ERR_SLOT_TIME, code, "tracking paused, retry in %lu s", (unsigned long)(d / 1000));
    setState(ConnState::TIME_BACKOFF);
}

/* ===================================================================== */

void connBegin(void)
{
    setState(ConnState::BOOT);
    sntp_set_time_sync_notification_cb(onTimeSync);

    nvsOk = wifiPrefs.begin("wifi", false);
    if (nvsOk) {
        ramSsid = wifiPrefs.getString("ssid", "");
        ramPass = wifiPrefs.getString("pass", "");
    } else {
        errorNotice(ErrCode::NVS_UNAVAILABLE, "cannot open stored Wi-Fi credentials");
    }

    if (ramSsid.length() > 0) {
        usbLog("Stored Wi-Fi credentials found.");
        startWifiAttempt();
    } else {
        usbLog("No Wi-Fi credentials stored. Use: wifi set <ssid> <password>");
        setState(ConnState::PROVISION);
    }
}

void connService(void)
{
    uint32_t now = millis();

    switch (state) {
    case ConnState::BOOT:
    case ConnState::PROVISION:
        break;

    case ConnState::WIFI_CONNECT: {
        wl_status_t s = WiFi.status();
        uint32_t t = now - stateEnteredMs;
        if (linkUp())
            onConnected();
        else if (t >= WIFI_CONNECT_DEADLINE_MS || (t > 3000 && (s == WL_NO_SSID_AVAIL || s == WL_CONNECT_FAILED)))
            connectFailed();
        break;
    }

    case ConnState::CONNECT_BACKOFF:
        if ((int32_t)(now - retryAtMs) >= 0)
            startWifiAttempt();
        break;

    case ConnState::TIME_SYNC:
        if (!linkUp())
            linkLost();
        else if (timeEverSynced && (int32_t)(lastSyncMs - stateEnteredMs) >= 0)
            enterOnline();
        else if (now - stateEnteredMs >= TIME_SYNC_DEADLINE_MS)
            timeFailed(ErrCode::NTP_FAILED);
        break;

    case ConnState::TIME_BACKOFF:
        if (!linkUp())
            linkLost();
        else if (timeEverSynced && (int32_t)(lastSyncMs - stateEnteredMs) >= 0)
            enterOnline(); /* the background SNTP client got there first */
        else if ((int32_t)(now - retryAtMs) >= 0)
            startTimeSync();
        break;

    case ConnState::ONLINE:
        if (!linkUp())
            linkLost();
        else if (!holdoverValid())
            timeFailed(ErrCode::TIME_HOLDOVER_EXPIRED);
        break;
    }
}

void connSetWifi(const String &ssid, const String &pass)
{
    ramSsid = ssid;
    ramPass = pass;
    credsDirty = true;
    userConnect = true;
    wifiFailures = 0;
    startWifiAttempt();
}

bool connClearWifi(void)
{
    if (!nvsOk || !wifiPrefs.clear()) {
        errorNotice(ErrCode::CRED_ERASE_FAILED, "credentials are still stored, staying in %s", connStateName());
        return false;
    }
    ramSsid = "";
    ramPass = "";
    credsDirty = false;
    userConnect = false;
    wifiFailures = 0;
    WiFi.disconnect(true);
    errorClear(ERR_SLOT_WIFI);
    errorClear(ERR_SLOT_TIME);
    setState(ConnState::PROVISION);
    return true;
}

ConnState connState(void)
{
    return state;
}

const char *connStateName(void)
{
    switch (state) {
    case ConnState::BOOT:            return "BOOT";
    case ConnState::PROVISION:       return "PROVISION";
    case ConnState::WIFI_CONNECT:    return "WIFI_CONNECT";
    case ConnState::CONNECT_BACKOFF: return "CONNECT_BACKOFF";
    case ConnState::TIME_SYNC:       return "TIME_SYNC";
    case ConnState::TIME_BACKOFF:    return "TIME_BACKOFF";
    case ConnState::ONLINE:          return "ONLINE";
    }
    return "?";
}

bool connReady(void)
{
    return ready;
}

bool connUserConnecting(void)
{
    return userConnect;
}

bool connWifiUp(void)
{
    return linkUp();
}

String connSsid(void)
{
    return ramSsid;
}

bool connCredsSaved(void)
{
    return ramSsid.length() > 0 && !credsDirty;
}

uint32_t connRetryInMs(void)
{
    if (state != ConnState::CONNECT_BACKOFF && state != ConnState::TIME_BACKOFF)
        return 0;
    int32_t left = (int32_t)(retryAtMs - millis());
    return left > 0 ? (uint32_t)left : 0;
}

bool connTimeValid(void)
{
    return holdoverValid();
}

uint32_t connTimeSinceSyncMs(void)
{
    return timeEverSynced ? millis() - lastSyncMs : UINT32_MAX;
}
