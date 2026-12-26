#include "leds.h"

#include <Adafruit_NeoPixel.h>
#include "config.h"
#include "errors.h"

static Adafruit_NeoPixel ledsBottom(LEDS_PER_STRIP, PIN_LED_BOTTOM, NEO_GRB + NEO_KHZ800);
static Adafruit_NeoPixel ledsTop(LEDS_PER_STRIP, PIN_LED_TOP, NEO_GRB + NEO_KHZ800);

static constexpr uint32_t FRAME_MS = 20;       /* 50 Hz strip refresh */
static constexpr uint32_t RING_STEP_MS = 60;   /* ring effect: one LED per step */
static constexpr uint32_t MCU_LED_HALF_PERIOD_MS = 500;
static constexpr uint32_t WIFI_LED_HALF_PERIOD_MS = 125;

static bool flashing = false;
static uint32_t flashStartMs = 0;
static uint32_t lastFrameMs = 0;

struct Rgb {
    uint8_t r, g, b;
};

/* Full brightness: the strongest channel of every colour is 255 (the strips
 * are budgeted at 2.4 W each, i.e. full white, on the schematic). */
static const Rgb BLUE = {0, 0, 255};
static const Rgb FLASH_BLUE = {0, 0, 255};
static const Rgb ORANGE = {255, 85, 0};
static const Rgb READY_BOTTOM = {255, 255, 255}; /* white */
static const Rgb READY_TOP = {255, 0, 0};        /* red: lights the translucent text */

static void fill(Adafruit_NeoPixel &s, Rgb c)
{
    for (uint16_t i = 0; i < s.numPixels(); i++)
        s.setPixelColor(i, c.r, c.g, c.b);
}

/* One bright LED running round the strip with a fading 3-LED tail. */
static void ring(Adafruit_NeoPixel &s, Rgb c, uint32_t now)
{
    uint16_t n = s.numPixels();
    uint16_t head = (now / RING_STEP_MS) % n;

    fill(s, {0, 0, 0});
    for (uint16_t t = 0; t < 4; t++) {
        uint16_t i = (head + n - t) % n;
        uint8_t div = 1u << (2 * t); /* 1, 4, 16, 64 */
        s.setPixelColor(i, c.r / div, c.g / div, c.b / div);
    }
}

void ledsInit(void)
{
    pinMode(PIN_LED_MCU, OUTPUT);
    pinMode(PIN_LED_WIFI, OUTPUT);
    ledsBottom.begin();
    ledsTop.begin();
    ledsBottom.setBrightness(255);
    ledsTop.setBrightness(255);
    fill(ledsBottom, {0, 0, 0});
    fill(ledsTop, {0, 0, 0});
    ledsBottom.show();
    ledsTop.show();
}

bool ledsFlashing(void)
{
    return flashing;
}

void ledsService(LedMode mode, bool wifiConnected)
{
    uint32_t now = millis();

    /* Indicator LEDs: MCU blinks while the loop runs, WIFI solid when connected. */
    digitalWrite(PIN_LED_MCU, (now / MCU_LED_HALF_PERIOD_MS) & 1u);
    digitalWrite(PIN_LED_WIFI, wifiConnected ? HIGH : ((now / WIFI_LED_HALF_PERIOD_MS) & 1u));

    if (errorTakeFlashRequest() && !flashing) {
        flashing = true;
        flashStartMs = now;
    }

    if (now - lastFrameMs < FRAME_MS)
        return;
    lastFrameMs = now;

    if (flashing) {
        uint32_t t = now - flashStartMs;
        uint32_t period = ERROR_FLASH_ON_MS + ERROR_FLASH_OFF_MS;
        if (t >= ERROR_FLASH_COUNT * period) {
            flashing = false;
        } else {
            Rgb c = (t % period) < ERROR_FLASH_ON_MS ? FLASH_BLUE : Rgb{0, 0, 0};
            fill(ledsBottom, c);
            fill(ledsTop, c);
            ledsBottom.show();
            ledsTop.show();
            return;
        }
    }

    switch (mode) {
    case LedMode::OFF:
        fill(ledsBottom, {0, 0, 0});
        fill(ledsTop, {0, 0, 0});
        break;
    case LedMode::SOLID_BLUE:
        fill(ledsBottom, BLUE);
        fill(ledsTop, BLUE);
        break;
    case LedMode::BLUE_RING:
        ring(ledsBottom, BLUE, now);
        ring(ledsTop, BLUE, now);
        break;
    case LedMode::READY:
        fill(ledsBottom, READY_BOTTOM);
        fill(ledsTop, READY_TOP);
        break;
    case LedMode::GOAL_RING:
        ring(ledsBottom, ORANGE, now);
        ring(ledsTop, ORANGE, now);
        break;
    }
    ledsBottom.show();
    ledsTop.show();
}
