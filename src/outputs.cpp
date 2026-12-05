#include <Arduino.h>
#include "config.h"
#include "target.h"
#include "globals.h"
#include "console.h"
#include "modes.h"
#include "sleepmode.h"
#include "flip.h"
#include "knife.h"
#include "outputs.h"

// Define the pins used to output servo PWM, must use hardware PWM, and change
// HardwareTimer targets below if the timers change. The pins themselves come
// from OUTPUT_PIN_MAP in target.h, since they follow the board.
constexpr PinName OUTPUT_PINS[] = { OUTPUT_PIN_MAP };

// NUM_OUTPUTS is set in config.h but the pins are per board in target.h, and
// the two are not the same question: config.h says how many outputs this
// firmware drives, target.h lists how many the board physically has. A board
// with more pins than the car uses is fine -- this drives the first
// NUM_OUTPUTS of its list, in the order the indices in config.h give, and the
// rest are simply never written and stay in their power-on state.
//
// So the array is sized from the pin map and only the constraint that
// actually matters is enforced: the board must have at least as many pins as
// the firmware wants to drive. Sizing it as [NUM_OUTPUTS] instead reported a
// board with spare pins as "too many initializers for 'const PinName [3]'"
// pointing at this line, which names neither of the two files involved.
static_assert(sizeof(OUTPUT_PINS) / sizeof(OUTPUT_PINS[0]) >= NUM_OUTPUTS,
    "NUM_OUTPUTS (config.h section 5) is larger than the number of pins in "
    "OUTPUT_PIN_MAP (target.h) for this build environment. Either lower "
    "NUM_OUTPUTS and the output indices beside it, or add pins to this "
    "board's OUTPUT_PIN_MAP.");

// True when a feature owns the aux servo output outright, i.e. drives it from
// its own state machine rather than through the RC mixing and failsafe here.
// Both the knife (knife.cpp) and flip recovery (flip.cpp) do; they track where
// they have swept the servo to and only write the pin when that changes, so a
// write from this file would both jerk the servo away from where its owner
// left it and desync that tracked position from the real output. Under
// asfNone nobody owns it and it goes through the normal paths below, which is
// what parks it at its OUTPUT_FAILSAFE entry.
constexpr bool AUX_SERVO_IS_OWNED = (AUX_SERVO_FUNCTION != asfNone);

// Which input channel drives each output. The numbers come from the channel
// assignment block in include/config.h; a negative one there inverts the
// signal (+100% becomes -100%). Steering direction is not set here either --
// STEERING_DIRECTION, also in config.h, is applied on top of this in
// packetChannels().
//
// A function rather than the array this used to be, so the aux servo can
// return CH_NONE rather than carrying a channel number that is never read.
// That output does not go through this mixing at all -- whichever module owns
// it reads its own channel and drives the servo directly -- and CH_NONE is
// rejected by the caller rather than being looked up.
static int outputMappedChannel(unsigned int out)
{
    switch (out)
    {
    case THROTTLE_OUTPUT_INDEX: return CH_THROTTLE;
    case STEERING_OUTPUT_INDEX: return CH_STEERING;
    default:                    return CH_NONE;
    }
}

static int g_OutputsUs[NUM_OUTPUTS];
static uint32_t s_ledToggleAt;
static bool s_ledState;

// Fixed-point denominator for the 0..1 progress fraction through a ramp.
constexpr int32_t THROTTLE_RAMP_SCALE = 1024;

static struct
{
    int targetUs;           // what the RC stick (or failsafe) is asking for
    int32_t currentMilliUs; // where the output actually is, in microseconds * 1000
    // The current ramp leg. Position is computed from these rather than
    // accumulated step by step, so a slow or stalled loop iteration resumes
    // at the correct place instead of falling behind or lurching to catch up.
    int32_t rampFromMilliUs;
    int32_t rampToMilliUs;
    uint32_t rampStartMs;
    uint32_t rampDurationMs;      // 0 when no ramp is in progress
    // Which way the car was last actually driven, and since when the output
    // has been sitting at neutral. Together these decide whether a reverse
    // request has had the settled neutral an ESC needs before it will accept
    // one -- see the note above the hold in throttleUpdate().
    int8_t lastDriveSign;         // +1 forward, -1 reverse, 0 not yet driven
    uint32_t neutralSinceMs;      // 0 when the output is not at neutral
    uint32_t neutralDwellUntilMs; // 0 when not holding neutral for a reversal
    // Whether the "commands have stopped" line has already been printed for
    // this episode, so a dropout logs once rather than every loop pass.
    bool staleReported;

    // Flight recorder for the one fault worth catching: throttle the driver
    // did not ask for.
    //
    // The console monitor prints twice a second, so a surge lasting a few
    // hundred milliseconds can fall entirely between two lines -- which is
    // exactly what "the car moved but the monitor showed nothing" means, and
    // why watching the monitor cannot settle it. This holds the furthest the
    // output ever went, with what the firmware believed it had been told at
    // that instant, so the event is still there to read afterwards.
    int peakOutUs;        // furthest from neutral the output has been
    int peakTargetUs;     // the ramp's target at that moment
    int peakChannelUs;    // the raw throttle channel at that moment
    uint32_t peakAgeMs;   // how stale the channel data was at that moment
    uint32_t peakAtMs;    // when it happened
} s_Throttle;

// Defined below with the other recorder functions; called from every
// place that writes the throttle output, including ones above it.
static void throttleRecordPeak(int us);

// Sub-microsecond resolution is not cosmetic. At the default 1s ramp the rate
// is 0.5us per millisecond, so tracking whole microseconds against a ~1ms
// loop would truncate every single step to zero and the ramp would never
// move at all.
static int32_t throttleUsToMilli(int us) { return (int32_t)us * 1000; }
static int throttleMilliToUs(int32_t milli) { return (int)((milli + 500) / 1000); }

// How far from neutral, in milli-microseconds, the no-ramp zone extends on
// the side the given offset lies on. Forward and brake are configured
// separately because they are asked for different things -- the brake side
// especially needs to clear the ESC's neutral deadband promptly or small
// reverse inputs never reach the motor at all.
static int32_t throttleFreeZoneMilli(int32_t offsetMilli)
{
    const float pct = (offsetMilli >= 0) ? THROTTLE_RAMP_START_PCT : THROTTLE_BRAKE_RAMP_START_PCT;
    return (int32_t)((float)THROTTLE_RAMP_SPAN_US * 1000.0f * pct / 100.0f);
}

// Applies the brake ceiling to a commanded throttle value. Scales the brake
// side rather than clipping it, so full stick still commands the full
// available brake and everything in between stays proportional -- clipping
// would leave the far half of the stick travel doing nothing at all.
//
// Runs before the ramp and free zone see the value, so those still work in
// terms of what the ESC is actually being sent, and the free zone still
// clears the ESC's deadband by the amount configured.
// A band as wide as the throw leaves no throttle at all, and a band wider
// than the ramp span would also make every ramp distance negative. Both are
// silent at runtime -- the car simply never moves -- so they are refused
// here instead.
static_assert(THROTTLE_NEUTRAL_RANGE_US >= 0,
    "THROTTLE_NEUTRAL_RANGE_US (config.h section 4) cannot be negative. "
    "Use 0 to switch the neutral band off.");
static_assert(THROTTLE_NEUTRAL_RANGE_US < THROTTLE_RAMP_SPAN_US,
    "THROTTLE_NEUTRAL_RANGE_US (config.h section 4) is as wide as "
    "THROTTLE_RAMP_SPAN_US, so the whole stick throw would land inside the "
    "neutral band and the car would never move. It wants to be a few tens "
    "of microseconds -- just above the wander the channel monitor shows on "
    "CH_THROTTLE.");

// Collapses the band around neutral to exactly neutral, so stick wander and
// knocks do not reach the ramps as throttle. See THROTTLE_NEUTRAL_RANGE_US
// in config.h section 4.
//
// Runs before the brake limit and before the ramp target is set, so
// everything downstream works on a value that already means what it says: a
// stick inside the band is neutral, full stop, and the ramps are never given
// a target they would then have to carry the output to and back from.
// Scales the commanded travel for the current speed mode. See
// SPEED_MODES_ENABLED in config.h section 4.
//
// The offset from neutral is scaled rather than the value clipped, so full
// stick asks for the mode's share of the throw and everything between stays
// proportional. Clipping would leave the far part of the stick travel doing
// nothing at all, which is the same mistake throttleApplyBrakeLimit()
// avoids for the brake ceiling.
//
// Ahead of the neutral band and the brake limit: those are about what the
// ESC should be sent, and this is about what the driver asked for.
static int throttleApplySpeedMode(int us)
{
    const float scale = speedModeScale();
    if (scale >= 1.0f)
        return us;
    const int travel = us - THROTTLE_NEUTRAL_US;
    return THROTTLE_NEUTRAL_US + (int)((float)travel * scale);
}

static int throttleApplyNeutralRange(int us)
{
    if (THROTTLE_MODE == tmCalibration || THROTTLE_NEUTRAL_RANGE_US <= 0)
        return us;
    if (abs(us - THROTTLE_NEUTRAL_US) <= THROTTLE_NEUTRAL_RANGE_US)
        return THROTTLE_NEUTRAL_US;
    return us;
}

static int throttleApplyBrakeLimit(int us)
{
    if (THROTTLE_MODE == tmCalibration
        || us >= THROTTLE_NEUTRAL_US || THROTTLE_BRAKE_LIMIT_PCT >= 100.0f)
        return us;

    const int travelUs = THROTTLE_NEUTRAL_US - us; // positive, into brake/reverse
    return THROTTLE_NEUTRAL_US - (int)((float)travelUs * THROTTLE_BRAKE_LIMIT_PCT / 100.0f);
}


// Caps how far the wheels are allowed to turn, separately for each side.
//
// Scales rather than clips, for the same reason throttleApplyBrakeLimit()
// does: full stick still commands the full *available* lock and everything in
// between stays proportional. Clipping instead would leave the outer part of
// the stick travel doing nothing while the wheels sat against the stop.
//
// Runs last, after the OUTPUT_MAP sign and STEERING_DIRECTION have both been
// applied, so the two limits are attached to physical directions of the
// wheels rather than to directions of the stick. Reversing the steering does
// not carry the limits across with it.
// The limits are pulse widths the output may reach, so they have to sit on
// the correct side of centre and inside what a servo channel can express.
// Getting either backwards would otherwise steer the car the wrong way or
// amplify the stick past full lock, neither of which announces itself.
static_assert(STEERING_LIMIT_LEFT_US <= STEERING_CENTRE_US,
    "STEERING_LIMIT_LEFT_US (config.h section 3) must be at or below "
    "STEERING_CENTRE_US -- it is the far end of the travel on that side, not "
    "an amount of travel.");
static_assert(STEERING_LIMIT_RIGHT_US >= STEERING_CENTRE_US,
    "STEERING_LIMIT_RIGHT_US (config.h section 3) must be at or above "
    "STEERING_CENTRE_US -- it is the far end of the travel on that side, not "
    "an amount of travel.");
static_assert(STEERING_CENTRE_US - STEERING_LIMIT_LEFT_US <= STEERING_FULL_LOCK_US
           && STEERING_LIMIT_RIGHT_US - STEERING_CENTRE_US <= STEERING_FULL_LOCK_US,
    "A steering limit in config.h section 3 is further from STEERING_CENTRE_US "
    "than STEERING_FULL_LOCK_US. That would scale the stick up past full lock "
    "rather than limiting it; widen STEERING_FULL_LOCK_US if the servo really "
    "does travel that far.");

static int steeringApplyLimit(int us)
{
    // Measured from where the STICK rests, not from the trim. These are two
    // different numbers (see STEERING_STICK_CENTRE_US in config.h): the trim
    // says where the servo points, the stick centre says what the receiver
    // sends when nothing is being asked for. Using the trim for both made a
    // centred stick read as an off-centre input, which then scaled the trim
    // itself away again.
    const int offset = us - STEERING_STICK_CENTRE_US;
    // Above centre is one side, below is the other. Which of those is
    // physically left depends on the servo and the linkage, so if the two
    // come out mirrored on the car, swap the two values in config.h.
    //
    // Both are turned into a distance from centre, positive on either side,
    // so the scaling below is the same expression for both directions.
    const int travelUs = (offset >= 0) ? (STEERING_LIMIT_RIGHT_US - STEERING_CENTRE_US)
                                       : (STEERING_CENTRE_US - STEERING_LIMIT_LEFT_US);

    // Integer rather than float: the largest product here is a full-throw
    // offset against a full-lock limit, 500 * 500 = 250000, which is nowhere
    // near overflowing an int, and the result is rounded to whole
    // microseconds immediately afterwards anyway.
    int out = (travelUs >= STEERING_FULL_LOCK_US)
        ? us
        : STEERING_CENTRE_US + offset * travelUs / STEERING_FULL_LOCK_US;

    // Then bound it, because the scaling above alone does not.
    //
    // It divides by STEERING_FULL_LOCK_US, i.e. it assumes the stick never
    // reaches further than that from its centre. A receiver that sends a
    // little beyond 1000-2000, or a channel with its endpoints opened up on
    // the transmitter, breaks that assumption and would scale straight past
    // the limit -- and the limits exist to keep the servo off the rack's
    // mechanical stop, so a bound that is only approximately respected is not
    // a bound.
    //
    // Clamping also covers the travelUs >= STEERING_FULL_LOCK_US case above,
    // where the input is handed through untouched and the trim could
    // otherwise carry it past the limit in the same way.
    if (out > STEERING_LIMIT_RIGHT_US)
        out = STEERING_LIMIT_RIGHT_US;
    else if (out < STEERING_LIMIT_LEFT_US)
        out = STEERING_LIMIT_LEFT_US;
    return out;
}

// Resolves an OUTPUT_FAILSAFE entry to the pulse width to drive at boot.
//
// The entries are three things in one int: a literal pulse width, or one of
// the fsa* actions, which are small enum values (fsaNoPulses = 0, fsaHold =
// 1). Passing one of those to servoSetUs() unresolved drives a 1 microsecond
// pulse -- a real signal, and a nonsensical one -- rather than performing the
// action, so every read of the array has to go through something like this.
//
// At boot fsaHold has nothing to hold: the pin has never been driven, so
// there is no previous position to keep. It therefore means the same as
// fsaNoPulses here, which is to leave the pin undriven rather than invent a
// position for a servo whose linkage this code knows nothing about. Put a
// literal in the entry instead to have the output parked somewhere definite
// from power-up, as throttle and steering are.
static int outputStartupUs(unsigned int out)
{
    const int fs = OUTPUT_FAILSAFE[out];
    return (fs == fsaHold || fs == fsaNoPulses) ? 0 : fs;
}

// Snaps the ramp straight to a value, bypassing it entirely. Used for
// failsafe and startup, where a gradual approach would be wrong.
static void throttleForceTo(int us)
{
    s_Throttle.targetUs = us;
    s_Throttle.currentMilliUs = throttleUsToMilli(us);
    s_Throttle.rampToMilliUs = throttleUsToMilli(us);
    s_Throttle.rampDurationMs = 0;
    s_Throttle.neutralDwellUntilMs = 0;
    servoSetUs(THROTTLE_OUTPUT_INDEX, us);
    throttleRecordPeak(us);
}

// Shapes linear progress through the ramp into the configured curve. Input
// and output are both 0..THROTTLE_RAMP_SCALE, and both ends are fixed, so
// whichever curve is selected the ramp still finishes in the same time.
static int32_t throttleShapeProgress(int32_t p, eThrottleRamp mode)
{
    if (mode != trExponential)
        return p; // trLinear: constant rate, straight through

    // Accelerating curve -- barely moves at first, then builds. This is the
    // useful direction for both ramps: on power it keeps the initial
    // application off the traction limit, and on the brake it leads with a
    // light touch before biting. (A first order lag would do the exact
    // opposite, making its largest jump on the very first tick.)
    return (int32_t)(((int64_t)p * p) / THROTTLE_RAMP_SCALE);
}

// Called after every throttle write. Keeps the furthest-from-neutral output
// seen, and the evidence that goes with it.
static void throttleRecordPeak(int us)
{
    const int deviation = abs(us - THROTTLE_NEUTRAL_US);
    if (deviation <= abs(s_Throttle.peakOutUs - THROTTLE_NEUTRAL_US))
        return;
    s_Throttle.peakOutUs = us;
    s_Throttle.peakTargetUs = s_Throttle.targetUs;
    s_Throttle.peakChannelUs = crsf.getChannel(CH_THROTTLE);
    s_Throttle.peakAgeMs = crsf.msSinceChannels();
    s_Throttle.peakAtMs = millis();
}

void throttleResetPeak()
{
    s_Throttle.peakOutUs = THROTTLE_NEUTRAL_US;
    s_Throttle.peakTargetUs = THROTTLE_NEUTRAL_US;
    s_Throttle.peakChannelUs = 0;
    s_Throttle.peakAgeMs = 0;
    s_Throttle.peakAtMs = 0;
}

int throttleGetPeakUs()        { return s_Throttle.peakOutUs; }
int throttleGetPeakTargetUs()  { return s_Throttle.peakTargetUs; }
int throttleGetPeakChannelUs() { return s_Throttle.peakChannelUs; }
uint32_t throttleGetPeakAgeMs(){ return s_Throttle.peakAgeMs; }
uint32_t throttleGetPeakAtMs() { return s_Throttle.peakAtMs; }

int throttleGetOutputUs()
{
    return g_OutputsUs[THROTTLE_OUTPUT_INDEX];
}

int throttleGetTargetUs()
{
    return s_Throttle.targetUs;
}

int outputGetUs(unsigned int out)
{
    if (out >= NUM_OUTPUTS)
        return 0;
    return g_OutputsUs[out];
}

int outputGetMappedChannel(unsigned int out)
{
    if (out >= NUM_OUTPUTS)
        return 0;
    return outputMappedChannel(out);
}

void throttleUpdate()
{
    const int32_t targetMilli = throttleUsToMilli(s_Throttle.targetUs);
    int32_t currentMilli = s_Throttle.currentMilliUs;
    // Not "already at target": at target AND the target is still current.
    // Returning early on a stale target is exactly the case this has to
    // handle, so the staleness test below has to be reached first.
    if (currentMilli == targetMilli
        && (THROTTLE_COMMAND_TIMEOUT_MS == 0
            || crsf.msSinceChannels() <= THROTTLE_COMMAND_TIMEOUT_MS
            || currentMilli == throttleUsToMilli(THROTTLE_NEUTRAL_US)))
        return;

    // Calibration mode: hand the stick straight to the ESC. Bypasses both
    // ramps, the free zone and the reverse dwell in one place, so there is no
    // way for a shaped value to reach the ESC while its range is being taught.
    if (THROTTLE_MODE == tmCalibration)
    {
        s_Throttle.currentMilliUs = targetMilli;
        s_Throttle.rampDurationMs = 0;
        s_Throttle.neutralDwellUntilMs = 0;
        const int calUs = throttleMilliToUs(targetMilli);
        if (calUs != g_OutputsUs[THROTTLE_OUTPUT_INDEX])
            servoSetUs(THROTTLE_OUTPUT_INDEX, calUs);
        // Outside the guard on purpose: the peak is a property of the value
        // commanded, not of whether the timer needed reprogramming for it.
        throttleRecordPeak(calUs);
        return;
    }

    const uint32_t now = millis();
    const int32_t neutralMilli = throttleUsToMilli(THROTTLE_NEUTRAL_US);

    // A target nobody has confirmed recently is not a command any more.
    // Without this the ramp drives towards whatever was last set for the full
    // CRSF_FAILSAFE_STAGE1_MS before the link is declared down -- long enough
    // to put most of the throw into a car that is no longer being told
    // anything. See THROTTLE_COMMAND_TIMEOUT_MS in config.h section 4.
    //
    // Aimed at neutral rather than forced there, so the car slows on its
    // braking ramp instead of the output stepping. The failsafe still runs
    // afterwards and still snaps it, as it should.
    bool commandStale = false;
    if (THROTTLE_COMMAND_TIMEOUT_MS != 0
        && crsf.msSinceChannels() > THROTTLE_COMMAND_TIMEOUT_MS)
    {
        commandStale = true;
        if (!s_Throttle.staleReported
            && s_Throttle.currentMilliUs != neutralMilli)
        {
            s_Throttle.staleReported = true;
            consolePrintln("Throttle: no fresh channels - coasting to neutral");
        }
    }
    else
    {
        s_Throttle.staleReported = false;
    }

    // Sitting out the neutral hold before a direction change. Treating
    // neutral as the target rather than returning early keeps everything
    // below working on one consistent notion of where the throttle is being
    // asked to go.
    //
    // WHAT THIS FIXES: reverse ignoring the first request. A car ESC will
    // not go backwards until it has seen a settled neutral, and this used to
    // arm only when the stick was thrown from forward straight to reverse in
    // one movement -- because that is the only case the ramp legs below call
    // a "crossing". Drive the ordinary way, forward then neutral then
    // reverse, and both halves look like same-side moves: braking to
    // neutral, then accelerating away from it. No hold was ever applied, the
    // ESC saw a neutral too brief to count, and it refused. Going back to
    // neutral and asking again gave it the pause it wanted, which is exactly
    // why it worked on the second try.
    //
    // So the hold is now decided by what the ESC actually cares about -- how
    // long the output has really been at neutral, and which way the car was
    // last driven -- instead of by which ramp leg happened to run. It
    // releases on its own once the time is up, so reverse engages a fraction
    // of a second later rather than needing a second attempt.
    int32_t holdTargetMilli = commandStale ? neutralMilli : targetMilli;

    const int32_t wantOffset = holdTargetMilli - neutralMilli;
    const int8_t wantSign = (wantOffset > 0) ? 1 : (wantOffset < 0) ? -1 : 0;
    if (THROTTLE_REVERSE_DWELL_MS != 0 && wantSign != 0
        && s_Throttle.lastDriveSign != 0
        && wantSign != s_Throttle.lastDriveSign)
    {
        const bool settled = s_Throttle.neutralSinceMs != 0
            && (now - s_Throttle.neutralSinceMs) >= THROTTLE_REVERSE_DWELL_MS;
        if (!settled)
            holdTargetMilli = neutralMilli;
    }

    const int32_t curOffset = currentMilli - neutralMilli;
    const int32_t tgtOffset = holdTargetMilli - neutralMilli;
    // Neutral counts as being on whichever side the target is, so that the
    // moment a braking leg lands on neutral the next leg reads as ordinary
    // acceleration rather than another reversal.
    const bool sameSide = (curOffset == 0) || (tgtOffset == 0)
        || ((curOffset > 0) == (tgtOffset > 0));

    // The no-ramp zone either side of neutral. While both ends of the move
    // stay inside it there is nothing to smooth -- these are the small,
    // delicate inputs where the ramp would only ever get in the way.
    const int32_t curFreeZone = throttleFreeZoneMilli(curOffset);
    const int32_t tgtFreeZone = throttleFreeZoneMilli(tgtOffset);
    const bool bothInFreeZone = abs(curOffset) <= curFreeZone && abs(tgtOffset) <= tgtFreeZone;

    // Which ramp applies, where this leg starts, and how far it goes. Power
    // and brake are separate settings because they are different demands on
    // the car: one is limited by traction and drivetrain shock, the other by
    // how long the driver is willing to wait to stop.
    int32_t legFromMilli = currentMilli;
    int32_t legTargetMilli = holdTargetMilli;
    uint32_t legRampMs;
    eThrottleRamp legRampMode;
    bool legIsCrossing = false;

    if (bothInFreeZone)
    {
        legRampMs = 0; // straight through
        legRampMode = THROTTLE_RAMP_MODE;
    }
    else if (!sameSide)
    {
        // Crossing neutral is a stop followed by a launch the other way, not
        // one continuous sweep. Brake down to neutral on the braking ramp
        // first; reaching it arms the neutral dwell, and only then does the
        // power ramp take it out the other side.
        legTargetMilli = neutralMilli;
        legRampMs = THROTTLE_BRAKE_RAMP_MS;
        legRampMode = THROTTLE_BRAKE_RAMP_MODE;
        legIsCrossing = true;
    }
    else if (abs(tgtOffset) > abs(curOffset))
    {
        // Accelerating. If the output is still inside the free zone, hand the
        // ESC that whole first slice immediately and start the ramp at its
        // edge -- that is what keeps the initial response sharp while still
        // smoothing everything above it.
        if (abs(curOffset) < tgtFreeZone)
            legFromMilli = neutralMilli + ((tgtOffset >= 0) ? tgtFreeZone : -tgtFreeZone);
        legRampMs = THROTTLE_RAMP_MS;
        legRampMode = THROTTLE_RAMP_MODE;
    }
    else
    {
        legRampMs = THROTTLE_BRAKE_RAMP_MS;
        legRampMode = THROTTLE_BRAKE_RAMP_MODE;
    }

    // Speed mode scales the ramp times with the travel, so a mode feels
    // like a smaller version of the car rather than the same car with less
    // top end. Applied after the leg has chosen which ramp it is on, so each
    // ramp keeps its own configured relationship to the other.
    {
        const float rampScale = speedModeRampScale();
        if (rampScale < 1.0f && legRampMs != 0)
        {
            legRampMs = (uint32_t)((float)legRampMs * rampScale);
            if (legRampMs == 0)
                legRampMs = 1;   // 0 means "no ramp", which is not what a scale asked for
        }
    }

    if (legRampMs == 0)
    {
        currentMilli = legTargetMilli; // this ramp disabled, straight through
        s_Throttle.rampDurationMs = 0;
    }
    else
    {
        // (Re)anchor when the destination changes, or when starting a fresh
        // leg. Holding the stick still leaves the anchor alone so the ramp
        // runs its full course from where it actually began.
        if (s_Throttle.rampToMilliUs != legTargetMilli || s_Throttle.rampDurationMs == 0)
        {
            s_Throttle.rampFromMilliUs = legFromMilli;
            s_Throttle.rampToMilliUs = legTargetMilli;
            s_Throttle.rampStartMs = now;
            // Duration scales with distance, which is what keeps the *rate*
            // constant: a half-throw application takes half as long as a
            // full one rather than being stretched over the same period.
            const int32_t distance = abs(legTargetMilli - legFromMilli);
            s_Throttle.rampDurationMs =
                (uint32_t)(((int64_t)distance * legRampMs) / ((int64_t)THROTTLE_RAMP_SPAN_US * 1000));
            if (s_Throttle.rampDurationMs == 0)
                s_Throttle.rampDurationMs = 1;
        }

        const uint32_t elapsed = now - s_Throttle.rampStartMs;
        if (elapsed >= s_Throttle.rampDurationMs)
        {
            currentMilli = legTargetMilli;
            s_Throttle.rampDurationMs = 0;

            // Nothing to arm here any more. Landing on neutral starts the
            // clock below, and the hold above reads that clock -- which is
            // the same rule whether neutral was reached by a crossing leg or
            // by the driver simply letting go first.
            (void)legIsCrossing;
        }
        else
        {
            const int32_t progress = throttleShapeProgress(
                (int32_t)(((int64_t)elapsed * THROTTLE_RAMP_SCALE) / s_Throttle.rampDurationMs),
                legRampMode);
            const int32_t span = s_Throttle.rampToMilliUs - s_Throttle.rampFromMilliUs;
            currentMilli = s_Throttle.rampFromMilliUs
                + (int32_t)(((int64_t)span * progress) / THROTTLE_RAMP_SCALE);
        }
    }

    s_Throttle.currentMilliUs = currentMilli;

    // The two facts the hold above is decided from. Neutral has to be
    // genuinely reached, not merely aimed at, or the ESC's pause would be
    // credited before the car had actually stopped driving.
    if (currentMilli == neutralMilli)
    {
        if (s_Throttle.neutralSinceMs == 0)
            s_Throttle.neutralSinceMs = (now != 0) ? now : 1;
    }
    else
    {
        s_Throttle.neutralSinceMs = 0;
        s_Throttle.lastDriveSign = (currentMilli > neutralMilli) ? 1 : -1;
    }

    // Only touch the PWM peripheral when the whole-microsecond output
    // actually changes -- the ramp moves in fractions of a microsecond and
    // servoSetUs() reconfigures the timer on every call.
    const int us = throttleMilliToUs(currentMilli);
    if (us != g_OutputsUs[THROTTLE_OUTPUT_INDEX])
        servoSetUs(THROTTLE_OUTPUT_INDEX, us);
    throttleRecordPeak(us);
}

// --- Pre-alarm warning sweep --------------------------------------------
//
// Saws the steering left and right while the unattended alarm is about to go
// off, so the car is visibly about to do something before it does it. See
// ALARM_WARNING_MS in config.h section 8.
//
// This only ever runs with the link down, which is what makes it safe to
// write the steering output directly: packetChannels() is driven by incoming
// channel packets and there are none, so nothing else is touching that pin.
// The moment the link returns the alarm stands down, this is called with
// active == false, and the next channels packet takes the output back.
// Halved to find the midpoint of each cycle, so a period of 0 or 1 would
// leave the sweep stuck on one side and silently do nothing visible.
// Both are checked only when ALARM_ENABLED is true; with the alarm switched
// off the sweep never runs and its settings are left as they are.
static_assert(!ALARM_ENABLED || ALARM_WARNING_SWEEP_MS >= 2,
    "ALARM_WARNING_SWEEP_MS (config.h section 8) is the period of a full "
    "left-right cycle and must be at least 2ms. Set ALARM_WARNING_MS to 0 to "
    "turn the warning off instead.");
static_assert(!ALARM_ENABLED || (ALARM_WARNING_SWEEP_PCT >= 0.0f && ALARM_WARNING_SWEEP_PCT <= 100.0f),
    "ALARM_WARNING_SWEEP_PCT (config.h section 8) is a percentage of the "
    "steering travel already allowed by STEERING_LIMIT_LEFT_US/RIGHT_US, so "
    "it cannot exceed 100 -- widen those limits instead.");

static struct
{
    bool active;
    uint32_t startMs;
} s_SteerWarn;

// The far end of the sweep on one side, honouring both the steering limits
// and ALARM_WARNING_SWEEP_PCT. Derived from the limits rather than from
// STEERING_FULL_LOCK_US so the warning can never drive the rack into a
// mechanical stop and stall the servo against it.
static int steeringWarnEndUs(bool toRight)
{
    const int limitUs = toRight ? STEERING_LIMIT_RIGHT_US : STEERING_LIMIT_LEFT_US;
    const int offset = limitUs - STEERING_CENTRE_US; // signed: negative to the left
    return STEERING_CENTRE_US + (int)((float)offset * ALARM_WARNING_SWEEP_PCT / 100.0f);
}

// Where the steering is left when the sweep stops. fsaHold means "keep what
// it had", which no longer means anything once the sweep has moved it, so
// centre is the honest answer in that case.
static int steeringRestUs()
{
    const int fs = OUTPUT_FAILSAFE[STEERING_OUTPUT_INDEX];
    if (fs == fsaNoPulses)
        return 0;
    if (fs == fsaHold)
        return STEERING_CENTRE_US;
    return fs;
}

void steeringWarningUpdate(bool active)
{
    if (!active)
    {
        // Only on the transition, so this does not fight packetChannels() for
        // the output on every single loop once the link is back.
        if (s_SteerWarn.active)
        {
            s_SteerWarn.active = false;
            servoSetUs(STEERING_OUTPUT_INDEX, steeringRestUs());
        }
        return;
    }

    const uint32_t now = millis();
    if (!s_SteerWarn.active)
    {
        s_SteerWarn.active = true;
        s_SteerWarn.startMs = now;
    }

    // Square wave: first half of each cycle one way, second half the other.
    // The servo's own travel time is what rounds the corners off.
    const uint32_t phase = (now - s_SteerWarn.startMs) % ALARM_WARNING_SWEEP_MS;
    const int us = steeringWarnEndUs(phase < ALARM_WARNING_SWEEP_MS / 2);

    // servoSetUs() reconfigures the timer on every call, so only write when
    // the output actually changes -- which here is twice per cycle.
    if (us != g_OutputsUs[STEERING_OUTPUT_INDEX])
        servoSetUs(STEERING_OUTPUT_INDEX, us);
}

// The last value each output was asked for while its pulses were withheld.
// Seeded from whatever it was showing when sleep began, so an output nobody
// writes during sleep still has something to be restored to.
static int s_SleepShadow[NUM_OUTPUTS];

void outputsApplySleep(bool asleep)
{
    for (unsigned int out = 0; out < NUM_OUTPUTS; ++out)
    {
        if (!sleepSuppressesOutput(out) && asleep)
            continue;
        if (asleep)
        {
            s_SleepShadow[out] = g_OutputsUs[out];
            servoSetUs(out, 0);       // pwm_stop, pin to input pulldown
        }
        else if (g_OutputsUs[out] == 0 && s_SleepShadow[out] > 0)
        {
            // Waking. The owners of these outputs only write when their own
            // tracked position changes, and sleeping did not change it, so
            // nothing would re-assert the pulse without this.
            servoSetUs(out, s_SleepShadow[out]);
        }
    }
}

void servoSetUs(unsigned int servo, int usec)
{
    // The one choke point every output write passes through, which is why
    // the sleep gate lives here: no feature can drive a sleeping servo by
    // forgetting to ask. A 0 is always honoured -- that is how sleep and the
    // failsafe switch an output off in the first place.
    if (usec > 0 && sleepSuppressesOutput(servo))
    {
        s_SleepShadow[servo] = usec;
        return;
    }

    if (usec > 0)
    {
        // 0 means it was disabled previously, enable OUTPUT mode
        if (g_OutputsUs[servo] == 0)
            // vv pinMode(p, OUTPUT) vv
            pin_function(OUTPUT_PINS[servo], STM_PIN_DATA(STM_MODE_OUTPUT_PP, GPIO_NOPULL, 0));
        pwm_start(OUTPUT_PINS[servo], PWM_FREQ_HZ, usec, MICROSEC_COMPARE_FORMAT);
    }
    else
    {
        pwm_stop(OUTPUT_PINS[servo]);
        // vv pinMode(p, INPUT_PULLDOWN) vv
        pin_function(OUTPUT_PINS[servo], STM_PIN_DATA(STM_MODE_INPUT, GPIO_PULLDOWN, 0));

    }
    g_OutputsUs[servo] = usec;
}

// Rejects a stick reading that moved further in one frame than a hand could
// move it. See STICK_MAX_STEP_US in config.h section 4.
//
// Channels 1-4 only, and deliberately: a switch is supposed to jump the
// whole way at once, so applying this to one would refuse every flick of it.
//
// The previous reading is held for that frame rather than the new one being
// clamped towards it. Clamping would let a run of corrupt frames walk the
// value across the full range in steps that each pass the test, which is the
// failure this exists to prevent.
static int s_StickLastUs[4];
static bool s_StickSeeded[4];
static uint32_t s_StickRejects;

void stickGateReset()
{
    for (unsigned int i = 0; i < 4; ++i)
        s_StickSeeded[i] = false;
}

uint32_t stickGateRejects() { return s_StickRejects; }

static int stickGate(int channel, int us)
{
    if (STICK_MAX_STEP_US <= 0 || channel < 1 || channel > 4)
        return us;
    const unsigned int i = (unsigned int)(channel - 1);
    if (!s_StickSeeded[i])
    {
        s_StickSeeded[i] = true;
        s_StickLastUs[i] = us;
        return us;
    }
    if (abs(us - s_StickLastUs[i]) > STICK_MAX_STEP_US)
    {
        ++s_StickRejects;
        return s_StickLastUs[i];      // hold, and judge the next frame on this
    }
    s_StickLastUs[i] = us;
    return us;
}

// Median of the last three readings for one output, which is what makes a
// lone corrupt sample disappear rather than merely be attenuated. See
// CONTROL_MEDIAN_FILTER in config.h section 4.
//
// History is per output and is seeded on the first reading, so the filter
// starts producing the real value immediately instead of ramping out of
// zero. crsfLinkDown() clears it: blending a value from before a dropout
// into the first values after one would be inventing an input nobody gave.
static int s_MedianHistory[NUM_OUTPUTS][3];
static uint8_t s_MedianCount[NUM_OUTPUTS];

void controlFilterReset()
{
    for (unsigned int out = 0; out < NUM_OUTPUTS; ++out)
        s_MedianCount[out] = 0;
}

static int controlFilter(unsigned int out, int us)
{
    if (!CONTROL_MEDIAN_FILTER || out >= NUM_OUTPUTS)
        return us;

    if (s_MedianCount[out] == 0)
    {
        s_MedianHistory[out][0] = us;
        s_MedianHistory[out][1] = us;
        s_MedianHistory[out][2] = us;
        s_MedianCount[out] = 3;
        return us;
    }

    s_MedianHistory[out][2] = s_MedianHistory[out][1];
    s_MedianHistory[out][1] = s_MedianHistory[out][0];
    s_MedianHistory[out][0] = us;

    const int a = s_MedianHistory[out][0];
    const int b = s_MedianHistory[out][1];
    const int c = s_MedianHistory[out][2];
    // Median of three without sorting or branching on a comparison chain.
    return max(min(a, b), min(max(a, b), c));
}

static void packetChannels()
{
    for (unsigned int out=0; out<NUM_OUTPUTS; ++out)
    {
        // The aux servo is never RC passthrough while a feature owns it: it
        // sits at its rest position except during a cut or a righting sweep,
        // and its owner reads its own channel and drives the servo itself.
        if (out == AUX_SERVO_INDEX && AUX_SERVO_IS_OWNED)
            continue;

        const int chInput = outputMappedChannel(out);
        // CH_NONE means "this output is not driven from a channel". Nothing
        // reaches here today (the knife servo is skipped just above), but
        // getChannel() is 1-based and CH_NONE is not a channel.
        if (chInput == CH_NONE)
            continue;

        int usOutput;
        if (chInput > 0)
            usOutput = stickGate(chInput, crsf.getChannel(chInput));
        else
        {
            // if chInput is negative, invert the channel output
            usOutput = stickGate(-chInput, crsf.getChannel(-chInput));
            // (1500 - usOutput) + 1500
            usOutput = 3000 - usOutput;
        }

        // Steering direction toggle (STEERING_DIRECTION in config.h). Applied
        // on top of the OUTPUT_MAP sign rather than replacing it, so the two
        // compose: flipping either one reverses the servo, flipping both
        // cancels out.
        if (out == STEERING_OUTPUT_INDEX && STEERING_DIRECTION == sdInverted)
            usOutput = 3000 - usOutput;

        // Throttle is not written straight out: it only sets the ramp's
        // target, and throttleUpdate() carries the actual output towards it
        // from the main loop. Driving it from here instead would tie the ramp
        // rate to the packet rate, which differs between CRSF and SBUS and
        // stops entirely on a dropout.
        // Before the limits, the deadband and the ramps, so everything
        // downstream works on a reading that has already had a lone bad
        // sample taken out of it.
        usOutput = controlFilter(out, usOutput);

        if (out == STEERING_OUTPUT_INDEX)
        {
            usOutput = steeringApplyLimit(usOutput);

            // Hold the servo where it is unless the command has moved far
            // enough to be a real input. Without this, the few microseconds
            // a receiver wanders between frames are forwarded as 70-140
            // position changes a second and the wheels hunt. See
            // STEERING_DEADBAND_US in config.h section 3.
            //
            // Compared against what was last SENT rather than against the
            // previous channel reading, so repeated sub-threshold steps in
            // the same direction cannot accumulate into a drift that is
            // never reported -- the gap to the real command can never exceed
            // the deadband.
            if (STEERING_DEADBAND_US > 0
                && abs(usOutput - g_OutputsUs[STEERING_OUTPUT_INDEX])
                   <= STEERING_DEADBAND_US)
                continue;
        }

        if (out == THROTTLE_OUTPUT_INDEX)
            s_Throttle.targetUs = throttleApplyBrakeLimit(
                throttleApplyNeutralRange(
                    throttleApplySpeedMode(usOutput)));
        else
            servoSetUs(out, usOutput);
    }

    // for (unsigned int ch=0; ch<4; ++ch)
    // {
    //     Serial.write(ch < 10 ? '0' + ch : 'A' + ch - 10);
    //     Serial.write('=');
    //     Serial.print(crsf.getChannel(ch), DEC);
    //     Serial.write(' ');
    // }
    // Serial.println();
}

static void packetLinkStatistics(crsfLinkStatistics_t *link)
{
  //Serial.print(link->uplink_RSSI_1, DEC);
  //Serial.println("dBm");
}

static void crsfLinkUp()
{
    digitalWrite(DPIN_LED, HIGH ^ LED_INVERTED);
    s_ledState = true;
}

static void crsfLinkDown()
{
    digitalWrite(DPIN_LED, LOW ^ LED_INVERTED);
    s_ledState = false;

    // Readings from before the dropout must not be blended into the ones
    // after it, nor used to judge the step size of the first frame back:
    // the stick really may be somewhere else by then.
    controlFilterReset();
    stickGateReset();

    // Perform the failsafe action
    for (unsigned int out=0; out<NUM_OUTPUTS; ++out)
    {
        // Same rule as packetChannels(): the aux servo's owner tracks its own
        // idea of the servo's current position and only writes the pin when
        // that changes. Force-writing it here (as fsaHold's literal value
        // would, since it isn't actually "hold") both snaps the servo away
        // from wherever the owner left it and desyncs that tracked position
        // from the real output, since the owner is never told it happened.
        //
        // Nothing is lost by skipping it: knifeUpdate()/flipUpdate() run every
        // loop() and park their own servo the moment the link goes away.
        if (out == AUX_SERVO_INDEX && AUX_SERVO_IS_OWNED)
            continue;

        // Failsafe bypasses the throttle ramp in both directions. Ramping
        // *down* to the failsafe value would keep the car accelerating after
        // the link is already gone, and leaving the ramp's target stale would
        // let it wind straight back up to the last commanded throttle the
        // moment throttleUpdate() next runs.
        if (out == THROTTLE_OUTPUT_INDEX && OUTPUT_FAILSAFE[out] != fsaHold)
        {
            throttleForceTo(OUTPUT_FAILSAFE[out] == fsaNoPulses ? 0 : OUTPUT_FAILSAFE[out]);
            continue;
        }

        if (OUTPUT_FAILSAFE[out] == fsaNoPulses)
            servoSetUs(out, 0);
        else if (OUTPUT_FAILSAFE[out] != fsaHold)
            servoSetUs(out, OUTPUT_FAILSAFE[out]);
        // else fsaHold does nothing, keep the same value
    }
 }

void updateLinkLed()
{
    if (crsf.isLinkUp())
    {
        digitalWrite(DPIN_LED, HIGH ^ LED_INVERTED);
        s_ledState = true;
        return;
    }

    if (millis() - s_ledToggleAt >= LINK_LED_BLINK_MS)
    {
        s_ledToggleAt = millis();
        s_ledState = !s_ledState;
        digitalWrite(DPIN_LED, s_ledState ? (HIGH ^ LED_INVERTED) : (LOW ^ LED_INVERTED));
    }
}

void outputsSetup()
{
    pinMode(DPIN_LED, OUTPUT);
    digitalWrite(DPIN_LED, LOW ^ LED_INVERTED);

    // Drive the throttle/steering outputs to their neutral position right
    // away instead of leaving the pins floating until the first CRSF/SBUS
    // channels packet arrives (which can be a noticeable delay after boot).
    // An undriven pin is high-Z and can pick up enough noise to look like a
    // garbage PWM train to the servo/ESC listening on it; several of them
    // latch that into a fault state that doesn't clear until *they* are
    // power-cycled, which is exactly the "servo dead until unplugged" symptom
    // this was causing on every reboot. Pushing a valid, safe pulse from the
    // first PWM cycle onward avoids the floating window entirely -- and,
    // being the same neutral value the RC-commanded position normally sits
    // near, doesn't introduce the startup jerk the previous lazy-init
    // avoided. An owned aux servo does not need this: knifeSetup() and
    // flipSetup() each drive it to their own rest position unconditionally.
    for (unsigned int out = 0; out < NUM_OUTPUTS; ++out)
    {
        if (out != AUX_SERVO_INDEX || !AUX_SERVO_IS_OWNED)
            servoSetUs(out, outputStartupUs(out));
    }

    // Seed the ramp at that same neutral value, so the first throttleUpdate()
    // has a sane starting point instead of ramping up from a zero-initialized
    // position the output was never actually at.
    throttleForceTo(outputStartupUs(THROTTLE_OUTPUT_INDEX));

    crsf.onLinkUp = &crsfLinkUp;
    crsf.onLinkDown = &crsfLinkDown;
    crsf.onPacketChannels = &packetChannels;
    crsf.onPacketLinkStatistics = packetLinkStatistics;

    s_ledToggleAt = millis();
    s_ledState = false;
}
