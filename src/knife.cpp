#include <Arduino.h>
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "knife.h"
#include "config.h"
#include "modes.h"
#include "flip.h"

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







// Where a proportional input is currently sitting, in terms of the two ends.
// Held as state because leaving an end needs more movement than reaching it
// did -- see KNIFE_ENDPOINT_HYSTERESIS_US.
enum KnifeEnd { keNone, keRest, keCut };

static struct
{
    KnifeEnd endHeld;      // which end the pot is being treated as at
    int servoPos;          // where the sweep has actually got to
    int servoTargetPos;    // where it is heading
    uint32_t servoLastStepMs;
    bool safeStartDone;    // latch has been seen firmly OFF since boot/link loss
    uint32_t onSinceMs;    // 0 unless the latch is currently reading ON
    bool cutting;          // the latch has fired and the blade is out
    uint32_t cutStartMs;
    // kcProportional only: the stall guard has pulled the blade home while
    // the pot is still asking for the end. Without this the next pass would
    // simply follow the pot straight back out and the two would fight.
    bool cutTimedOut;
} g_Knife;

// Which end of the pot's travel means "blade out". Polarity is applied here
// so that everything below can talk about distance from an end without
// caring which way round the pot is wired.
static int knifeFireEndUs()
{
    return (KNIFE_LATCH_POLARITY == spActiveHigh) ? KNIFE_INPUT_MAX_US
                                                  : KNIFE_INPUT_MIN_US;
}

static int knifeRestEndUs()
{
    return (KNIFE_LATCH_POLARITY == spActiveHigh) ? KNIFE_INPUT_MIN_US
                                                  : KNIFE_INPUT_MAX_US;
}

// Updates which end the input is being held at, applying the hysteresis.
// Reaching an end takes KNIFE_ENDPOINT_BAND_US; leaving it takes that plus
// KNIFE_ENDPOINT_HYSTERESIS_US, so the boundary itself is not a place the
// output can flicker around.
static void knifeUpdateEnd(int us)
{
    const int fromFire = abs(us - knifeFireEndUs());
    const int fromRest = abs(us - knifeRestEndUs());
    const int leave = KNIFE_ENDPOINT_BAND_US + KNIFE_ENDPOINT_HYSTERESIS_US;

    switch (g_Knife.endHeld)
    {
    case keCut:
        if (fromFire > leave)
            g_Knife.endHeld = keNone;
        break;
    case keRest:
        if (fromRest > leave)
            g_Knife.endHeld = keNone;
        break;
    default:
        if (fromFire <= KNIFE_ENDPOINT_BAND_US)
            g_Knife.endHeld = keCut;
        else if (fromRest <= KNIFE_ENDPOINT_BAND_US)
            g_Knife.endHeld = keRest;
        break;
    }
}

// The blade position the pot is asking for, between the same two ends the
// latch mode uses. Returns KNIFE_REST_POS/KNIFE_CUT_POS exactly while an end
// is held, so the servo reaches its stops rather than stopping a degree short.
static int knifeProportionalPos(int us)
{
    if (g_Knife.endHeld == keCut)
        return KNIFE_CUT_POS;
    if (g_Knife.endHeld == keRest)
        return KNIFE_REST_POS;

    const int rest = knifeRestEndUs();
    const int fire = knifeFireEndUs();
    const int travel = fire - rest;            // signed: polarity is in here
    if (travel == 0)
        return KNIFE_REST_POS;

    float f = (float)(us - rest) / (float)travel;
    if (f < 0.0f)
        f = 0.0f;
    else if (f > 1.0f)
        f = 1.0f;
    return KNIFE_REST_POS
        + (int)lroundf(f * (float)(KNIFE_CUT_POS - KNIFE_REST_POS));
}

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
    // kcProportional sits between the ends for most of its travel, which is
    // neither armed-and-waiting nor cutting. Reporting ARMED there would
    // suggest a blade at home when it is half out.
    if (KNIFE_CONTROL_MODE == kcProportional
        && g_Knife.servoTargetPos != KNIFE_REST_POS)
        return "PROP";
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

int knifeGetPositionDeg()
{
    return KNIFE_ENABLED ? g_Knife.servoPos : 0;
}

void knifeUpdate()
{
    if (!KNIFE_ENABLED)
        return;

    const uint32_t now = millis();
    const int us = crsf.getChannel(CH_KNIFE);
    // The same band in both modes: outside it the reading is not a control
    // position at all, whether it was meant to be a switch or a pot.
    const bool valid = crsf.isLinkUp()
        && us >= KNIFE_CHANNEL_VALID_MIN_US && us <= KNIFE_CHANNEL_VALID_MAX_US;

    // The orientation sensor as a second way to fire the blade, when
    // CH_AUX_TRIGGER allows it. flipIsOverturned() is false whenever the
    // sensor is unhealthy, so a dead IMU cannot fire the knife -- it reads
    // as "not overturned", which is the safe answer and the same one the
    // flip recovery acts on.
    const bool gyroSaysFire = auxTriggerAllowsGyro() && flipIsOverturned();

    // The latch only counts while the selector permits it. In atGyro the
    // blade is automatic and the switch does nothing, which is the whole
    // point of that position.
    const bool switchSaysFire = auxTriggerAllowsSwitch()
        && knifeLatchSaysFire(us) && g_Knife.safeStartDone;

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
        g_Knife.cutTimedOut = false;
        g_Knife.endHeld = keNone;
        g_Knife.servoTargetPos = KNIFE_REST_POS;
    }
    else if (KNIFE_CONTROL_MODE == kcProportional)
    {
        knifeUpdateEnd(us);

        // Leaving the fully-out end clears the stall guard, so the blade can
        // be sent out again by bringing the pot back and taking it out once
        // more -- the same "cycle it" recovery the latch mode has.
        if (g_Knife.endHeld != keCut)
            g_Knife.cutTimedOut = false;

        if (!g_Knife.safeStartDone)
        {
            // The pot has not been seen at rest since power-up or since the
            // link returned. A car switched on with it left mid-travel would
            // otherwise drive the blade out the moment the link came up.
            if (g_Knife.endHeld == keRest)
            {
                g_Knife.safeStartDone = true;
                consolePrintln("Knife: pot at rest - now following it");
            }
            g_Knife.cutting = false;
            g_Knife.servoTargetPos = KNIFE_REST_POS;
        }
        else if (gyroSaysFire)
        {
            // The sensor overrides the pot and takes the blade fully out;
            // the pot cannot hold it back while the car is over.
            if (!g_Knife.cutting)
            {
                consolePrintln("Knife: car overturned - cutting");
                g_Knife.cutStartMs = now;
            }
            g_Knife.cutting = true;
            g_Knife.servoTargetPos = KNIFE_CUT_POS;
        }
        else if (!auxTriggerAllowsSwitch())
        {
            // atGyro: the blade is automatic and the pot does nothing.
            g_Knife.cutting = false;
            g_Knife.servoTargetPos = KNIFE_REST_POS;
        }
        else
        {
            int want = knifeProportionalPos(us);
            if (want == KNIFE_CUT_POS && g_Knife.cutTimedOut)
                want = KNIFE_REST_POS;

            // "Cutting" means held against the stop, which is the only
            // position where the servo can stall. An intermediate position
            // is an ordinary thing to ask a pot for and is not timed.
            const bool atStop = (want == KNIFE_CUT_POS);
            if (atStop && !g_Knife.cutting)
                g_Knife.cutStartMs = now;
            g_Knife.cutting = atStop;
            g_Knife.servoTargetPos = want;
        }

        if (g_Knife.cutting && KNIFE_MAX_CUT_MS != 0
            && g_Knife.servoTargetPos == KNIFE_CUT_POS
            && now - g_Knife.cutStartMs >= KNIFE_MAX_CUT_MS)
        {
            consolePrintln("Knife: held at full travel too long - returning to rest");
            g_Knife.cutTimedOut = true;
            g_Knife.servoTargetPos = KNIFE_REST_POS;
        }
    }
    else if (knifeLatchSaysSafe(us) && !gyroSaysFire)
    {
        // Latch off: blade home, and the safe-start condition is now met.
        // Not while the sensor is calling for the blade, though -- a latch
        // sitting off is the normal state in atGyro and must not drag the
        // blade back in while the car is still over.
        if (g_Knife.cutting)
            consolePrintln("Knife: latch off - returning to rest");
        g_Knife.safeStartDone = true;
        g_Knife.onSinceMs = 0;
        g_Knife.cutting = false;
        g_Knife.servoTargetPos = KNIFE_REST_POS;
    }
    else if (switchSaysFire || gyroSaysFire)
    {
        if (g_Knife.onSinceMs == 0)
            g_Knife.onSinceMs = now;

        // The sensor's own sustained-tilt test has already run by the time
        // flipIsOverturned() is true, so a gyro call does not wait out
        // KNIFE_CONFIRM_MS as well -- that delay is there to reject a
        // glitched switch reading, and there is no switch in this path.
        const bool confirmed = gyroSaysFire
            || now - g_Knife.onSinceMs >= KNIFE_CONFIRM_MS;
        if (!g_Knife.cutting && confirmed)
        {
            consolePrintln(gyroSaysFire ? "Knife: car overturned - cutting"
                                        : "Knife: latch on - cutting");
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
