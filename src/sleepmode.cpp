#include <Arduino.h>
#include "config.h"
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "flip.h"
#include "trigger.h"
#include "sleepmode.h"

// See sleepmode.h for what this is for. This file is the decision: when to
// fall asleep, when to wake, and which outputs are held off meanwhile.
//
// TWO THRESHOLDS PER INPUT, not one. The movement that keeps the car awake
// is smaller than the movement that wakes it: a channel wanders by a couple
// of microseconds without anybody touching it, and a single threshold would
// either treat that wander as driving -- so the car never sleeps -- or
// ignore a genuine small input -- so it never wakes. SLEEP_*_IDLE_US is the
// first, SLEEP_WAKE_MOVE_US the second, and the gap between them is the
// hysteresis.

static struct
{
    bool asleep;
    uint32_t quietSinceMs;     // when both inputs last became quiet, 0 = not quiet
    int lastSteeringUs;        // the reading the steering is judged against
    bool seeded;               // lastSteeringUs holds a real reading
    bool wasFlipped;           // flip state last seen, for the wake edge
} s_Sleep;


static bool throttleIsIdle(int us)
{
    return abs(us - THROTTLE_NEUTRAL_US) <= SLEEP_THROTTLE_IDLE_US;
}

// Whether the conditions for falling asleep are met right now.
//
// srBoth is the default and the only one that cannot switch the steering off
// while the car is being driven: holding a straight line is exactly "the
// steering has not moved", and on srEither that alone is enough to sleep.
// The other two are offered because a car used in a way where that cannot
// happen may legitimately want them.
static bool idleConditionsMet(bool throttleIdle, bool steeringStill)
{
    switch (SLEEP_REQUIRE)
    {
    case srThrottleOnly: return throttleIdle;
    case srEither:       return throttleIdle || steeringStill;
    default:             return throttleIdle && steeringStill;
    }
}

static void enterSleep()
{
    s_Sleep.asleep = true;
    outputsApplySleep(true);
    consolePrintln("Sleep: idle - servo outputs off");
}

static void leaveSleep(const char *why)
{
    s_Sleep.asleep = false;
    s_Sleep.quietSinceMs = 0;
    outputsApplySleep(false);
    consolePrint("Sleep: woke - ");
    consolePrintln(why);
}

void sleepUpdate()
{
    if (!SLEEP_ENABLED)
        return;

    const uint32_t now = millis();
    const int thrUs = crsf.getChannel(CH_THROTTLE);
    const int strUs = crsf.getChannel(CH_STEERING);
    const bool linkOk = crsf.isLinkUp();

    // The orientation sensor, checked before anything else: a car on its
    // roof needs its servos back whatever the sticks are doing, and that is
    // the one wake reason that does not come from the driver.
    const bool flipped = SLEEP_WAKE_ON_FLIP && flipIsOverturned();
    if (flipped && !s_Sleep.wasFlipped && s_Sleep.asleep)
    {
        s_Sleep.wasFlipped = flipped;
        leaveSleep("car overturned");
        return;
    }
    s_Sleep.wasFlipped = flipped;

    // The alarm's warning sweep drives the steering itself. Sleeping through
    // it would leave the one signal a returning owner is meant to see with
    // no power behind it.
    if (s_Sleep.asleep && triggerAlarmWarning())
    {
        leaveSleep("alarm warning");
        return;
    }

    if (!linkOk)
    {
        // No link: the sticks say nothing, so neither falling asleep nor
        // waking on them means anything. Hold whatever state we are in --
        // the outputs have their own failsafe, which has already run.
        s_Sleep.seeded = false;
        return;
    }

    if (!s_Sleep.seeded)
    {
        s_Sleep.lastSteeringUs = strUs;
        s_Sleep.seeded = true;
    }

    const int steeringMove = abs(strUs - s_Sleep.lastSteeringUs);

    if (s_Sleep.asleep)
    {
        // Awake again on a deliberate input. The wake threshold is the
        // larger of the two, so the wander that was not enough to keep the
        // car awake is not enough to wake it either.
        if (!throttleIsIdle(thrUs)
            || abs(thrUs - THROTTLE_NEUTRAL_US) > SLEEP_WAKE_MOVE_US
            || steeringMove > SLEEP_WAKE_MOVE_US)
        {
            s_Sleep.lastSteeringUs = strUs;
            leaveSleep("stick moved");
        }
        return;
    }

    // Awake: a movement larger than the idle threshold restarts the clock.
    const bool steeringStill = steeringMove <= SLEEP_STEERING_IDLE_US;
    if (!steeringStill)
        s_Sleep.lastSteeringUs = strUs;

    if (!idleConditionsMet(throttleIsIdle(thrUs), steeringStill))
    {
        s_Sleep.quietSinceMs = 0;
        return;
    }

    if (s_Sleep.quietSinceMs == 0)
        s_Sleep.quietSinceMs = (now != 0) ? now : 1;
    else if (now - s_Sleep.quietSinceMs >= SLEEP_IDLE_MS)
        enterSleep();
}

bool sleepActive()
{
    return SLEEP_ENABLED && s_Sleep.asleep;
}

bool sleepSuppressesOutput(unsigned int out)
{
    if (!sleepActive())
        return false;
    if (out == STEERING_OUTPUT_INDEX)
        return SLEEP_DISABLE_STEERING;
    if (out == AUX_SERVO_INDEX)
        return SLEEP_DISABLE_AUX;
    if (out == THROTTLE_OUTPUT_INDEX)
        return SLEEP_DISABLE_THROTTLE;
    return false;
}

const char *sleepStateName()
{
    if (!SLEEP_ENABLED)
        return "OFF";
    return s_Sleep.asleep ? "ASLEEP" : "AWAKE";
}
