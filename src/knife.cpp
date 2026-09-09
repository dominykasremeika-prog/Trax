#include <Arduino.h>
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "knife.h"
#include "config.h"

// The whole module is gated on AUX_SERVO_FUNCTION (config.h section 5): the
// blade and the anti-flip arm are the same physical servo output, so only one
// of them may drive it. That constant is constexpr, so with asfFlip or
// asfNone selected every check below folds to false and the state machine,
// its timers and its servo writes are eliminated from the build.
static constexpr bool KNIFE_ENABLED = (AUX_SERVO_FUNCTION == asfKnife);

// The latch reading, resolved to intent rather than to a voltage. Everything
// below deals in "fire"/"safe", so the polarity is applied exactly once, here.
// Both can be false at the same time -- that is the dead band between the
// thresholds, and it deliberately means neither.
static bool knifeLatchSaysFire(int us)
{
    return (KNIFE_LATCH_POLARITY == spActiveHigh)
        ? (us >= KNIFE_SWITCH_HIGH_THRESHOLD_US)
        : (us <= KNIFE_SWITCH_LOW_THRESHOLD_US);
}

static bool knifeLatchSaysSafe(int us)
{
    return (KNIFE_LATCH_POLARITY == spActiveHigh)
        ? (us <= KNIFE_SWITCH_LOW_THRESHOLD_US)
        : (us >= KNIFE_SWITCH_HIGH_THRESHOLD_US);
}







static struct
{
    int servoPos;          // where the sweep has actually got to
    int servoTargetPos;    // where it is heading
    uint32_t servoLastStepMs;
    bool safeStartDone;    // latch has been seen firmly OFF since boot/link loss
    uint32_t onSinceMs;    // 0 unless the latch is currently reading ON
    bool cutting;          // the latch has fired and the blade is out
    uint32_t cutStartMs;
} g_Knife;

// Converts a blade angle (0-180) to a raw PWM pulse width in microseconds.
static int knifeServoPosToUs(int posDeg)
{
    return KNIFE_SERVO_PULSE_MIN_US + (int)lroundf((float)posDeg * (KNIFE_SERVO_PULSE_MAX_US - KNIFE_SERVO_PULSE_MIN_US) / KNIFE_SERVO_PULSE_RANGE_DEG);
}

// Non-blocking sweep: advances servoPos by 1 degree toward servoTargetPos, at
// most once per KNIFE_SERVO_STEP_DELAY_MS, and only writes the PWM output
// when the whole-degree position actually changes (servoSetUs reconfigures
// the timer on every call).
static void knifeStepServo(uint32_t now)
{
    if (g_Knife.servoPos == g_Knife.servoTargetPos)
        return;
    if (now - g_Knife.servoLastStepMs < KNIFE_SERVO_STEP_DELAY_MS)
        return;
    g_Knife.servoLastStepMs = now;
    g_Knife.servoPos += (g_Knife.servoTargetPos > g_Knife.servoPos) ? 1 : -1;
    servoSetUs(AUX_SERVO_INDEX, knifeServoPosToUs(g_Knife.servoPos));
}

bool knifeIsCutting()
{
    // Blade out or heading out -- not merely "the latch has fired". The two
    // differ after the stall guard has pulled the blade home with the latch
    // still on, and it is the blade's position that is worth reporting.
    return KNIFE_ENABLED && g_Knife.cutting && g_Knife.servoTargetPos != KNIFE_REST_POS;
}

const char *knifeGetState()
{
    // OFF rather than SAFE when the arm has the servo: SAFE means "armed but
    // interlocked", which would read as a knife that is fitted and merely
    // waiting, and send someone looking for a switch fault that isn't there.
    if (!KNIFE_ENABLED)
        return "OFF";
    if (!g_Knife.safeStartDone)
        return "SAFE";
    if (g_Knife.cutting)
        return (g_Knife.servoTargetPos != KNIFE_REST_POS) ? "CUT" : "STALL";
    return "ARMED";
}

int knifeGetLatchUs()
{
    // Not merely unread but deliberately not read: with the knife off, the
    // latch channel is not part of the decision, so reporting a live value
    // for it would imply it still did something.
    return KNIFE_ENABLED ? crsf.getChannel(CH_KNIFE) : 0;
}

unsigned int knifeGetChannel()
{
    return KNIFE_ENABLED ? CH_KNIFE : CH_NONE;
}

void knifeUpdate()
{
    if (!KNIFE_ENABLED)
        return;

    const uint32_t now = millis();
    const int us = crsf.getChannel(CH_KNIFE);
    const bool valid = crsf.isLinkUp()
        && us >= KNIFE_CHANNEL_VALID_MIN_US && us <= KNIFE_CHANNEL_VALID_MAX_US;

    if (!valid)
    {
        // No trustworthy reading of the latch -- link down, or channel data
        // that is not a switch position. Park the blade rather than leaving
        // it driven out with nothing controlling it (a stalled servo on a
        // lost link has no way of ever being released), and require the latch
        // to be seen OFF again before it can fire, so a dropout with the
        // latch left on does not cut the moment the link returns.
        if (g_Knife.cutting)
            consolePrintln("Knife: no valid link/channel - returning to rest");
        g_Knife.safeStartDone = false;
        g_Knife.onSinceMs = 0;
        g_Knife.cutting = false;
        g_Knife.servoTargetPos = KNIFE_REST_POS;
    }
    else if (knifeLatchSaysSafe(us))
    {
        // Latch off: blade home, and the safe-start condition is now met.
        if (g_Knife.cutting)
            consolePrintln("Knife: latch off - returning to rest");
        g_Knife.safeStartDone = true;
        g_Knife.onSinceMs = 0;
        g_Knife.cutting = false;
        g_Knife.servoTargetPos = KNIFE_REST_POS;
    }
    else if (knifeLatchSaysFire(us) && g_Knife.safeStartDone)
    {
        if (g_Knife.onSinceMs == 0)
            g_Knife.onSinceMs = now;

        if (!g_Knife.cutting && now - g_Knife.onSinceMs >= KNIFE_CONFIRM_MS)
        {
            consolePrintln("Knife: latch on - cutting");
            g_Knife.cutting = true;
            g_Knife.cutStartMs = now;
            g_Knife.servoTargetPos = KNIFE_CUT_POS;
        }

        // Stall guard, see KNIFE_MAX_CUT_MS. The latch is still on, so the
        // cutting flag stays set and the stroke is not repeated -- the latch
        // has to be cycled off and on for another go.
        if (g_Knife.cutting && KNIFE_MAX_CUT_MS != 0
            && g_Knife.servoTargetPos != KNIFE_REST_POS
            && now - g_Knife.cutStartMs >= KNIFE_MAX_CUT_MS)
        {
            consolePrintln("Knife: cut time elapsed - returning to rest");
            g_Knife.servoTargetPos = KNIFE_REST_POS;
        }
    }
    else
    {
        // Mid-travel, or the latch was already on at boot/link-up and the
        // safe start has not been satisfied yet. Hold position and keep the
        // confirm timer from counting anything.
        g_Knife.onSinceMs = 0;
    }

    knifeStepServo(now);
}

void knifeSetup()
{
    // flipSetup() drives the servo home instead when the arm is selected, and
    // outputsSetup() does it under asfNone. Returning before the servoSetUs()
    // at the end is the point of this check -- writing that pin here would
    // fight whichever module actually owns it.
    if (!KNIFE_ENABLED)
        return;

    g_Knife.servoPos = KNIFE_REST_POS;
    g_Knife.servoTargetPos = KNIFE_REST_POS;
    g_Knife.servoLastStepMs = millis();
    // The latch may well be on at power-up. Nothing fires until it has been
    // seen firmly off at least once.
    g_Knife.safeStartDone = false;
    g_Knife.onSinceMs = 0;
    g_Knife.cutting = false;
    g_Knife.cutStartMs = 0;

    // knifeStepServo() only writes the output when the position changes, so
    // with pos == target set above it would never fire -- drive the pin to
    // rest explicitly here instead of leaving it unset until the first cut.
    servoSetUs(AUX_SERVO_INDEX, knifeServoPosToUs(KNIFE_REST_POS));
}
