#include "display_delay.h"

#include <Preferences.h>
#include "errors.h"
#include "scoreboard_proto.h"

/* Each change is queued with the time it happened; the output is the newest
 * entry that is at least delayMs old. Changes are rare (score, period, stale
 * flag), so a short ring covers the longest delay; if it ever fills, the oldest
 * pending change is dropped and the output skips ahead past it. */
struct Entry {
    uint32_t atMs;
    DisplayContent content;
    uint32_t goals;
};

static constexpr uint8_t RING = 64;
static Entry ring[RING];
static uint8_t head = 0;  /* oldest pending entry */
static uint8_t count = 0;

static Entry shown;       /* what the board is showing now */
static Preferences delayPrefs;
static bool nvsOk = false;
static uint32_t delayMs = 0;

static bool sameEntry(const DisplayContent &c, uint32_t goals, const Entry &e)
{
    const DisplayContent &b = e.content;
    return goals == e.goals && c.active == b.active && c.gameId == b.gameId && !memcmp(c.home, b.home, 3) && !memcmp(c.away, b.away, 3) &&
           c.homeScore == b.homeScore && c.awayScore == b.awayScore && c.period == b.period && c.flags == b.flags;
}

void delayBegin(void)
{
    memset(&shown, 0, sizeof(shown));
    memset(shown.content.home, ' ', 3);
    memset(shown.content.away, ' ', 3);
    shown.content.homeScore = SB_SCORE_BLANK;
    shown.content.awayScore = SB_SCORE_BLANK;
    shown.content.period = ' ';

    nvsOk = delayPrefs.begin("delay", false);
    if (nvsOk)
        delayMs = min(delayPrefs.getULong("ms", 0), DISPLAY_DELAY_MAX_MS);
    if (delayMs)
        usbLog("Display delay: %lu.%lu s (saved)", (unsigned long)(delayMs / 1000),
               (unsigned long)(delayMs % 1000 / 100));
}

void delayApply(const DisplayContent &live, uint32_t liveGoals, DisplayContent &out, uint32_t &outGoals)
{
    uint32_t now = millis();

    /* Queue the live content if it differs from the newest queued (or shown) state. */
    const Entry &newest = count ? ring[(head + count - 1) % RING] : shown;
    if (!sameEntry(live, liveGoals, newest)) {
        if (count == RING) {
            head = (head + 1) % RING;
            count--;
        }
        Entry &e = ring[(head + count) % RING];
        e.atMs = now;
        e.content = live;
        e.content.error = 0;
        e.goals = liveGoals;
        count++;
    }

    /* Release every entry that has aged past the delay. Lengthening the delay
     * just holds the current output until newer changes mature; it never rewinds. */
    while (count && now - ring[head].atMs >= delayMs) {
        shown = ring[head];
        head = (head + 1) % RING;
        count--;
    }

    out = shown.content;
    outGoals = shown.goals;
}

uint32_t delayGetMs(void)
{
    return delayMs;
}

bool delaySetMs(uint32_t ms)
{
    delayMs = min(ms, DISPLAY_DELAY_MAX_MS);
    return nvsOk && delayPrefs.putULong("ms", delayMs) == sizeof(uint32_t);
}
