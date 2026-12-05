#include <math.h>
#include <Arduino.h>
#include "target.h"
#include "globals.h"
#include "console.h"
#include "flip.h"
#include "trigger.h"
#include "config.h"

// The warning has to finish before the thing it is warning about happens.
// Only checked when the alarm is switched on at all: with ALARM_ENABLED false
// these two describe a countdown that never runs, and the values are left
// alone rather than having to be kept consistent.
static_assert(!ALARM_ENABLED || ALARM_WARNING_MS < ALARM_SIGNAL_LOST_MS,
    "ALARM_WARNING_MS (config.h section 8) must be shorter than "
    "ALARM_SIGNAL_LOST_MS -- it is the last stretch of that countdown, not an "
    "extra delay before it. Set it to 0 to fire with no warning at all.");

// The boot lockout, in milliseconds, under a name that does not say so. A
// value of 1 is a millisecond, not a minute, and the output is then live from
// power-up while the config still reads as though it were not. Anything under
// a second is far likelier to be that mistake than a deliberate setting, so
// the build asks for it to be spelled out -- and 0, which really does mean no
// lockout, stays available.
static_assert(ARM_TIMER == 0 || ARM_TIMER >= 1000,
    "ARM_TIMER (config.h section 7) is in MILLISECONDS -- 1 is one "
    "millisecond, not one minute, and would leave the output live from "
    "power-up. Write a minute as 1UL * 60UL * 1000UL, or set exactly 0 to "
    "remove the boot lockout deliberately.");

// A car sitting still reads 1g, so a threshold at or below that is not an
// impact detector, it is an output that fires the moment the trigger arms.
// The upper bound -- what the sensor can measure at all -- is checked beside
// the range setting in flip.cpp, which is where that number is known.
static_assert(!IMPACT_ENABLED || IMPACT_THRESHOLD_G > 1.0f,
    "IMPACT_THRESHOLD_G (config.h section 7) must be above 1.0g -- gravity "
    "alone reads 1.0g on a stationary car, so anything at or below it would "
    "fire as soon as the trigger armed.");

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
    bool bootSampleDone;     // the switches have been read at least once
    bool switchLockout;      // a switch was found up. Never cleared. See below.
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

    bool impactLatched;      // a hit was taken while armed; held until disarmed
    uint32_t impactReportMs; // last "Trigger: impact" console line, to hold a burst to one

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
    // The master switch, ahead of everything including the timekeeping. With
    // the alarm off nothing here accrues, latches or warns, and the output is
    // left entirely to the arm/fire switches -- which is what the rest of
    // triggerUpdate() does with a constant false. See ALARM_ENABLED in
    // config.h section 8; being constexpr, this folds the whole function away
    // when it is false rather than running it to reach this line.
    if (!ALARM_ENABLED)
    {
        g_Trigger.alarmWarning = false;
        return false;
    }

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

// The one way the session lockout is set. Both checks below funnel through
// here so the flag can only ever be raised, never lowered, and so a second
// check finding the same switch up does not print the line twice.
static void triggerLockOut(const char *why)
{
    if (g_Trigger.switchLockout)
        return;
    g_Trigger.switchLockout = true;
    consolePrintln(why);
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

// The two blanket interlocks. Neither belongs to a path: they are properties
// of the output itself, which is why they are tested here, in the one
// function allowed to raise the pin, rather than anywhere a request is formed.
// Nothing that wants PB5 HIGH can be written so as to miss them.
//
//   ARM_TIMER          nothing fires for the first stretch after power-up,
//                      whoever is asking. Section 7 of config.h has the
//                      reasoning; 0 removes it.
//
//   switchLockout      arm OR fire was found already ON at one of the two
//                      moments that matter -- the first frame the firmware
//                      ever sees, and the moment ARM_TIMER expires and the
//                      output becomes live. Either way part of the firing
//                      sequence was standing before anyone touched anything,
//                      which is not a firing command: it is a transmitter put
//                      away with a switch up, a switch knocked during the
//                      wait, or a board that reset on its own.
//                      Latched for the session; only a power cycle clears it.
//
// Both apply to the unattended alarm exactly as they apply to the switches.
// The alarm is meant to be undefeatable from the transmitter, not
// undefeatable full stop, and an output that must not fire must not fire.
static bool triggerOutputPermitted(uint32_t now)
{
    if (g_Trigger.switchLockout)
        return false;

    if (ARM_TIMER != 0 && now - g_Trigger.bootMs < ARM_TIMER)
        return false;

    return true;
}

// The single point where the two paths' decision meets the maximum-on timer.
// Everything that wants PB5 HIGH goes through here.
static void triggerDrivePin(uint32_t now, bool want)
{
    // Barred outright. Downgraded to "not wanted" rather than returned on, so
    // it takes the release path below and leaves the pulse timer reset and
    // ready -- an ARM_TIMER that expires mid-request then gives the first
    // firing its full length rather than the tail of one it never had.
    if (!triggerOutputPermitted(now))
        want = false;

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
        // The impact latch is released for the same reason the alarm is: the
        // hit has had its firing. Left set it would be a request that never
        // ends, and the next hit while still armed would go unanswered.
        g_Trigger.impactLatched = false;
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
    g_Trigger.bootSampleDone = false;
    g_Trigger.switchLockout = false;
    g_Trigger.linkUpLastMs = g_Trigger.bootMs;
    g_Trigger.alarmTickMs = g_Trigger.bootMs;
    g_Trigger.linkUpTotalMs = 0;
    g_Trigger.linkQualified = false;
    g_Trigger.alarmWarning = false;
    g_Trigger.alarmRefValid = false;
    g_Trigger.alarmLatched = false;
    g_Trigger.impactLatched = false;
    g_Trigger.impactReportMs = 0;
    g_Trigger.pinHighSinceMs = 0;
    g_Trigger.pulseLockedOut = false;
}

const char *triggerGetState()
{
    // Ahead of the link check: the lockout outlives any number of dropouts
    // and reconnections, and is the one thing here worth knowing about even
    // with nothing connected.
    if (g_Trigger.switchLockout)
        return "LOCKOUT";
    if (!crsf.isLinkUp()
        || !channelReadingValid(crsf.getChannel(CH_TRIGGER_ARM))
        || !channelReadingValid(crsf.getChannel(CH_TRIGGER_FIRE)))
        return "NOLINK";
    if (g_Trigger.pinHighSinceMs != 0)
        return "FIRING";
    // Reported ahead of the arm state because it outranks it: the switches
    // can be worked all the way through to armed-and-firing in here and the
    // pin will not move, so ARMED would be describing the wrong thing.
    if (ARM_TIMER != 0 && millis() - g_Trigger.bootMs < ARM_TIMER)
        return "BOOTWAIT";
    switch (g_Trigger.armState)
    {
    case tasWaitForSafeStart: return "SAFESTART";
    case tasArmed:            return "ARMED";
    default:                  return "DISARMED";
    }
}

unsigned int triggerGetArmChannel()  { return CH_TRIGGER_ARM; }
unsigned int triggerGetFireChannel() { return CH_TRIGGER_FIRE; }

// One console line per hit over IMPACT_THRESHOLD_G, whatever became of it:
// the reading, and either "firing" or the trigger state that stopped it.
// That second form is the point. Every interlock on this path holds the pin
// silently, so without it a wall that did nothing is indistinguishable from
// a sensor that never saw the wall -- and the two are fixed in completely
// different places. BOOTWAIT is ARM_TIMER, DISARMED and SAFESTART are the arm
// switch, NOLINK is the receiver, LOCKOUT is a switch that was up at boot.
//
// Called after triggerDrivePin() so "firing" describes the pin, not the
// intent. A crash is several samples over threshold in a row, so a burst is
// held to one line: the reading reported is the first sample's, which is
// generally the biggest anyway.
static void impactReport(uint32_t now, float peakG)
{
    if (g_Trigger.impactReportMs != 0 && now - g_Trigger.impactReportMs < 250)
        return;
    g_Trigger.impactReportMs = (now != 0) ? now : 1;

    consolePrintValue("Trigger: impact ", peakG, 1);
    if (g_Trigger.impactLatched && g_Trigger.pinHighSinceMs != 0)
    {
        consolePrintln("g - firing");
    }
    else
    {
        consolePrint("g - not fired, trigger is ");
        consolePrintln(triggerGetState());
    }
}

bool triggerAlarmWarning()
{
    return g_Trigger.alarmWarning;
}

void triggerUpdate()
{
    const uint32_t now = millis();

    // Taken every pass, ahead of anything that could return early, whether
    // or not the trigger is armed. Taking it only when armed would leave a
    // knock from ten minutes ago sitting in the peak, to fire the instant the
    // arm switch confirmed -- the impact path may only ever answer a hit that
    // happened while it was live.
    const float impactPeakG = IMPACT_ENABLED ? flipTakeImpactPeakG() : 0.0f;
    const bool impactHit = IMPACT_ENABLED && impactPeakG > IMPACT_THRESHOLD_G;

    const bool linkOk = crsf.isLinkUp();
    const int armUs = crsf.getChannel(CH_TRIGGER_ARM);
    const int fireUs = crsf.getChannel(CH_TRIGGER_FIRE);

    // "Either switch on at boot" is decided here, from the first frame that
    // carries usable positions for both of them. It cannot be decided in
    // triggerSetup(): at that point there is no link and no channel data, so
    // the earliest the switches can be read at all is the first valid frame
    // after power-up, and that is what "at boot" has to mean.
    //
    // A model switched on next to a transmitter that is already up has this
    // in hand within a second or two. One switched on with the transmitter
    // off has it the moment the transmitter arrives -- later in wall-clock
    // time, but still the first look the firmware has had, and the switches
    // have been sitting up untouched that whole time either way.
    //
    // OR, not AND. Either switch alone being up at power-up is already a
    // control that was left in the firing position by someone who then walked
    // away from it, and the fire switch alone is the worse of the two: its
    // confirm timer starts running on that first frame and never stops while
    // it stays up, so without this the next deliberate arm would fire the
    // output the instant it confirmed, with no separate pull of the trigger.
    //
    // A channel sitting in the dead band between the two thresholds reads as
    // neither ON nor OFF and does not latch this. That is not a switch that
    // has been left up; it is a switch that is not telling us anything, and
    // the RC path already refuses to act on it.
    //
    // Set once and never cleared: see triggerOutputPermitted().
    const bool switchDataUsable =
        linkOk && channelReadingValid(armUs) && channelReadingValid(fireUs);
    const bool aSwitchIsUp = switchDataUsable
        && (switchReadsOn(armUs, TRIGGER_ARM_POLARITY)
            || switchReadsOn(fireUs, TRIGGER_FIRE_POLARITY));

    if (!g_Trigger.bootSampleDone && switchDataUsable)
    {
        g_Trigger.bootSampleDone = true;
        if (aSwitchIsUp)
            triggerLockOut("Trigger: arm or fire ON at boot - output locked "
                "out for this session, power cycle to clear");
    }

    // The second look, ARM_TIMER_CHECK_MS wide, starting the moment ARM_TIMER
    // expires -- which is the moment the output stops being unconditionally
    // dead and becomes something the switches can drive.
    //
    // The boot check above cannot cover this. It samples the first frame after
    // power-up and is then finished, so a switch flicked up part way through
    // the wait passes it untouched and is sitting there, already past its
    // confirm time, at the instant the output goes live. This is the check
    // that the wait was actually spent with the switches down.
    //
    // Latches on the first ON seen anywhere in the window rather than on one
    // held for all of it. A glitched packet landing in the ON band can
    // therefore cost a power cycle -- which is the direction this feature is
    // allowed to fail in, and the only one.
    //
    // With no usable channel data across the whole window the check simply
    // does not fire. Nothing can reach the pin from the RC path without a link
    // anyway, and the boot check has not yet run in that case, so it is still
    // waiting to catch a switch that is up when one arrives.
    if (ARM_TIMER_CHECK_MS != 0 && !g_Trigger.switchLockout && aSwitchIsUp)
    {
        const uint32_t sinceBoot = now - g_Trigger.bootMs;
        if (sinceBoot >= ARM_TIMER && sinceBoot - ARM_TIMER < ARM_TIMER_CHECK_MS)
            triggerLockOut("Trigger: arm or fire ON when ARM_TIMER expired - "
                "output locked out for this session, power cycle to clear");
    }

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
        // The impact path is part of the RC path -- it needs ARMED, and ARMED
        // needs a link -- so it goes down with it, and a hit landing during
        // the dropout is not held over to fire on reconnect.
        g_Trigger.impactLatched = false;
        // The alarm still gets its say: this branch is the unattended case.
        triggerDrivePin(now, alarmActive);
        if (impactHit)
            impactReport(now, impactPeakG);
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

    // Impact firing: a hit stands in for the fire switch, and for nothing
    // else. It is only looked at in tasArmed, so everything it took to get
    // there -- safe-start, the arm confirm, a live link -- is required of it
    // by construction rather than by a second copy of the checks; and it is
    // routed through triggerDrivePin() below like every other request, so
    // ARM_TIMER and the lockout stand in front of it too. See IMPACT_ENABLED
    // in config.h section 7.
    //
    // Latched rather than momentary because the hit itself is over in a
    // sample or two, and held until the arm switch goes off: that is the
    // operator's one deliberate action to silence it, and re-arming makes it
    // live again. TRIGGER_MAX_HIGH_MS bounds it like everything else.
    if (IMPACT_ENABLED)
    {
        if (g_Trigger.armState != tasArmed)
        {
            g_Trigger.impactLatched = false;
        }
        else if (impactHit)
        {
            g_Trigger.impactLatched = true;
        }
    }
    const bool impactFire = IMPACT_ENABLED && g_Trigger.impactLatched;

    // Any path can drive the pin. They are deliberately independent: the
    // alarm must not be defeatable from the switches, and the switches must
    // keep working normally whether or not the alarm is armed. With
    // ALARM_ENABLED false alarmActive is a constant false, and with
    // IMPACT_ENABLED false so is impactFire, leaving the switch term on its
    // own.
    //
    // Every term still has to get past triggerOutputPermitted() inside
    // triggerDrivePin() -- ARM_TIMER and the boot lockout are not part of
    // this expression precisely so that they cannot be left out of it.
    triggerDrivePin(now, (g_Trigger.armState == tasArmed && (fireConfirmed || impactFire))
                         || alarmActive);
    if (impactHit)
        impactReport(now, impactPeakG);
}

#else // !DPIN_TRIGGER

void triggerSetup() {}
void triggerUpdate() {}
bool triggerAlarmWarning() { return false; }
const char *triggerGetState() { return "OFF"; }
unsigned int triggerGetArmChannel()  { return 0; }
unsigned int triggerGetFireChannel() { return 0; }

#endif
