/*
 * ESP32-C5 Scoreboard Controller
 *
 * Implements the three state machines in ESP32_NHL_State_Diagram.drawio:
 *   01 Connectivity and time  -> connectivity.cpp (Arduino loop)
 *   02 Game tracking          -> game.cpp         (own FreeRTOS task, HTTPS)
 *   03 CAN display delivery   -> display_link.cpp (Arduino loop)
 * They run independently: a network outage never stops display delivery, and
 * a missing display never stops NHL polling. USB, LEDs and timers never block.
 *
 * With no active game the 10 most recent results are shown once after power-up,
 * 30 s each, then everything is dark until the next game window opens.
 *
 * Error states raise a 3-digit code (errors.h): the LED strips flash blue 5
 * times then go dark, "[ERROR nnn] ..." is printed over USB, and every display
 * shows "ERR" on the home name and the code on the away name until it clears.
 * Display/CAN errors are reported over USB only.
 *
 * USB CLI (115200 8N1 on the native USB port): type "help".
 */

#include <Arduino.h>
#include <WiFi.h>
#include "esp_system.h"
#include "config.h"
#include "errors.h"
#include "leds.h"
#include "connectivity.h"
#include "game.h"
#include "display_link.h"
#include "display_delay.h"
#include "scoreboard_proto.h"

static String rxLine;
static uint32_t lastGoalCount = 0;
static uint32_t shownGoalCount = 0; /* goal count after the display delay */
static uint32_t goalAnimUntilMs = 0;
static uint32_t testErrorUntilMs = 0;

/* What the board as a whole is doing, updated by composeDisplay(). */
enum class Show : uint8_t { STARTING, RECAP, DARK, GAME };
static Show show = Show::STARTING;
static uint8_t recapIndex = 0;
static uint32_t recapShownMs = 0; /* how long the current result has been visible */
static bool recapDone = false;

static const char *resetReason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "PANIC (crash)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "BROWN-OUT";
    case ESP_RST_USB:      return "USB (serial port reset)";
    case ESP_RST_JTAG:     return "JTAG";
    case ESP_RST_EXT:      return "reset pin";
    default:               return "other";
    }
}

/* ===================================================================== */
/* Display snapshot and LED mode                                         */
/* ===================================================================== */
static const char *showName(void)
{
    switch (show) {
    case Show::STARTING: return "STARTING";
    case Show::RECAP:    return "RECAP";
    case Show::DARK:     return "DARK";
    case Show::GAME:     return "GAME";
    }
    return "?";
}

static DisplayContent blankDisplay(void)
{
    DisplayContent c;
    memset(&c, 0, sizeof(c));
    memset(c.home, ' ', 3);
    memset(c.away, ' ', 3);
    c.homeScore = SB_SCORE_BLANK;
    c.awayScore = SB_SCORE_BLANK;
    c.period = ' ';
    return c;
}

/* Dark between games: reconnects and errors stay off the LEDs and displays,
 * unless a game should be showing by now or someone is setting up Wi-Fi. */
static bool quiet(void)
{
    return show == Show::DARK && !gameDue() && connState() != ConnState::PROVISION && !connUserConnecting() &&
           !errorActive(ERR_SLOT_TEST);
}

/* The recap clock only runs while the result is actually on the boards, so an
 * interrupted recap resumes at the same game. */
static bool recapStep(DisplayContent &out)
{
    static uint32_t lastMs = 0;
    uint32_t now = millis();
    uint32_t dt = now - lastMs;
    lastMs = now;

    RecapGame g;
    if (recapDone || !gameRecapCount())
        return false;
    if (connState() == ConnState::ONLINE && !errorDisplayed())
        recapShownMs += dt;
    if (recapShownMs >= RECAP_SHOW_MS) {
        recapShownMs = 0;
        recapIndex++;
    }
    if (!gameGetRecap(recapIndex, g)) {
        recapDone = true;
        usbLog("Recap: finished");
        return false;
    }
    static int logged = -1;
    if (logged != recapIndex) {
        logged = recapIndex;
        recapShownMs = 0;
        usbLog("Recap %u/%u: %s %u @ %s %u", (unsigned)recapIndex + 1, (unsigned)gameRecapCount(), g.away,
               (unsigned)g.awayScore, g.home, (unsigned)g.homeScore);
    }
    out = blankDisplay();
    out.gameId = g.id;
    memcpy(out.home, g.home, 3);
    memcpy(out.away, g.away, 3);
    out.homeScore = g.homeScore;
    out.awayScore = g.awayScore;
    return true;
}

static DisplayContent composeDisplay(void)
{
    DisplayContent c = blankDisplay();
    GameView v;
    bool known = gameGetView(v);
    if (known && v.phase == GamePhase::ACTIVE) {
        c.active = true;
        c.gameId = v.gameId;
        memcpy(c.home, v.home, 3);
        memcpy(c.away, v.away, 3);
        c.homeScore = v.homeScore;
        c.awayScore = v.awayScore;
        c.period = v.period;
        if (v.live && millis() - v.lastSuccessMs > STALE_AFTER_MS)
            c.flags |= SB_FLAG_STALE;
    }

    /* Game content goes through the display delay; an error shows immediately. */
    DisplayContent out;
    delayApply(c, gameGoalCount(), out, shownGoalCount);
    Show was = show;
    if (out.active) {
        show = Show::GAME;
        recapDone = true; /* an active game ends the recap for good */
    } else if (recapStep(out)) {
        show = Show::RECAP;
    } else if (known && v.phase == GamePhase::IDLE) {
        show = Show::DARK;
    } else if (show != Show::DARK) {
        show = Show::STARTING;
    }
    if (show != was)
        usbLog("Show: %s", showName());

    uint16_t err = errorDisplayed();
    if (err && !quiet()) {
        out = blankDisplay();
        out.error = err;
    }
    return out;
}

static LedMode ledMode(void)
{
    uint32_t now = millis();
    uint32_t goals = shownGoalCount;
    if (goals != lastGoalCount) {
        lastGoalCount = goals;
        goalAnimUntilMs = now + GOAL_ANIMATION_MS;
    }

    if (connState() == ConnState::PROVISION)
        return LedMode::SOLID_BLUE;
    if (quiet()) {
        errorTakeFlashRequest(); /* drop it, so it does not fire later */
        return LedMode::OFF;
    }
    if (connState() == ConnState::WIFI_CONNECT)
        return LedMode::BLUE_RING;
    if (errorDisplayed())
        return LedMode::OFF;
    if ((int32_t)(goalAnimUntilMs - now) > 0)
        return LedMode::GOAL_RING;
    /* Red from the moment Wi-Fi is up, also while time and scores load. */
    bool up = connState() == ConnState::TIME_SYNC || connState() == ConnState::ONLINE;
    return up && show != Show::DARK ? LedMode::READY : LedMode::OFF;
}

/* ===================================================================== */
/* USB CLI                                                               */
/* ===================================================================== */
static void printHelp(void)
{
    usbLog("Commands:");
    usbLog("  wifi set <ssid> <password>   connect; saved once an IP is acquired");
    usbLog("                               e.g. wifi set \"My Network\" mypassword");
    usbLog("  wifi show                    print the ssid in use");
    usbLog("  wifi clear                   erase stored credentials");
    usbLog("  team                         show the team tracked (EDM, fixed in firmware)");
    usbLog("  display                      display board status");
    usbLog("  display expect <list>        connectors that must have a board, e.g. display expect 1234");
    usbLog("  delay [seconds|off]          show or set the display delay (e.g. delay 32.5), saved");
    usbLog("  errors                       active errors and the error code table");
    usbLog("  error test <code>            run the error behaviour for a code for 30 s");
    usbLog("  status                       state of everything");
    usbLog("  can probe                    bench debug: read the CAN pins with CAN stopped");
    usbLog("  can swap <on|off>            bench debug: swap CAN TX/RX pins (for crossed wiring)");
    usbLog("  display power <1-4> <on|off> bench debug: switch one display connector");
    usbLog("  help");
}

static void printStatus(void)
{
    char buf[160];
    usbLog("uptime %lus, free heap %u B, last reset: %s", (unsigned long)(millis() / 1000),
           (unsigned)ESP.getFreeHeap(), resetReason());
    usbLog("01 connectivity: %s", connStateName());
    if (connWifiUp())
        usbLog("   wifi: \"%s\" ip %s rssi %d dBm%s", connSsid().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI(),
               connCredsSaved() ? "" : " (credentials not saved)");
    else
        usbLog("   wifi: not connected%s%s", connSsid().length() ? ", ssid " : ", no credentials",
               connSsid().c_str());
    if (connRetryInMs())
        usbLog("   next retry in %lu s", (unsigned long)(connRetryInMs() / 1000));
    if (connTimeValid()) {
        time_t t = time(nullptr);
        struct tm tmv;
        gmtime_r(&t, &tmv);
        usbLog("   UTC %04d-%02d-%02d %02d:%02d:%02d (synced %lu min ago)", tmv.tm_year + 1900, tmv.tm_mon + 1,
               tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (unsigned long)(connTimeSinceSyncMs() / 60000));
    } else {
        usbLog("   UTC not valid");
    }
    gameStatusLine(buf, sizeof(buf));
    usbLog("02 game: %s", buf);
    displayStatusLine(buf, sizeof(buf));
    usbLog("03 display: %s", buf);
    uint32_t dms = delayGetMs();
    if (dms)
        usbLog("   display delay %lu.%lu s", (unsigned long)(dms / 1000), (unsigned long)(dms % 1000 / 100));
    usbLog("showing: %s", showName());
    uint16_t e = errorFirst();
    if (e)
        usbLog("error: %03u %s%s", (unsigned)e, errorName(e), errorDisplayed() && !quiet() ? "" : " (USB only)");
    else
        usbLog("error: none");
}

static void statusTick(void)
{
    static uint32_t lastMs = 0;
    uint32_t now = millis();
    if (now - lastMs < STATUS_PERIOD_MS)
        return;
    lastMs = now;

    uint16_t e = errorFirst();
    char err[8] = "none";
    if (e)
        snprintf(err, sizeof(err), "%03u", (unsigned)e);
    usbLog("[status] up=%lus heap=%uB conn=%s game=%s show=%s display=%s error=%s", (unsigned long)(now / 1000),
           (unsigned)ESP.getFreeHeap(), connStateName(), gameStateName(), showName(), displayStateName(), err);
    Serial.printf("> %s", rxLine.c_str()); /* re-print the prompt and anything half-typed */
}

/* Splits "<ssid> <password>". The ssid may be "double quoted" to contain spaces;
 * the password is the rest of the line (optionally quoted). */
static bool parseWifiArgs(const String &args, String &ssid, String &pass)
{
    int next;

    if (args.length() == 0)
        return false;
    if (args.charAt(0) == '"') {
        int close = args.indexOf('"', 1);
        if (close < 0)
            return false;
        ssid = args.substring(1, close);
        next = close + 1;
    } else {
        int sp = args.indexOf(' ');
        if (sp < 0)
            return false;
        ssid = args.substring(0, sp);
        next = sp;
    }
    pass = args.substring(next);
    pass.trim();
    if (pass.length() >= 2 && pass.charAt(0) == '"' && pass.charAt(pass.length() - 1) == '"')
        pass = pass.substring(1, pass.length() - 1);
    return ssid.length() > 0 && pass.length() > 0;
}

static void splitWord(const String &in, String &word, String &rest)
{
    int sp = in.indexOf(' ');
    word = (sp < 0) ? in : in.substring(0, sp);
    rest = (sp < 0) ? "" : in.substring(sp + 1);
    word.toLowerCase();
    rest.trim();
}

static void handleCommand(String line)
{
    line.trim();
    if (line.length() == 0)
        return;

    String cmd, rest, sub, args;
    splitWord(line, cmd, rest);
    splitWord(rest, sub, args);

    if (cmd == "help" || cmd == "?") {
        printHelp();
    } else if (cmd == "status") {
        printStatus();
    } else if (cmd == "wifi") {
        if (sub == "show") {
            usbLog("ssid: %s%s", connSsid().length() ? connSsid().c_str() : "(none)",
                   connSsid().length() && !connCredsSaved() ? " (not saved yet)" : "");
        } else if (sub == "clear") {
            if (connClearWifi())
                usbLog("credentials erased, waiting for new ones (wifi set <ssid> <password>)");
        } else if (sub == "set") {
            String ssid, pass;
            /* keep the original case of the arguments */
            int at = line.indexOf(' ', line.indexOf(' ') + 1);
            String raw = (at < 0) ? "" : line.substring(at + 1);
            raw.trim();
            if (!parseWifiArgs(raw, ssid, pass))
                usbLog("usage: wifi set <ssid> <password>   (quote an ssid that contains spaces)");
            else
                connSetWifi(ssid, pass);
        } else {
            usbLog("usage: wifi <set|show|clear>");
        }
    } else if (cmd == "team") {
        usbLog("team: %s (fixed in firmware)", gameTeam().c_str());
    } else if (cmd == "can") {
        if (sub == "probe")
            displayCanProbe();
        else if (sub == "swap" && (args == "on" || args == "off"))
            displayCanSwap(args == "on");
        else
            usbLog("usage: can probe | can swap <on|off>");
    } else if (cmd == "display" && sub == "power") {
        String n, onoff;
        splitWord(args, n, onoff);
        long slot = n.toInt();
        if (slot >= 1 && slot <= 4 && (onoff == "on" || onoff == "off"))
            displayPower((uint8_t)slot, onoff == "on");
        else
            usbLog("usage: display power <1-4> <on|off>");
    } else if (cmd == "display") {
        if (sub == "expect") {
            uint8_t mask = 0;
            bool ok = args.length() > 0;
            for (unsigned i = 0; i < args.length(); i++) {
                char c = args.charAt(i);
                if (c >= '1' && c <= '4')
                    mask |= 1u << (c - '1');
                else if (c != ' ' && c != ',')
                    ok = false;
            }
            if (!ok)
                usbLog("usage: display expect <connectors 1-4>, e.g. display expect 1234 or display expect 1");
            else if (displaySetExpected(mask))
                usbLog("expected display connectors saved");
        }
        displayPrintStatus();
    } else if (cmd == "delay") {
        if (sub.length()) {
            bool numeric = sub != "." && sub.indexOf('.') == sub.lastIndexOf('.');
            for (unsigned i = 0; i < sub.length(); i++)
                numeric = numeric && (isdigit((unsigned char)sub.charAt(i)) || sub.charAt(i) == '.');
            float s = (sub == "off") ? 0.0f : sub.toFloat();
            if ((!numeric && sub != "off") || s > DISPLAY_DELAY_MAX_MS / 1000) {
                usbLog("usage: delay <0-%lu seconds, decimals ok> | delay off", (unsigned long)(DISPLAY_DELAY_MAX_MS / 1000));
                return;
            }
            if (!delaySetMs((uint32_t)(s * 1000.0f + 0.5f)))
                usbLog("warning: could not save the delay to NVS, it applies until the next reset");
        }
        uint32_t dms = delayGetMs();
        usbLog("display delay: %lu.%lu s%s", (unsigned long)(dms / 1000), (unsigned long)(dms % 1000 / 100),
               dms ? " (names, scores, period and goal animation; errors show immediately)" : " (off)");
    } else if (cmd == "errors") {
        errorPrintTable();
    } else if (cmd == "error") {
        long code = args.toInt();
        if (sub == "test" && code >= 1 && code <= 999) {
            testErrorUntilMs = millis() + 30000;
            errorRaise(ERR_SLOT_TEST, (uint16_t)code, "test from the CLI, clears in 30 s");
        } else if (sub == "test" && args == "off") {
            testErrorUntilMs = 0;
            errorClear(ERR_SLOT_TEST);
        } else {
            usbLog("usage: error test <1-999> | error test off");
        }
    } else {
        usbLog("unknown command, try 'help'");
    }
}

static void pollCli(void)
{
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\r')
            continue;
        if (c == '\n') {
            handleCommand(rxLine);
            rxLine = "";
            Serial.print(F("> "));
        } else if (c == 0x08 || c == 0x7F) {
            if (rxLine.length())
                rxLine.remove(rxLine.length() - 1);
        } else if (c >= 0x20 && c < 0x7F && rxLine.length() < 200) {
            rxLine += c;
        }
    }
}

/* ===================================================================== */
/* setup / loop                                                          */
/* ===================================================================== */
void setup(void)
{
    Serial.setTxBufferSize(4096); /* status/listing bursts must not be dropped */
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0); /* never stall if no terminal is reading */

    errorsInit();
    ledsInit();
    usbLog("=== Scoreboard Controller === reset: %s. Type 'help'", resetReason());

    delayBegin();
    displayBegin(); /* display delivery starts at boot, independent of the network */
    connBegin();
    gameBegin();
    Serial.print(F("> "));
}

void loop(void)
{
    pollCli();
    connService();
    displayService(composeDisplay());
    ledsService(ledMode(), connWifiUp());
    statusTick();

    if (testErrorUntilMs && (int32_t)(millis() - testErrorUntilMs) >= 0) {
        testErrorUntilMs = 0;
        errorClear(ERR_SLOT_TEST);
    }
    delay(1);
}
