#include <math.h>
#include <Arduino.h>
#include "target.h"
#include "globals.h"
#include "console.h"
#include "flip.h"
#include "trigger.h"
#include "config.h"

// The warning has to finish before the thing it is warning about happens.
static_assert(ALARM_WARNING_MS < ALARM_SIGNAL_LOST_MS,
    "ALARM_WARNING_MS (config.h section 8) must be shorter than "
    "ALARM_SIGNAL_LOST_MS -- it is the last stretch of that countdown, not an "
    "extra delay before it. Set it to 0 to fire with no warning at all.");

// If DPIN_TRIGGER isn't defined for this target, compile the feature out
// entirely rather than guessing a pin -- see target.h.
#ifdef DPIN_TRIGGER

// The switch reading, resolved to intent rather than to a voltage. Both can
// be false at once -- that is the dead band, and it deliberately means
// neither, which is what a channel stuck at mid-travel reads as.
static bool switchReadsOn(int us, eSwitchPolarity polarity)
{
    return (polarity == spActiveHigh)
        ? (us >= TRIGGER_SWITCH_HIGH_THRESHOLD_US)
        : (us <= TRIGGER_SWITCH_LOW_THRESHOLD_US);
}

static bool switchReadsOff(int us, eSwitchPolarity polarity)
{
    return (polarity == spActiveHigh)
        ? (us <= TRIGGER_SWITCH_LOW_THRESHOLD_US)
        : (us >= TRIGGER_SWITCH_HIGH_THRESHOLD_US);
}





enum TriggerArmState
{
    // Boot, or just (re)connected -- refuse to arm until the arm switch is
    // positively observed OFF first. Without this, a transmitter that
    // powers up (or a link that re-establishes after a dropout) with the
    // arm switch already flipped on could arm -- and if the fire switch is
    // also already on, fire -- with no deliberate action in between.
    tasWaitForSafeStart,
    tasDisarmed,
    tasArmed,
};

static struct
{
    TriggerArmState armState;
    uint32_t armOnSinceMs;   // 0 unless the arm channel is currently reading ON
    uint32_t armOffSinceMs;  // 0 unless the arm channel is currently reading OFF
    uint32_t fireOnSinceMs;  // 0 unless the fire channel is currently reading ON

    uint32_t bootMs;         // millis() at triggerSetup(), for the boot delay
    uint32_t linkUpLastMs;   // last time the link was up, or boot if never
    uint32_t alarmTickMs;    // previous alarmUpdate() call, for measuring link-up time
    uint32_t linkUpTotalMs;  // total time the link has been up since boot
    bool linkQualified;      // ...and that total has passed ALARM_LINK_QUALIFY_MS
    bool alarmWarning;       // the pre-alarm steering sweep is currently called for
    bool alarmRefValid;      // an unattended reference pose has been captured
    float alarmRefPitchDeg;
    float alarmRefRollDeg;
    float alarmRefTiltDeg;
    bool alarmLatched;       // stays set once fired, until the owner returns

    uint32_t pinHighSinceMs; // 0 unless a firing is currently in progress
    bool pulseLockedOut;     // max-on time used up; wait for the source to let go
} g_Trigger;

// Shortest angle between two headings, so a reading that wraps between +180
// and -180 reads as the couple of degrees it really is rather than 360.
static float angleDeltaDeg(float a, float b)
{
    const float d = fmodf(fabsf(a - b), 360.0f);
    return (d > 180.0f) ? (360.0f - d) : d;
}

// Returns true while the unattended alarm is calling for PB5 HIGH.
static bool alarmUpdate(uint32_t now, bool linkOk)
{
    // Total link-up time since boot, measured first so it accrues in every
    // state -- including during the boot grace period below, since time spent
    // bound is time spent bound whenever it happened. Stops accumulating once
    // qualified: the total is only ever compared against one threshold, and
    // letting it run would wrap it after ~49 days of uptime.
    const uint32_t sinceTick = now - g_Trigger.alarmTickMs;
    g_Trigger.alarmTickMs = now;
    if (linkOk && !g_Trigger.linkQualified)
    {
        g_Trigger.linkUpTotalMs += sinceTick;
        if (g_Trigger.linkUpTotalMs >= ALARM_LINK_QUALIFY_MS)
        {
            g_Trigger.linkQualified = true;
            consolePrintln("Alarm: link qualified - alarm will arm if the link is lost");
        }
    }

    g_Trigger.alarmWarning = false;

    // Startup grace period -- nothing can fire, and nothing is remembered.
    if (now - g_Trigger.bootMs < ALARM_BOOT_DELAY_MS)
    {
        g_Trigger.linkUpLastMs = now;
        g_Trigger.alarmRefValid = false;
        g_Trigger.alarmLatched = false;
        return false;
    }

    if (linkOk)
    {
        // The transmitter is on and in range, so someone is with the car.
        // Disarm, clear any latched alarm (this is how the owner silences
        // it -- switch the transmitter back on), and drop the reference pose
        // so that whatever position the car is left in when the link next
        // drops becomes the new baseline.
        g_Trigger.linkUpLastMs = now;
        g_Trigger.alarmRefValid = false;
        g_Trigger.alarmLatched = false;
        return false;
    }

    // --- No link from here on ---

    // But not necessarily unattended. A car that has never had a working link
    // for long enough to have been driven has not been left anywhere: it has
    // just been switched on next to a transmitter that is off, or has failed
    // to bind. Both look exactly like this branch, and neither is something to
    // alarm about, so nothing below runs until the car has earned it.
    //
    // This returns before alarmLatched can be set, so it gates the movement
    // check and the warning sweep as well as the signal-loss timer.
    if (!g_Trigger.linkQualified)
        return false;

    const uint32_t downMs = now - g_Trigger.linkUpLastMs;

    if (downMs >= ALARM_SIGNAL_LOST_MS)
        g_Trigger.alarmLatched = true;

    // Last-chance warning: sweep the steering for ALARM_WARNING_MS before the
    // signal-loss deadline. Not raised once the alarm has actually latched --
    // by then the warning has nothing left to warn about, and the wheels are
    // wanted back at centre rather than sawing away underneath a car that is
    // already sounding.
    //
    // The !alarmLatched test is what covers the movement check firing first.
    // That path latches on its own schedule, so without it a car picked up at
    // 20 seconds would alarm immediately and then, at 50 seconds, start
    // waving its wheels about to warn of an alarm that was already going.
    else if (ALARM_WARNING_MS != 0 && !g_Trigger.alarmLatched
          && downMs + ALARM_WARNING_MS >= ALARM_SIGNAL_LOST_MS)
        g_Trigger.alarmWarning = true;

    // Movement checking waits for the car to settle after the link drops.
    // Nothing is captured before then either -- a reference taken from a
    // still-moving car is worse than no reference at all.
    if (downMs < ALARM_MOTION_ARM_DELAY_MS)
        return g_Trigger.alarmLatched;

    float pitchDeg, rollDeg, tiltDeg;
    if (flipGetOrientation(pitchDeg, rollDeg, tiltDeg))
    {
        if (!g_Trigger.alarmRefValid)
        {
            // First good reading since the link dropped: this is the pose the
            // car was left in, and everything afterwards is measured from it.
            g_Trigger.alarmRefPitchDeg = pitchDeg;
            g_Trigger.alarmRefRollDeg = rollDeg;
            g_Trigger.alarmRefTiltDeg = tiltDeg;
            g_Trigger.alarmRefValid = true;
        }
        else if (angleDeltaDeg(pitchDeg, g_Trigger.alarmRefPitchDeg) > ALARM_MOVEMENT_DEG
              || angleDeltaDeg(rollDeg, g_Trigger.alarmRefRollDeg) > ALARM_MOVEMENT_DEG
              || angleDeltaDeg(tiltDeg, g_Trigger.alarmRefTiltDeg) > ALARM_MOVEMENT_DEG)
        {
            g_Trigger.alarmLatched = true;
        }
    }
    // A sensor that has gone unusable leaves the reference alone rather than
    // re-capturing from bad data, so the baseline survives a dropout intact.

    return g_Trigger.alarmLatched;
}

// Called when the output's maximum-on time runs out. Puts the alarm back into
// the state it was in before it fired, watching the link and the orientation
// exactly as it was, so one firing costs nothing permanently:
//
//   alarmLatched  - cleared, so the output is released and can re-arm.
//   alarmRefValid - dropped, so the movement baseline is re-taken from
//                   wherever the car has ended up. Without this a car that
//                   was moved and left in a new position sits permanently
//                   past the threshold and could never re-arm.
//   linkUpLastMs  - restarted, so the signal-loss countdown begins again from
//                   here. This is what makes the link check keep working: the
//                   "no link" condition never goes away on its own, so
//                   without restarting the clock the first firing would be
//                   the only one until the transmitter came back.
//
// Restarting linkUpLastMs also re-applies ALARM_MOTION_ARM_DELAY_MS, which
// gives the car a moment to settle before the movement check goes live again.
static void alarmRestoreMonitoring(uint32_t now)
{
    g_Trigger.alarmLatched = false;
    g_Trigger.alarmRefValid = false;
    g_Trigger.linkUpLastMs = now;
}

static bool channelReadingValid(int us)
{
    return us >= TRIGGER_CHANNEL_VALID_MIN_US && us <= TRIGGER_CHANNEL_VALID_MAX_US;
}

// The only place in this file allowed to write DPIN_TRIGGER. Always called
// with the freshly recomputed decision -- the pin state is never trusted or
// left as-is between calls.
static void triggerSetPin(bool high)
{
    digitalWrite(DPIN_TRIGGER, high ? HIGH : LOW);
}

// The single point where the two paths' decision meets the maximum-on timer.
// Everything that wants PB5 HIGH goes through here.
static void triggerDrivePin(uint32_t now, bool want)
{
    if (!want)
    {
        // Nothing is asking for the output any more. End the firing and
        // re-arm, so the next request starts a fresh full-length pulse.
        g_Trigger.pinHighSinceMs = 0;
        g_Trigger.pulseLockedOut = false;
        triggerSetPin(false);
        return;
    }

    // Still being asked for, but this firing has already had its time. Hold
    // the output low until the request goes away -- re-firing on a request
    // that never stopped would just be a 30s square wave.
    if (g_Trigger.pulseLockedOut)
    {
        triggerSetPin(false);
        return;
    }

    if (g_Trigger.pinHighSinceMs == 0)
        g_Trigger.pinHighSinceMs = (now != 0) ? now : 1; // 0 marks "not firing"

    if (TRIGGER_MAX_HIGH_MS != 0 && now - g_Trigger.pinHighSinceMs >= TRIGGER_MAX_HIGH_MS)
    {
        g_Trigger.pulseLockedOut = true;
        g_Trigger.pinHighSinceMs = 0;
        triggerSetPin(false);
        alarmRestoreMonitoring(now);
        return;
    }

    triggerSetPin(true);
}

void triggerSetup()
{
    // Force the pin to a driven LOW before touching anything else. Note
    // this can only cover the window from here onward -- the pin is an
    // undriven floating input for the brief period between physical
    // power-on/reset and this line running, which firmware cannot control.
    // If the driven mechanism can react to a floating pin, add an external
    // hardware pull-down resistor on PB5 as well; this firmware-side
    // interlock is not a substitute for that.
    pinMode(DPIN_TRIGGER, OUTPUT);
    digitalWrite(DPIN_TRIGGER, LOW);

    g_Trigger.armState = tasWaitForSafeStart;
    g_Trigger.armOnSinceMs = 0;
    g_Trigger.armOffSinceMs = 0;
    g_Trigger.fireOnSinceMs = 0;

    g_Trigger.bootMs = millis();
    g_Trigger.linkUpLastMs = g_Trigger.bootMs;
    g_Trigger.alarmTickMs = g_Trigger.bootMs;
    g_Trigger.linkUpTotalMs = 0;
    g_Trigger.linkQualified = false;
    g_Trigger.alarmWarning = false;
    g_Trigger.alarmRefValid = false;
    g_Trigger.alarmLatched = false;
    g_Trigger.pinHighSinceMs = 0;
    g_Trigger.pulseLockedOut = false;
}

const char *triggerGetState()
{
    if (!crsf.isLinkUp()
        || !channelReadingValid(crsf.getChannel(CH_TRIGGER_ARM))
        || !channelReadingValid(crsf.getChannel(CH_TRIGGER_FIRE)))
        return "NOLINK";
    if (g_Trigger.pinHighSinceMs != 0)
        return "FIRING";
    switch (g_Trigger.armState)
    {
    case tasWaitForSafeStart: return "SAFESTART";
    case tasArmed:            return "ARMED";
    default:                  return "DISARMED";
    }
}

unsigned int triggerGetArmChannel()  { return CH_TRIGGER_ARM; }
unsigned int triggerGetFireChannel() { return CH_TRIGGER_FIRE; }

bool triggerAlarmWarning()
{
    return g_Trigger.alarmWarning;
}

void triggerUpdate()
{
    const uint32_t now = millis();

    const bool linkOk = crsf.isLinkUp();
    const int armUs = crsf.getChannel(CH_TRIGGER_ARM);
    const int fireUs = crsf.getChannel(CH_TRIGGER_FIRE);

    // Runs before the link check below, because the alarm's whole job starts
    // exactly where the RC path gives up: with no link at all.
    const bool wasWarning = g_Trigger.alarmWarning;
    const bool alarmActive = alarmUpdate(now, linkOk);
    if (g_Trigger.alarmWarning != wasWarning)
        consolePrintln(g_Trigger.alarmWarning
            ? "Alarm: no link - warning sweep, alarm imminent"
            : "Alarm: warning over");

    if (!linkOk || !channelReadingValid(armUs) || !channelReadingValid(fireUs))
    {
        // No trustworthy data. Full reset of the *RC* path, including the
        // safe-start interlock, so a reconnect requires seeing the arm switch
        // sit OFF again before anything can re-arm -- it doesn't pick back up
        // in whatever state it was in before the link dropped.
        g_Trigger.armState = tasWaitForSafeStart;
        g_Trigger.armOnSinceMs = 0;
        g_Trigger.armOffSinceMs = 0;
        g_Trigger.fireOnSinceMs = 0;
        // The alarm still gets its say: this branch is the unattended case.
        triggerDrivePin(now, alarmActive);
        return;
    }

    const bool armSwitchOn = switchReadsOn(armUs, TRIGGER_ARM_POLARITY);
    const bool armSwitchOff = switchReadsOff(armUs, TRIGGER_ARM_POLARITY);
    const bool fireSwitchOn = switchReadsOn(fireUs, TRIGGER_FIRE_POLARITY);

    g_Trigger.armOnSinceMs = armSwitchOn ? (g_Trigger.armOnSinceMs ? g_Trigger.armOnSinceMs : now) : 0;
    g_Trigger.armOffSinceMs = armSwitchOff ? (g_Trigger.armOffSinceMs ? g_Trigger.armOffSinceMs : now) : 0;
    g_Trigger.fireOnSinceMs = fireSwitchOn ? (g_Trigger.fireOnSinceMs ? g_Trigger.fireOnSinceMs : now) : 0;

    switch (g_Trigger.armState)
    {
    case tasWaitForSafeStart:
        if (g_Trigger.armOffSinceMs != 0 && now - g_Trigger.armOffSinceMs >= TRIGGER_CONFIRM_MS)
            g_Trigger.armState = tasDisarmed;
        break;

    case tasDisarmed:
        if (g_Trigger.armOnSinceMs != 0 && now - g_Trigger.armOnSinceMs >= TRIGGER_CONFIRM_MS)
            g_Trigger.armState = tasArmed;
        break;

    case tasArmed:
        // Instant disarm the moment the arm switch isn't firmly ON --
        // no debounce on the way down.
        if (!armSwitchOn)
            g_Trigger.armState = tasDisarmed;
        break;
    }

    const bool fireConfirmed = g_Trigger.fireOnSinceMs != 0
        && now - g_Trigger.fireOnSinceMs >= TRIGGER_CONFIRM_MS;

    // Either path can drive the pin. They are deliberately independent: the
    // alarm must not be defeatable from the switches, and the switches must
    // keep working normally whether or not the alarm is armed.
    triggerDrivePin(now, (g_Trigger.armState == tasArmed && fireConfirmed) || alarmActive);
}

#else // !DPIN_TRIGGER

void triggerSetup() {}
void triggerUpdate() {}
bool triggerAlarmWarning() { return false; }
const char *triggerGetState() { return "OFF"; }
unsigned int triggerGetArmChannel()  { return 0; }
unsigned int triggerGetFireChannel() { return 0; }

#endif
