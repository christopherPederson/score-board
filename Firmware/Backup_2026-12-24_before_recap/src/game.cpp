#include "game.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <ArduinoJson.h>
#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "config.h"
#include "connectivity.h"
#include "errors.h"
#include "scoreboard_proto.h"

/* ===================================================================== */
/* Types                                                                 */
/* ===================================================================== */
enum class GState {
    WAIT_READY, FETCH_SCHEDULE, SELECT_GAME, WAIT_GAME, FETCH_GAME,
    API_BACKOFF, PREGAME_WAIT, LIVE_WAIT, FINAL_WAIT
};

enum class GameSt : uint8_t { UNKNOWN, FUT, PRE, LIVE, CRIT, OVER, FINAL, OFF };
enum class SchedSt : uint8_t { UNKNOWN, OK, PPD, CNCL, SUSP, TBD };

struct SchedGame {
    uint32_t id;
    int64_t start;      /* UTC epoch seconds */
    uint8_t gameType;   /* 1 pre-season, 2 regular, 3 playoffs */
    GameSt st;
    SchedSt sched;
    char home[4];
    char away[4];
};

enum class HttpResult { OK, NOT_MODIFIED, NO_RESPONSE, SERVER_ERROR, RATE_LIMITED, REJECTED, BAD_DATA };

/* ===================================================================== */
/* State                                                                 */
/* ===================================================================== */
static constexpr uint16_t MAX_GAMES = 128;
static constexpr uint8_t CONSUMED_MAX = 8;

static SemaphoreHandle_t lock;
static GameView view;                  /* guarded by lock */
static const char *const team = DEFAULT_TEAM; /* fixed at build time */
static std::atomic<uint32_t> goalCount{0};
static volatile GState state = GState::WAIT_READY;

static SchedGame games[MAX_GAMES];
static SchedGame parsed[MAX_GAMES];
static uint16_t gameCount = 0;
static bool schedValid = false;
static uint32_t schedFetchedMs = 0;
static String schedEtag;             /* for the week schedule only */
static bool schedUseSeason = false;   /* week had nothing current/upcoming: load the season */

static uint32_t targetGameId = 0;
static uint8_t targetGameType = 2;
static uint32_t nextGameId = 0;
static int64_t nextGameStart = 0;
static uint32_t wakeAtMs = 0;
static bool retryGame = false;         /* API_BACKOFF retry target: game (true) or schedule */
static uint8_t transientFailures = 0;
static uint8_t schemaFailures = 0;
static uint32_t cooldownUntilMs = 0;   /* 429 Retry-After, applies to every NHL request */
static bool cooldownActive = false;

static uint32_t holdGameId = 0;
static uint32_t holdStartMs = 0;
static uint32_t consumed[CONSUMED_MAX];
static uint8_t consumedNext = 0;

static struct {
    bool valid;
    uint32_t gameId;
    uint8_t home, away;
} baseline;

/* ===================================================================== */
/* Helpers                                                               */
/* ===================================================================== */
static const char *stateName(GState s)
{
    switch (s) {
    case GState::WAIT_READY:     return "WAIT_READY";
    case GState::FETCH_SCHEDULE: return "FETCH_SCHEDULE";
    case GState::SELECT_GAME:    return "SELECT_GAME";
    case GState::WAIT_GAME:      return nextGameId ? "WAIT_GAME" : "NO_GAME";
    case GState::FETCH_GAME:     return "FETCH_GAME";
    case GState::API_BACKOFF:    return "API_BACKOFF";
    case GState::PREGAME_WAIT:   return "PREGAME_WAIT";
    case GState::LIVE_WAIT:      return "LIVE_WAIT";
    case GState::FINAL_WAIT:     return "FINAL_WAIT";
    }
    return "?";
}

static void setState(GState s)
{
    state = s;
}

static GameSt parseGameSt(const char *s)
{
    if (!s) return GameSt::UNKNOWN;
    if (!strcmp(s, "FUT")) return GameSt::FUT;
    if (!strcmp(s, "PRE")) return GameSt::PRE;
    if (!strcmp(s, "LIVE")) return GameSt::LIVE;
    if (!strcmp(s, "CRIT")) return GameSt::CRIT;
    if (!strcmp(s, "OVER")) return GameSt::OVER; /* game ended, result not yet official */
    if (!strcmp(s, "FINAL")) return GameSt::FINAL;
    if (!strcmp(s, "OFF")) return GameSt::OFF;
    return GameSt::UNKNOWN;
}

static SchedSt parseSchedSt(const char *s)
{
    if (!s) return SchedSt::UNKNOWN;
    if (!strcmp(s, "OK")) return SchedSt::OK;
    if (!strcmp(s, "PPD")) return SchedSt::PPD;
    if (!strcmp(s, "CNCL")) return SchedSt::CNCL;
    if (!strcmp(s, "SUSP")) return SchedSt::SUSP;
    if (!strcmp(s, "TBD")) return SchedSt::TBD;
    return SchedSt::UNKNOWN;
}

static bool isFinal(GameSt s) { return s == GameSt::OVER || s == GameSt::FINAL || s == GameSt::OFF; }
static bool isLive(GameSt s) { return s == GameSt::LIVE || s == GameSt::CRIT; }

static int64_t daysFromCivil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

/* "2026-09-19T23:00:00Z" -> epoch seconds */
static bool parseUtc(const char *s, int64_t &out)
{
    int Y, M, D, h, m, sec;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &Y, &M, &D, &h, &m, &sec) != 6)
        return false;
    if (Y < 2000 || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || sec > 60)
        return false;
    out = daysFromCivil(Y, M, D) * 86400 + h * 3600 + m * 60 + sec;
    return true;
}

/* 2-3 letter team abbreviation -> 3 chars + NUL, right-padded with spaces. */
static bool copyAbbrev(const char *src, char dst[4])
{
    size_t n = src ? strlen(src) : 0;
    if (n < 2 || n > 3)
        return false;
    for (size_t i = 0; i < 3; i++) {
        char c = (i < n) ? src[i] : ' ';
        if (i < n && !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
            return false;
        dst[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    dst[3] = '\0';
    return true;
}

static char periodChar(int number, const char *type, uint8_t gameType)
{
    if (type && !strcmp(type, "SO"))
        return 'S';
    if (type && !strcmp(type, "OT") && gameType != 3)
        return 'o';
    if (number >= 1 && number <= 9)
        return (char)('0' + number);
    return ' ';
}

static bool isConsumed(uint32_t id)
{
    for (uint8_t i = 0; i < CONSUMED_MAX; i++)
        if (consumed[i] == id)
            return true;
    return false;
}

static void consume(uint32_t id)
{
    consumed[consumedNext] = id;
    consumedNext = (consumedNext + 1) % CONSUMED_MAX;
}

static void publish(const GameView &v)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    view = v;
    xSemaphoreGive(lock);
}

static void copyTeam(char out[4])
{
    strlcpy(out, team, 4);
}

static GameView makeView(uint32_t id, const char *home, const char *away, const char *status)
{
    GameView v = {};
    v.valid = true;
    v.gameId = id;
    strlcpy(v.home, home, sizeof(v.home));
    strlcpy(v.away, away, sizeof(v.away));
    v.homeScore = SB_SCORE_BLANK;
    v.awayScore = SB_SCORE_BLANK;
    v.period = ' ';
    v.lastSuccessMs = millis();
    strlcpy(v.status, status, sizeof(v.status));
    return v;
}

/* ===================================================================== */
/* HTTP                                                                  */
/* ===================================================================== */
static HttpResult httpGetJson(const String &url, JsonDocument &filter, JsonDocument &doc, String *etag,
                              int &httpCode, uint32_t &retryAfterS)
{
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    client.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);

    HTTPClient http;
    http.useHTTP10(true); /* no chunked encoding, so the body can be parsed as a stream */
    http.setReuse(false);
    http.setConnectTimeout(HTTP_TIMEOUT_MS);
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS); /* ".../now" answers 307 */
    http.setRedirectLimit(3);

    httpCode = 0;
    retryAfterS = 0;
    if (!http.begin(client, url))
        return HttpResult::NO_RESPONSE;
    static const char *keys[] = {"Retry-After", "ETag"};
    http.collectHeaders(keys, 2);
    if (etag && etag->length())
        http.addHeader("If-None-Match", *etag);

    httpCode = http.GET();
    HttpResult r;
    if (httpCode < 0) {
        r = HttpResult::NO_RESPONSE;
    } else if (httpCode == 304) {
        r = HttpResult::NOT_MODIFIED;
    } else if (httpCode == 429) {
        retryAfterS = (uint32_t)http.header("Retry-After").toInt();
        r = HttpResult::RATE_LIMITED;
    } else if (httpCode >= 500) {
        r = HttpResult::SERVER_ERROR;
    } else if (httpCode != 200) {
        r = HttpResult::REJECTED; /* 1xx, unresolved redirects and 4xx are not score payloads */
    } else {
        DeserializationError e = deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
        if (e == DeserializationError::IncompleteInput)
            r = HttpResult::NO_RESPONSE;
        else if (e)
            r = HttpResult::BAD_DATA;
        else
            r = HttpResult::OK;
        if (r == HttpResult::OK && etag)
            *etag = http.header("ETag");
    }
    http.end();
    return r;
}

/* ===================================================================== */
/* Transitions                                                           */
/* ===================================================================== */
static void enterWaitReady(void)
{
    /* Retain the last snapshot, drop the goal baseline. API errors do not
     * apply while there is no network. */
    baseline.valid = false;
    cooldownActive = false;
    errorClear(ERR_SLOT_API);
    setState(GState::WAIT_READY);
}

static void apiSuccess(void)
{
    transientFailures = 0;
    schemaFailures = 0;
    errorClear(ERR_SLOT_API);
}

/* Request failed: pick a backoff, remember what to retry, enter API_BACKOFF. */
static void apiFailure(HttpResult r, int httpCode, uint32_t retryAfterS, bool isGame, uint16_t codeOverride,
                       const char *detail)
{
    if (!connReady()) { /* the network went away mid-request: not an API error */
        enterWaitReady();
        return;
    }

    uint16_t code;
    uint32_t delayMs;
    uint32_t now = millis();

    if (codeOverride) {
        code = codeOverride;
        r = HttpResult::BAD_DATA;
    } else {
        switch (r) {
        case HttpResult::NO_RESPONSE:  code = ErrCode::NHL_NO_RESPONSE; break;
        case HttpResult::SERVER_ERROR: code = ErrCode::NHL_SERVER_ERROR; break;
        case HttpResult::RATE_LIMITED: code = ErrCode::NHL_RATE_LIMITED; break;
        case HttpResult::REJECTED:     code = ErrCode::NHL_REQUEST_REJECTED; break;
        default:                       code = ErrCode::NHL_BAD_DATA; break;
        }
    }

    if (r == HttpResult::RATE_LIMITED) {
        delayMs = retryAfterS ? retryAfterS * 1000UL : API_DEFAULT_RETRY_AFTER_MS;
        cooldownUntilMs = now + delayMs;
        cooldownActive = true;
    } else if (r == HttpResult::NO_RESPONSE || r == HttpResult::SERVER_ERROR) {
        transientFailures = (transientFailures < 16) ? transientFailures + 1 : 16;
        delayMs = min<uint32_t>(2000UL << (transientFailures - 1), API_BACKOFF_MAX_MS);
    } else if (code == ErrCode::NHL_UNKNOWN_STATUS) {
        /* most likely a new transitional state: keep checking at the intermission rate */
        delayMs = POLL_BREAK_MS;
    } else { /* schema / configuration errors: slow probes once they repeat */
        schemaFailures = (schemaFailures < 16) ? schemaFailures + 1 : 16;
        delayMs = (schemaFailures >= API_SCHEMA_ERRORS_BEFORE_SLOW)
                      ? API_SLOW_PROBE_MS
                      : min<uint32_t>(2000UL << (schemaFailures - 1), API_BACKOFF_MAX_MS);
    }
    delayMs += esp_random() % 500;

    char http[48] = "";
    if (httpCode == 200 && r == HttpResult::NO_RESPONSE)
        snprintf(http, sizeof(http), " response cut off,");
    else if (httpCode > 0)
        snprintf(http, sizeof(http), " HTTP %d,", httpCode);
    else if (httpCode < 0)
        snprintf(http, sizeof(http), " (%s),", HTTPClient::errorToString(httpCode).c_str());
    /* A one-off timeout or 5xx retries within seconds; only a persistent one is
     * shown on the boards (the stale flag covers the gap during a live game). */
    if ((r == HttpResult::NO_RESPONSE || r == HttpResult::SERVER_ERROR) &&
        transientFailures < API_TRANSIENT_ERRORS_BEFORE_SHOW)
        errorNotice(code, "%s%s retry in %lu s", detail, http, (unsigned long)(delayMs / 1000));
    else
        errorRaise(ERR_SLOT_API, code, "%s%s retry in %lu s", detail, http, (unsigned long)(delayMs / 1000));

    retryGame = isGame;
    wakeAtMs = now + delayMs;
    setState(GState::API_BACKOFF);
}

/* 429 cooldown is host-wide: every request waits it out. */
static bool waitForCooldown(bool isGame)
{
    if (!cooldownActive)
        return false;
    if ((int32_t)(millis() - cooldownUntilMs) >= 0) {
        cooldownActive = false;
        return false;
    }
    retryGame = isGame;
    wakeAtMs = cooldownUntilMs;
    setState(GState::API_BACKOFF);
    return true;
}

/* ===================================================================== */
/* FETCH_SCHEDULE                                                        */
/* ===================================================================== */
static void fetchSchedule(void)
{
    if (waitForCooldown(false))
        return;

    char t[4];
    copyTeam(t);
    /* The week schedule is ~4 KB; the season (~190 KB) is only needed when
     * the team has no game this week (breaks, off-season). */
    String url = String(NHL_API_HOST) + (schedUseSeason ? "/v1/club-schedule-season/" : "/v1/club-schedule/") + t +
                 (schedUseSeason ? "/now" : "/week/now");
    if (!schedValid)
        schedEtag = "";
    String *etag = schedUseSeason ? nullptr : &schedEtag; /* If-None-Match once a copy is cached */

    JsonDocument filter;
    JsonObject g = filter["games"].add<JsonObject>();
    g["id"] = true;
    g["gameType"] = true;
    g["startTimeUTC"] = true;
    g["gameState"] = true;
    g["gameScheduleState"] = true;
    g["homeTeam"]["abbrev"] = true;
    g["awayTeam"]["abbrev"] = true;

    JsonDocument doc;
    int httpCode;
    uint32_t retryAfter;
    HttpResult r = httpGetJson(url, filter, doc, etag, httpCode, retryAfter);

    if (r == HttpResult::NOT_MODIFIED && schedValid) {
        apiSuccess();
        schedFetchedMs = millis();
        setState(GState::SELECT_GAME);
        return;
    }
    if (r == HttpResult::NOT_MODIFIED)
        r = HttpResult::REJECTED;
    if (r != HttpResult::OK) {
        apiFailure(r, httpCode, retryAfter, false, 0, "schedule");
        return;
    }

    /* Validate the whole payload before replacing the cache. */
    JsonArray arr = doc["games"].as<JsonArray>();
    if (arr.isNull()) {
        apiFailure(HttpResult::BAD_DATA, 0, 0, false, 0, "schedule has no games list");
        return;
    }
    uint16_t n = 0, bad = 0;
    for (JsonObject o : arr) {
        SchedGame sg = {};
        sg.id = o["id"] | 0u;
        sg.gameType = o["gameType"] | 2;
        sg.st = parseGameSt(o["gameState"]);
        sg.sched = parseSchedSt(o["gameScheduleState"]);
        if (sg.id == 0 || !parseUtc(o["startTimeUTC"], sg.start) || !copyAbbrev(o["homeTeam"]["abbrev"], sg.home) ||
            !copyAbbrev(o["awayTeam"]["abbrev"], sg.away)) {
            bad++;
            continue;
        }
        if (n < MAX_GAMES)
            parsed[n++] = sg;
    }
    if (n == 0 && bad > 0) {
        apiFailure(HttpResult::BAD_DATA, 0, 0, false, 0, "schedule entries unreadable");
        return;
    }

    if (!schedUseSeason) {
        int64_t now = (int64_t)time(nullptr);
        bool relevant = false;
        for (uint16_t i = 0; i < n && !relevant; i++)
            relevant = parsed[i].start >= now - RECENT_FINAL_S || isLive(parsed[i].st) || parsed[i].id == holdGameId;
        if (!relevant) {
            usbLog("Game: no %s game this week, loading the season schedule", t);
            schedUseSeason = true;
            return; /* stays in FETCH_SCHEDULE */
        }
    }
    bool season = schedUseSeason;
    schedUseSeason = false; /* the next refresh starts with the week again */

    if (season)
        schedEtag = ""; /* the cached copy no longer matches the week ETag */
    memcpy(games, parsed, n * sizeof(SchedGame));
    gameCount = n;
    schedValid = true;
    schedFetchedMs = millis();
    apiSuccess();
    usbLog("Game: %s schedule for %s loaded, %u games%s", season ? "season" : "week", t, (unsigned)n,
           bad ? " (some entries skipped)" : "");
    setState(GState::SELECT_GAME);
}

/* ===================================================================== */
/* SELECT_GAME: active game first, then held/recent final, then next game */
/* ===================================================================== */
static void selectGame(void)
{
    int64_t now = (int64_t)time(nullptr);
    const SchedGame *active = nullptr, *fin = nullptr, *next = nullptr;

    for (uint16_t i = 0; i < gameCount; i++) {
        const SchedGame &g = games[i];
        if (isConsumed(g.id))
            continue;
        int64_t toStart = g.start - now;

        if (g.sched == SchedSt::OK) {
            bool live = isLive(g.st);
            bool nearOrOverdue = (g.st == GameSt::FUT || g.st == GameSt::PRE) && toStart <= PREGAME_THRESHOLD_S &&
                                 toStart > -12 * 3600;
            if (live || nearOrOverdue) {
                /* prefer a game in progress, otherwise the earliest start */
                if (!active || (live && !isLive(active->st)) ||
                    (live == isLive(active->st) && g.start < active->start))
                    active = &g;
            }
            if (g.st == GameSt::FUT && toStart > 0 && (!next || g.start < next->start))
                next = &g;
        }
        if (isFinal(g.st) && (g.id == holdGameId || (toStart <= 0 && -toStart <= RECENT_FINAL_S))) {
            if (!fin || g.start > fin->start)
                fin = &g;
        }
    }

    const SchedGame *pick = active ? active : fin;
    if (pick) {
        targetGameId = pick->id;
        targetGameType = pick->gameType;
        setState(GState::FETCH_GAME);
        return;
    }

    uint32_t refreshIn = SCHEDULE_REFRESH_MS;
    char t[4];
    copyTeam(t);
    if (next) {
        nextGameId = next->id;
        nextGameStart = next->start;
        GameView v = makeView(next->id, next->home, next->away, "NEXT");
        publish(v);
        int64_t toThreshold = next->start - PREGAME_THRESHOLD_S - now;
        if (toThreshold * 1000 < (int64_t)refreshIn)
            refreshIn = (uint32_t)max<int64_t>(toThreshold * 1000, 0);
        usbLog("Game: next game %s @ %s (id %lu) in %ld min", next->away, next->home, (unsigned long)next->id,
               (long)((next->start - now) / 60));
    } else {
        nextGameId = 0;
        GameView v = makeView(0, t, "   ", "NOGAME");
        publish(v);
        usbLog("Game: no upcoming %s game in the schedule", t);
    }
    wakeAtMs = millis() + refreshIn;
    setState(GState::WAIT_GAME);
}

/* ===================================================================== */
/* FETCH_GAME                                                            */
/* ===================================================================== */
static void fetchGame(void)
{
    if (waitForCooldown(true))
        return;

    String url = String(NHL_API_HOST) + "/v1/gamecenter/" + String(targetGameId) + "/boxscore";

    JsonDocument filter;
    filter["id"] = true;
    filter["gameType"] = true;
    filter["gameState"] = true;
    filter["gameScheduleState"] = true;
    filter["periodDescriptor"]["number"] = true;
    filter["periodDescriptor"]["periodType"] = true;
    filter["clock"]["inIntermission"] = true;
    filter["homeTeam"]["abbrev"] = true;
    filter["homeTeam"]["score"] = true;
    filter["awayTeam"]["abbrev"] = true;
    filter["awayTeam"]["score"] = true;

    JsonDocument doc;
    int httpCode;
    uint32_t retryAfter;
    HttpResult r = httpGetJson(url, filter, doc, nullptr, httpCode, retryAfter);
    if (r == HttpResult::NOT_MODIFIED)
        r = HttpResult::REJECTED;
    if (r != HttpResult::OK) {
        apiFailure(r, httpCode, retryAfter, true, 0, "game detail");
        return;
    }

    /* Validate identity, teams, status and score. */
    if ((doc["id"] | 0u) != targetGameId) {
        apiFailure(r, 0, 0, true, ErrCode::NHL_WRONG_GAME, "game detail");
        return;
    }
    const char *stStr = doc["gameState"] | "";
    GameSt st = parseGameSt(stStr);
    SchedSt sched = parseSchedSt(doc["gameScheduleState"]);
    char home[4], away[4];
    if (!copyAbbrev(doc["homeTeam"]["abbrev"], home) || !copyAbbrev(doc["awayTeam"]["abbrev"], away)) {
        apiFailure(r, 0, 0, true, ErrCode::NHL_BAD_DATA, "game detail: team missing");
        return;
    }
    if (st == GameSt::UNKNOWN) {
        char d[48];
        snprintf(d, sizeof(d), "game state \"%s\"", stStr);
        apiFailure(r, 0, 0, true, ErrCode::NHL_UNKNOWN_STATUS, d);
        return;
    }
    JsonVariant hs = doc["homeTeam"]["score"], as = doc["awayTeam"]["score"];
    bool haveScore = hs.is<int>() && as.is<int>() && hs.as<int>() >= 0 && as.as<int>() >= 0;
    if ((isLive(st) || isFinal(st)) && !haveScore) {
        apiFailure(r, 0, 0, true, ErrCode::NHL_BAD_DATA, "game detail: score missing");
        return;
    }
    apiSuccess();

    uint8_t gameType = doc["gameType"] | targetGameType;
    GameView v = makeView(targetGameId, home, away, stStr);
    if (haveScore && st != GameSt::FUT && st != GameSt::PRE) {
        v.homeScore = (uint8_t)min(hs.as<int>(), 99);
        v.awayScore = (uint8_t)min(as.as<int>(), 99);
    }
    uint32_t now = millis();

    /* Postponed / cancelled / suspended: publish, then refresh the schedule
     * (at most once per 5 min). */
    if (sched == SchedSt::PPD || sched == SchedSt::CNCL || sched == SchedSt::SUSP) {
        const char *s = (sched == SchedSt::PPD) ? "PPD" : (sched == SchedSt::CNCL) ? "CNCL" : "SUSP";
        strlcpy(v.status, s, sizeof(v.status));
        publish(v);
        usbLog("Game: %s @ %s is %s", away, home, s);
        consume(targetGameId);
        nextGameId = 0;
        wakeAtMs = now + STATUS_REFRESH_MIN_MS;
        setState(GState::WAIT_GAME);
        return;
    }

    if (isLive(st)) {
        v.live = true;
        v.period = periodChar(doc["periodDescriptor"]["number"] | 0, doc["periodDescriptor"]["periodType"], gameType);

        /* Animate only a fresh in-game increase of the same game. */
        if (baseline.valid && baseline.gameId == targetGameId &&
            (v.homeScore > baseline.home || v.awayScore > baseline.away)) {
            goalCount++;
            usbLog("Game: GOAL! %s %u - %s %u", away, v.awayScore, home, v.homeScore);
        }
        baseline = {true, targetGameId, v.homeScore, v.awayScore};
        publish(v);
        bool brk = doc["clock"]["inIntermission"] | false;
        wakeAtMs = now + (brk ? POLL_BREAK_MS : POLL_LIVE_MS);
        setState(GState::LIVE_WAIT);
    } else if (isFinal(st)) {
        v.period = 'F';
        baseline = {true, targetGameId, v.homeScore, v.awayScore};
        publish(v);
        if (holdGameId != targetGameId) { /* corrections do not restart the hold */
            holdGameId = targetGameId;
            holdStartMs = now;
            usbLog("Game: final %s %u - %s %u, holding 30 min", away, v.awayScore, home, v.homeScore);
        }
        wakeAtMs = now + FINAL_CHECK_MS;
        setState(GState::FINAL_WAIT);
    } else { /* FUT / PRE */
        publish(v);
        wakeAtMs = now + POLL_PREGAME_MS;
        setState(GState::PREGAME_WAIT);
    }
}

/* ===================================================================== */
/* Wait states                                                           */
/* ===================================================================== */
static void waitStep(void)
{
    uint32_t now = millis();

    if (state != GState::API_BACKOFF && schedValid && now - schedFetchedMs >= SCHEDULE_REFRESH_MS) {
        setState(GState::FETCH_SCHEDULE);
        return;
    }
    if (state == GState::FINAL_WAIT && now - holdStartMs >= FINAL_HOLD_MS) {
        usbLog("Game: final hold for %lu expired", (unsigned long)holdGameId);
        consume(holdGameId);
        holdGameId = 0;
        setState(GState::FETCH_SCHEDULE);
        return;
    }

    int32_t left = (int32_t)(wakeAtMs - now);
    if (left <= 0) {
        switch (state) {
        case GState::WAIT_GAME:
            if (nextGameId && nextGameStart - (int64_t)time(nullptr) <= PREGAME_THRESHOLD_S) {
                targetGameId = nextGameId;
                setState(GState::FETCH_GAME);
            } else {
                setState(GState::FETCH_SCHEDULE);
            }
            break;
        case GState::API_BACKOFF:
            setState(retryGame ? GState::FETCH_GAME : GState::FETCH_SCHEDULE);
            break;
        default:
            setState(GState::FETCH_GAME);
            break;
        }
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(min<int32_t>(left, 200)));
}

/* ===================================================================== */
/* Task                                                                  */
/* ===================================================================== */
static void gameTask(void *)
{
    for (;;) {
        if (!connReady()) {
            if (state != GState::WAIT_READY)
                enterWaitReady();
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        switch (state) {
        case GState::WAIT_READY:
            setState(GState::FETCH_SCHEDULE);
            break;
        case GState::FETCH_SCHEDULE:
            fetchSchedule();
            break;
        case GState::SELECT_GAME:
            selectGame();
            break;
        case GState::FETCH_GAME:
            fetchGame();
            break;
        default:
            waitStep();
            break;
        }
    }
}

void gameBegin(void)
{
    lock = xSemaphoreCreateMutex();
    xTaskCreate(gameTask, "game", 16384, nullptr, 1, nullptr);
}

bool gameGetView(GameView &out)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    out = view;
    xSemaphoreGive(lock);
    return out.valid;
}

uint32_t gameGoalCount(void)
{
    return goalCount;
}

const char *gameStateName(void)
{
    return stateName(state);
}

String gameTeam(void)
{
    char t[4];
    copyTeam(t);
    return String(t);
}

void gameStatusLine(char *buf, size_t len)
{
    GameView v;
    gameGetView(v);
    char t[4];
    copyTeam(t);
    if (!v.valid) {
        snprintf(buf, len, "%s team=%s", stateName(state), t);
        return;
    }
    char hs[4] = "-", as[4] = "-";
    if (v.homeScore != SB_SCORE_BLANK)
        snprintf(hs, sizeof(hs), "%u", v.homeScore);
    if (v.awayScore != SB_SCORE_BLANK)
        snprintf(as, sizeof(as), "%u", v.awayScore);
    snprintf(buf, len, "%s team=%s game=%lu %s %s @ %s %s period='%c' [%s]", stateName(state), t,
             (unsigned long)v.gameId, v.away, as, v.home, hs, v.period, v.status);
}
