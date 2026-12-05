#include <Arduino.h>
#include "config.h"
#include "globals.h"
#include "console.h"
#include "modes.h"

// Decoding a three-position switch, and holding what the two of them
// currently say. See modes.h for what each selects.
//
// A three-position switch is not two two-position switches: the middle
// position is a real position and has to be recognised as one, not inferred
// from "neither end". That is why this has its own thresholds rather than
// reusing the knife or trigger switch bands, which are deliberately wide
// apart precisely so that a channel near the middle reads as neither.

static struct
{
    eSpeedMode speed;
    eAuxTrigger aux;
    bool speedSeen;      // a valid reading has arrived at least once
    bool auxSeen;
} s_Modes = { SPEED_MODE_DEFAULT, AUX_TRIGGER_DEFAULT, false, false };


// Which third of its travel a three-position channel is sitting in.
// Returns -1 low, 0 middle, +1 high, or -2 when the reading is not usable.
static int switch3Position(int channel)
{
    if (channel < 1 || channel > 16 || !crsf.isLinkUp())
        return -2;
    const int us = crsf.getChannel(channel);
    if (us < SWITCH3_VALID_MIN_US || us > SWITCH3_VALID_MAX_US)
        return -2;
    if (us <= SWITCH3_LOW_MAX_US)
        return -1;
    if (us >= SWITCH3_HIGH_MIN_US)
        return 1;
    return 0;
}

void modesUpdate()
{
    if (SPEED_MODES_ENABLED)
    {
        const int pos = switch3Position(CH_SPEED_MODE);
        if (pos != -2)
        {
            // Low end of the travel is the slow mode, which is the way round
            // a switch pulled towards you normally reads.
            const eSpeedMode want = (pos < 0) ? smLow : (pos > 0) ? smMax : smMedium;
            if (!s_Modes.speedSeen || want != s_Modes.speed)
            {
                s_Modes.speed = want;
                s_Modes.speedSeen = true;
                consolePrintValue("Speed mode: ", speedModeScale() * 100.0f, 0);
                consolePrint("% - ");
                consolePrintln(speedModeName());
            }
        }
        // An unusable reading leaves the last good mode standing rather than
        // snapping the car to a different one. A dropout is not a request to
        // change speed mode, and the throttle has its own failsafe.
    }

    if (AUX_TRIGGER_SELECTABLE)
    {
        const int pos = switch3Position(CH_AUX_TRIGGER);
        if (pos != -2)
        {
            const eAuxTrigger want = (pos < 0) ? atSwitch : (pos > 0) ? atGyro : atBoth;
            if (!s_Modes.auxSeen || want != s_Modes.aux)
            {
                s_Modes.aux = want;
                s_Modes.auxSeen = true;
                consolePrint("Aux trigger: ");
                consolePrintln(auxTriggerName());
            }
        }
    }
}

eSpeedMode speedMode()
{
    return SPEED_MODES_ENABLED ? s_Modes.speed : smMax;
}

eAuxTrigger auxTrigger()
{
    return AUX_TRIGGER_SELECTABLE ? s_Modes.aux : atBoth;
}

float speedModeScale()
{
    if (!SPEED_MODES_ENABLED)
        return 1.0f;
    switch (s_Modes.speed)
    {
    case smLow:    return SPEED_MODE_LOW_SCALE;
    case smMedium: return SPEED_MODE_MEDIUM_SCALE;
    default:       return SPEED_MODE_MAX_SCALE;
    }
}

float speedModeRampScale()
{
    // Leaving the ramps alone makes a low mode that is gentler as well as
    // slower; scaling them keeps the acceleration feel of the full-speed car
    // at a smaller size. Which of those is wanted is a driving preference,
    // not something the firmware can decide.
    return SPEED_MODE_SCALES_RAMP ? speedModeScale() : 1.0f;
}

bool auxTriggerAllowsSwitch()
{
    if (!AUX_TRIGGER_SELECTABLE)
        return true;
    const eAuxTrigger mode = s_Modes.aux;
    return mode == atSwitch || mode == atBoth;
}

bool auxTriggerAllowsGyro()
{
    if (!AUX_TRIGGER_SELECTABLE)
        return true;
    const eAuxTrigger mode = s_Modes.aux;
    return mode == atGyro || mode == atBoth;
}

const char *speedModeName()
{
    if (!SPEED_MODES_ENABLED)
        return "FULL";
    switch (s_Modes.speed)
    {
    case smLow:    return "LOW";
    case smMedium: return "MED";
    default:       return "MAX";
    }
}

const char *auxTriggerName()
{
    if (!AUX_TRIGGER_SELECTABLE)
        return "BOTH";
    switch (s_Modes.aux)
    {
    case atSwitch: return "SWITCH";
    case atGyro:   return "GYRO";
    default:       return "BOTH";
    }
}
