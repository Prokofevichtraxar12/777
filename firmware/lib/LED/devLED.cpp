#include "targets.h"
#include "common.h"
#include "devLED.h"
#include "relay.h"

#if defined(TARGET_TX)
#include "POWERMGNT.h"
#endif

constexpr uint8_t LEDSEQ_RADIO_FAILED[] = { 20, 100 }; // 200ms on, 1000ms off
constexpr uint8_t LEDSEQ_DISCONNECTED[] = { 50, 50 };  // 500ms on, 500ms off
constexpr uint8_t LEDSEQ_WIFI_UPDATE[] = { 2, 3 };     // 20ms on, 30ms off
constexpr uint8_t LEDSEQ_BINDING[] = { 10, 10, 10, 100 };   // 2x 100ms blink, 1s pause
constexpr uint8_t LEDSEQ_MODEL_MISMATCH[] = { 10, 10, 10, 10, 10, 100 };   // 3x 100ms blink, 1s pause
constexpr uint8_t LEDSEQ_UPDATE[] = { 20, 5, 5, 5, 5, 40 };   // 200ms on, 2x 50ms off/on, 400ms off

static int8_t _pin = -1;
static uint8_t _pin_inverted;
static const uint8_t *_durations;
static uint8_t _count;
static uint8_t _counter = 0;
static bool hasRGBLeds = false;
static bool hasGBLeds = false;
static int8_t redPin = UNDEF_PIN;
static int8_t greenPin = UNDEF_PIN;
static int8_t bluePin = UNDEF_PIN;

static int updateLED()
{
    if (_pin == UNDEF_PIN)
    {
        return DURATION_NEVER;
    }
    if(_counter % 2 == 1)
        digitalWrite(_pin, LOW ^ _pin_inverted);
    else
        digitalWrite(_pin, HIGH ^ _pin_inverted);
    if (_counter >= _count)
    {
        _counter = 0;
    }
    return _durations[_counter++] * 10;
}

static int flashLED(int8_t pin, uint8_t pin_inverted, const uint8_t durations[], uint8_t count)
{
    _counter = 0;
    _pin = pin;
    _pin_inverted = pin_inverted;
    _durations = durations;
    _count = count;
    return updateLED();
}

static int8_t statusPin(int pin)
{
    return Relay_OwnsPin(pin) ? UNDEF_PIN : pin;
}

static bool initialize()
{
    // Treat claimed pads as absent in every pattern, including delayed flashes.
    redPin = statusPin(GPIO_PIN_LED_RED);
    greenPin = statusPin(GPIO_PIN_LED_GREEN);
    bluePin = statusPin(GPIO_PIN_LED_BLUE);
    _pin = UNDEF_PIN;
    if (bluePin != UNDEF_PIN)
    {
        pinMode(bluePin, OUTPUT);
        digitalWrite(bluePin, LOW ^ GPIO_LED_BLUE_INVERTED);
    }
    if (greenPin != UNDEF_PIN)
    {
        pinMode(greenPin, OUTPUT);
        digitalWrite(greenPin, HIGH ^ GPIO_LED_GREEN_INVERTED);
    }
    if (redPin != UNDEF_PIN)
    {
        pinMode(redPin, OUTPUT);
        digitalWrite(redPin, LOW ^ GPIO_LED_RED_INVERTED);
    }
    const bool both = bluePin != UNDEF_PIN && greenPin != UNDEF_PIN;
    hasRGBLeds = both && redPin != UNDEF_PIN;
    hasGBLeds = both && redPin == UNDEF_PIN;
    if (hasRGBLeds)
    {
        digitalWrite(greenPin, LOW);
        digitalWrite(redPin, HIGH);
        digitalWrite(bluePin, LOW);
    }
    return redPin != UNDEF_PIN || greenPin != UNDEF_PIN || bluePin != UNDEF_PIN;
}

static int timeout()
{
    return updateLED();
}

#if defined(TARGET_TX)
static void setPowerLEDs()
{
    if (hasGBLeds)
    {
        switch (POWERMGNT::currPower())
        {
        case PWR_250mW:
            digitalWrite(bluePin, HIGH);
            digitalWrite(greenPin, HIGH);
            break;
        case PWR_500mW:
            digitalWrite(bluePin, LOW);
            digitalWrite(greenPin, HIGH);
            break;
        case PWR_10mW:
        case PWR_25mW:
        case PWR_50mW:
        case PWR_100mW:
        default:
            digitalWrite(bluePin, HIGH);
            digitalWrite(greenPin, LOW);
            break;
        }
    }
}
#endif

static int event()
{
    #if defined(TARGET_TX)
        setPowerLEDs();
    #else
        if (InBindingMode && connectionState < MODE_STATES && redPin != UNDEF_PIN)
        {
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_BINDING, sizeof(LEDSEQ_BINDING));
        }
    #endif
    switch (connectionState)
    {
    case connected:
        if (hasRGBLeds)
        {
            digitalWrite(greenPin, HIGH);
            digitalWrite(redPin, LOW);
            digitalWrite(bluePin, LOW);
        }
        else if (greenPin != UNDEF_PIN)
        {
            digitalWrite(greenPin, HIGH ^ GPIO_LED_GREEN_INVERTED);
        }
        if (redPin != UNDEF_PIN)
        {
            if (!connectionHasModelMatch || !teamraceHasModelMatch)
            {
                return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_MODEL_MISMATCH, sizeof(LEDSEQ_MODEL_MISMATCH));
            }
            else if (!hasRGBLeds)
            {
                digitalWrite(redPin, HIGH ^ GPIO_LED_RED_INVERTED); // turn on led
            }
        }
        return DURATION_NEVER;
    case disconnected:
        if (hasRGBLeds)
        {
            digitalWrite(greenPin, LOW);
            digitalWrite(bluePin, LOW);
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_DISCONNECTED, sizeof(LEDSEQ_DISCONNECTED));
        }
        else if (greenPin != UNDEF_PIN && redPin != UNDEF_PIN)
        {
            digitalWrite(greenPin, LOW ^ GPIO_LED_GREEN_INVERTED);
            digitalWrite(redPin, LOW ^ GPIO_LED_RED_INVERTED);
        }
        else if (redPin != UNDEF_PIN)
        {
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_DISCONNECTED, sizeof(LEDSEQ_DISCONNECTED));
        }
        else if (greenPin != UNDEF_PIN)
        {
            return flashLED(greenPin, GPIO_LED_GREEN_INVERTED, LEDSEQ_DISCONNECTED, sizeof(LEDSEQ_DISCONNECTED));
        }
        return DURATION_NEVER;
    case wifiUpdate:
        if (hasRGBLeds)
        {
            digitalWrite(greenPin, LOW);
            digitalWrite(redPin, LOW);
            return flashLED(bluePin, GPIO_LED_BLUE_INVERTED, LEDSEQ_WIFI_UPDATE, sizeof(LEDSEQ_WIFI_UPDATE));
        }
        else if (redPin != UNDEF_PIN)
        {
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_WIFI_UPDATE, sizeof(LEDSEQ_WIFI_UPDATE));
        }
        return DURATION_NEVER;
    case radioFailed:
        if (hasRGBLeds)
        {
            digitalWrite(greenPin, LOW);
            digitalWrite(bluePin, LOW);
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_RADIO_FAILED, sizeof(LEDSEQ_RADIO_FAILED));
        }
        else if (greenPin != UNDEF_PIN)
        {
            digitalWrite(greenPin, LOW ^ GPIO_LED_GREEN_INVERTED);
        }
        if (redPin != UNDEF_PIN)
        {
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_RADIO_FAILED, sizeof(LEDSEQ_RADIO_FAILED));
        }
        return DURATION_NEVER;
    case noCrossfire:
        if (redPin != UNDEF_PIN)
        {
            // technically nocrossfire is {10,100} but {20,100} is close enough
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_RADIO_FAILED, sizeof(LEDSEQ_RADIO_FAILED));
        }
    case serialUpdate:
        if (redPin != UNDEF_PIN)
        {
            return flashLED(redPin, GPIO_LED_RED_INVERTED, LEDSEQ_UPDATE, sizeof(LEDSEQ_UPDATE));
        }
    default:
        return DURATION_NEVER;
    }
}

static int start()
{
    return event();
}

device_t LED_device = {
    .initialize = initialize,
    .start = start,
    .event = event,
    .timeout = timeout,
    .subscribe = EVENT_CONNECTION_CHANGED | EVENT_ENTER_BIND_MODE | EVENT_EXIT_BIND_MODE
};
