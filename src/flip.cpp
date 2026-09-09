#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "flip.h"
#include "knife.h"
#include "config.h"

constexpr uint8_t MPU6050_REG_PWR_MGMT_1 = 0x6B;
constexpr uint8_t MPU6050_REG_CONFIG = 0x1A;
constexpr uint8_t MPU6050_REG_GYRO_CONFIG = 0x1B;
constexpr uint8_t MPU6050_REG_ACCEL_CONFIG = 0x1C;
constexpr uint8_t MPU6050_REG_ACCEL_XOUT_H = 0x3B;
constexpr uint8_t MPU6050_REG_WHO_AM_I = 0x75;
constexpr float MPU6050_GYRO_SCALE_250DPS = 131.0f; // LSB per deg/s
// +/-4g rather than the tighter +/-2g range: a car sharing a chassis with a
// running motor sees multi-g vibration, and the MPU6050's DLPF is digital, so
// anything that clips the ADC first is already lost -- asymmetric clipping
// biases the measured gravity direction and can't be filtered back out. The
// halved resolution (~0.12 mg/LSB) is irrelevant against a 75 degree
// threshold, and the extra headroom keeps the magnitude check below honest.
constexpr uint8_t MPU6050_ACCEL_CONFIG_4G = 0x08;
constexpr float MPU6050_ACCEL_SCALE_4G = 8192.0f; // LSB per g at +/-4g

// The MPU6050 register addresses and the two scale factors above stay here:
// each scale is only correct for the range byte written beside it, so they
// are a matched pair with the hardware rather than something to tune. Every
// orientation setting that IS tunable -- read rate, filter constants, tilt
// thresholds, sensor-health bands, and the flip-recovery motion -- is in
// include/config.h, section 9.

// Whether the righting motion runs at all -- see AUX_SERVO_FUNCTION in
// config.h section 5. The anti-flip arm and the knife blade are the same
// physical servo output, so only one of them may drive it.
//
// This gates the RECOVERY half of this module only. Orientation sensing runs
// unconditionally either way: the tilt angle it produces feeds the movement
// alarm in trigger.cpp, the attitude telemetry sent to the transmitter and the
// console accelerometer readout, none of which care which servo is fitted. So
// with asfKnife or asfNone selected the car still knows it is flipped, still
// reports it and still alarms on it -- it simply has no arm to right itself
// with, and never touches the pin the knife is using.
//
// constexpr, so every check against it folds at compile time and the whole
// state machine below leaves the binary when the arm is not selected.
static constexpr bool FLIP_ENABLED = (AUX_SERVO_FUNCTION == asfFlip);

enum MpuSampleResult
{
    msOk,
    msReadFailed,  // bus/sensor did not answer -- counts toward a fault
    msImplausible, // answered with something that cannot be gravity -- counts toward a fault
    msTransient    // real but dynamic-acceleration dominated -- skip it, no fault
};

enum FlipRecoveryPhase {
    frIdle,
    frMovingToFlip,
    frHeldFlipped,
    frMovingToRetry,
    frRetryWait,
    frMovingToRest
};

static struct
{
    bool mpuReady;         // device is configured and answering on the bus
    bool mpuHealthy;       // ...and the samples it returns are usable gravity readings
    uint8_t mpuBadSamples; // consecutive unusable samples, saturating at MPU_FAULT_SAMPLES
    uint32_t lastRecoveryAttemptMs;
    float mpuPitchDeg;
    float mpuRollDeg;
    float mpuTiltDeg;      // smoothed angle (degrees) between "up" and the sensor's Z axis
    bool tiltInitialized;  // false until the first sample seeds mpuTiltDeg
    uint32_t lastMpuRead;
    uint32_t tiltStartMs;
    uint8_t flipAttempts;  // recovery sequences fired for the current tilt episode
    bool flipGaveUp;       // hit FLIP_MAX_ATTEMPTS; stay parked until back upright
                           // (never set while FLIP_MAX_ATTEMPTS is 0)
    FlipRecoveryPhase flipPhase;
    int flipServoPos;          // current commanded position (degrees), stepped gradually toward flipServoTargetPos
    int flipServoTargetPos;
    uint32_t flipServoLastStepMs;
    uint32_t targetReachedTime;
    bool returnPending;
    uint32_t returnStartTime;
    uint32_t retryReturnTime;
    bool flipWasActive;
    uint32_t lastFlipTelemetryMs;
} g_FlipState;

static bool mpuWriteRegister(uint8_t reg, uint8_t value)
{
    Wire.beginTransmission(MPU6050_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool mpuReadRegisters(uint8_t reg, uint8_t *buf, size_t len)
{
    Wire.beginTransmission(MPU6050_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0)
        return false;

    if (Wire.requestFrom((int)MPU6050_ADDR, (int)len) != (int)len)
        return false;

    for (size_t i = 0; i < len; ++i)
    {
        if (!Wire.available())
            return false;
        buf[i] = Wire.read();
    }

    return true;
}

// azu is the Z component of the normalized (unit-length) accelerometer
// vector, i.e. the cosine of the angle between the sensor's Z axis and "up"
// -- used by the gimbal-lock-free tilt calculation below. pitchDeg/rollDeg
// are kept only for the live console telemetry (consolePrintTilt); see the
// comment above mpuIsOverturned() for why they are NOT used for flip detection.
static MpuSampleResult mpuReadAngles(float &azu, float &pitchDeg, float &rollDeg, float &gyroPitchRate, float &gyroRollRate)
{
    // Accel (0x3B-0x40), temp (0x41-0x42), gyro (0x43-0x48) are contiguous registers
    uint8_t raw[14];
    if (!mpuReadRegisters(MPU6050_REG_ACCEL_XOUT_H, raw, sizeof(raw)))
        return msReadFailed;

    const int16_t ax = (int16_t)((raw[0] << 8) | raw[1]);
    const int16_t ay = (int16_t)((raw[2] << 8) | raw[3]);
    const int16_t az = (int16_t)((raw[4] << 8) | raw[5]);
    const int16_t gx = (int16_t)((raw[8] << 8) | raw[9]);
    const int16_t gy = (int16_t)((raw[10] << 8) | raw[11]);

    const float axf = (float)ax;
    const float ayf = (float)ay;
    const float azf = (float)az;

    // Gate on the magnitude before normalizing. A sleeping or disconnected
    // sensor returns all zeros, which would otherwise normalize to azu = 0 --
    // indistinguishable from the car genuinely lying on its side at 90
    // degrees. See the sensor health notes above the constants.
    const float mag = sqrtf(axf * axf + ayf * ayf + azf * azf);
    const float magG = mag / MPU6050_ACCEL_SCALE_4G;
    if (magG < MPU_ACCEL_FAULT_MIN_G)
        return msImplausible;
    if (magG < MPU_ACCEL_VALID_MIN_G || magG > MPU_ACCEL_VALID_MAX_G)
        return msTransient;

    azu = azf / mag; // mag is guaranteed non-zero by the checks above

    pitchDeg = atan2f(-axf, sqrtf(ayf * ayf + azf * azf)) * 57.2957795f;
    rollDeg = atan2f(ayf, azf) * 57.2957795f;

    // Signs matched to the accel-derived pitch/roll axes above; flip if the
    // board ends up mounted in a non-standard orientation on the chassis.
    gyroPitchRate = -(float)gy / MPU6050_GYRO_SCALE_250DPS;
    gyroRollRate = (float)gx / MPU6050_GYRO_SCALE_250DPS;
    return msOk;
}

// pitchDeg/rollDeg (used only for consolePrintTilt telemetry) are a 2-angle
// Euler decomposition: roll = atan2(ay, az) has full +/-180 degree range, but
// pitch = atan2(-ax, sqrt(ay^2+az^2)) is mathematically restricted to +/-90
// degrees (the sqrt term can't be negative). That's an inherent gimbal-lock
// tradeoff of representing 3D orientation with 2 angles, not a tunable bug --
// on a real front/back flip, pitch rises correctly at first but then swings
// back toward 0 as the car passes upside-down, instead of continuing on to
//180. That previously fed straight into the overturned check, so a flip
// along that axis could self-cancel before the FLIP_TILT_TRIGGER_MS sustained
// check ever latched.
//
// g_FlipState.mpuTiltDeg sidesteps this: it's the angle between the sensor's
// Z axis and "up", i.e. acos(az / |a|). That's a single geometric angle with
// a full, unambiguous 0-180 degree range (0 = upright, 90 = on its side,
// 180 = fully inverted) regardless of which axis (or combination of axes) the
// car rotated around, so it can't collapse back toward 0 mid-flip the way the
// pitch Euler angle can.
//
// Gravity is the reference, which makes it absolute. An earlier version
// measured against an "up" vector averaged at boot instead: powering on
// upside-down made inverted the zero point, so a flip could never be
// detected, and powering on nose-down on a ramp skewed every angle after it.
// Referencing Z removes that failure mode and the boot calibration with it --
// the only thing it costs is the mounting assumption in FLIP_UP_AXIS_SIGN.
static bool mpuIsOverturned()
{
    return g_FlipState.mpuTiltDeg > FLIP_ANGLE_THRESHOLD_DEG;
}

// Hysteresis check: only counts as "recovered" once back within a tighter
// band of upright (30 degrees) than the trigger threshold (75), so we don't
// flap in and out of the recovery cycle right at the trigger angle.
static bool mpuIsNearHome()
{
    return g_FlipState.mpuTiltDeg < FLIP_RECOVERY_HYSTERESIS_DEG;
}

// Register configuration only -- no Wire.begin() and no delay(), so this is
// safe to re-run from the main loop when the sensor has to be brought back
// after a brownout. Writing PWR_MGMT_1 is what clears the SLEEP bit the
// MPU6050 powers up with, so this doubles as the "wake it back up" path.
static bool mpuConfigure()
{
    // WHO_AM_I is the cheapest liveness test on the bus. Deliberately not
    // compared against 0x68: the many MPU6050 clones in circulation report
    // other values, and refusing to run on one would be worse than the check
    // is worth. All 0x00 / all 0xFF is what a hung bus reads back, and that
    // is what this is actually screening for.
    uint8_t whoAmI = 0;
    if (!mpuReadRegisters(MPU6050_REG_WHO_AM_I, &whoAmI, 1))
        return false;
    if (whoAmI == 0x00 || whoAmI == 0xFF)
        return false;

    if (!mpuWriteRegister(MPU6050_REG_PWR_MGMT_1, 0x00)) // clear SLEEP
        return false;

    mpuWriteRegister(MPU6050_REG_CONFIG, 0x03);      // DLPF: ~44Hz accel / 42Hz gyro, cuts vibration noise
    mpuWriteRegister(MPU6050_REG_GYRO_CONFIG, 0x00); // +/- 250 deg/s
    mpuWriteRegister(MPU6050_REG_ACCEL_CONFIG, MPU6050_ACCEL_CONFIG_4G);
    return true;
}

static void initMpu6050()
{
    Wire.begin();
    Wire.setClock(400000);
    delay(50);

    g_FlipState.mpuReady = mpuConfigure();
}

// Rebuilds the I2C peripheral and re-applies the sensor config. Covers both
// halves of a brownout: the MPU reset into SLEEP (fixed by mpuConfigure
// rewriting PWR_MGMT_1) and a bus left hung by a slave holding SDA low
// through a partial transfer (fixed by tearing the peripheral down and back
// up). Rate-limited and free of delay() so it can run from the main loop.
static void mpuAttemptRecovery(uint32_t now)
{
    if (now - g_FlipState.lastRecoveryAttemptMs < MPU_RECOVERY_INTERVAL_MS)
        return;
    g_FlipState.lastRecoveryAttemptMs = now;

    Wire.end();
    Wire.begin();
    Wire.setClock(400000);
    g_FlipState.mpuReady = mpuConfigure();
}

// Converts a servo angle (0-180, per the Servo.attach(pin, 500, 2400) mapping
// the motion values were ported from) to a raw PWM pulse width in microseconds.
// knife.cpp carries this same mapping for the same output (knifeServoPosToUs);
// they are separate so the two can be calibrated apart, since the blade and
// the arm are different linkages on different horns.
static int flipServoPosToUs(int posDeg)
{
    return FLIP_SERVO_PULSE_MIN_US + (int)lroundf((float)posDeg * (FLIP_SERVO_PULSE_MAX_US - FLIP_SERVO_PULSE_MIN_US) / FLIP_SERVO_PULSE_RANGE_DEG);
}

bool flipIsActive()
{
    return FLIP_ENABLED && g_FlipState.flipPhase != frIdle;
}

bool flipIsOverturned()
{
    // Reported whether or not the arm is fitted -- knowing the car is over is
    // useful on the console and the transmitter even when nothing is going to
    // right it. Unhealthy sensor reads as "not overturned" rather than as a
    // flip, matching flipGetOrientation() refusing to hand out stale angles.
    return g_FlipState.mpuHealthy && mpuIsOverturned();
}

bool flipGetOrientation(float &pitchDeg, float &rollDeg, float &tiltDeg)
{
    if (!g_FlipState.mpuHealthy)
        return false;
    pitchDeg = g_FlipState.mpuPitchDeg;
    rollDeg = g_FlipState.mpuRollDeg;
    tiltDeg = g_FlipState.mpuTiltDeg;
    return true;
}

// Fail-safe: abandon whatever the recovery sequence was doing and send the
// servo home. Used when the orientation data can no longer be trusted -- with
// no idea which way up the car is, doing nothing is the only safe action.
// flipStepServo() runs from loop() independently of the sensor, so setting
// the target here is enough to actually sweep the servo back.
static void flipAbortToRest()
{
    g_FlipState.flipPhase = frIdle;
    g_FlipState.flipServoTargetPos = FLIP_SERVO_REST_POS;
    g_FlipState.tiltStartMs = 0;
    g_FlipState.flipAttempts = 0;
    g_FlipState.flipGaveUp = false;
    g_FlipState.flipWasActive = false;
    // Re-seed the tilt from the first good sample rather than resuming from a
    // value measured before the sensor went bad.
    g_FlipState.tiltInitialized = false;
}

static void flipHandleBadSample(MpuSampleResult result, uint32_t now)
{
    // Dynamic acceleration is normal on a driven car -- the sample tells us
    // nothing about which way is up, but the sensor is fine. Drop it and wait
    // for the next one without touching the fault counter or the state
    // machine; the sustained-tilt timers are millis()-based, so a skipped
    // tick doesn't distort them.
    if (result == msTransient)
        return;

    if (g_FlipState.mpuBadSamples < MPU_FAULT_SAMPLES)
    {
        ++g_FlipState.mpuBadSamples;
        if (g_FlipState.mpuBadSamples < MPU_FAULT_SAMPLES)
            return; // short burst: skip the sample, leave the state machine alone

        // Sustained -- the sensor is not merely bouncing, it is unusable.
        g_FlipState.mpuHealthy = false;
        consolePrintln(result == msReadFailed
            ? "MPU not responding - flip recovery disabled, servo parked"
            : "MPU data implausible - flip recovery disabled, servo parked");
        flipAbortToRest();
    }

    mpuAttemptRecovery(now);
}

// The recovery sequence itself: decide when the car has been over long enough
// to be worth righting, then drive the arm out, hold it, and retry if the car
// is still on its roof. Called from flipUpdate() with the tilt verdict it has
// just computed.
//
// Split out of flipUpdate() rather than left inline because only this half is
// conditional -- flipUpdate() still runs in full when the knife has the servo,
// and the one call below is the whole of what FLIP_ENABLED switches off.
static void flipRunRecovery(bool overturned)
{
    // Sustained tilt is the whole test. There used to be an additional "a fast
    // rotation must have caused it" gate on the gyro, guarding against slow
    // drift creeping the angle past the threshold -- but the Z-axis tilt above
    // is referenced to gravity, so it has nothing to drift relative to. Being
    // more than FLIP_ANGLE_THRESHOLD_DEG from upright continuously for
    // FLIP_TILT_TRIGGER_MS means the car really is on its side or its roof,
    // however gently it got there.
    const bool tiltTimedOut = g_FlipState.tiltStartMs != 0
        && (millis() - g_FlipState.tiltStartMs >= FLIP_TILT_TRIGGER_MS);

    const bool atTarget = (g_FlipState.flipServoPos == g_FlipState.flipServoTargetPos);

    switch (g_FlipState.flipPhase)
    {
    case frIdle:
        if (tiltTimedOut && !g_FlipState.flipGaveUp)
        {
            consolePrintln("Flip confirmed! Moving servo to flip position.");
            g_FlipState.flipServoTargetPos = FLIP_SERVO_FLIP_POS;
            g_FlipState.flipPhase = frMovingToFlip;
            ++g_FlipState.flipAttempts;
        }
        break;

    case frMovingToFlip:
        if (atTarget)
        {
            g_FlipState.targetReachedTime = millis();
            g_FlipState.flipPhase = frHeldFlipped;
        }
        break;

    case frHeldFlipped:
        if (overturned)
        {
            g_FlipState.returnPending = false;
            if (millis() - g_FlipState.targetReachedTime >= FLIP_RETRY_WAIT_MS)
            {
                consolePrintln("Still flipped! Returning to start and retrying.");
                g_FlipState.flipServoTargetPos = FLIP_SERVO_REST_POS;
                g_FlipState.flipPhase = frMovingToRetry;
            }
        }
        else if (millis() - g_FlipState.targetReachedTime >= FLIP_HOLD_AT_TARGET_MS)
        {
            if (!g_FlipState.returnPending)
            {
                g_FlipState.returnPending = true;
                g_FlipState.returnStartTime = millis();
            }
            else if (millis() - g_FlipState.returnStartTime >= FLIP_RETURN_HOLD_MS)
            {
                consolePrintln("Returned to normal! Moving servo back.");
                g_FlipState.returnPending = false;
                g_FlipState.flipServoTargetPos = FLIP_SERVO_REST_POS;
                g_FlipState.flipPhase = frMovingToRest;
            }
        }
        break;

    case frMovingToRetry:
        if (atTarget)
        {
            g_FlipState.retryReturnTime = millis();
            g_FlipState.flipPhase = frRetryWait;
        }
        break;

    case frRetryWait:
        if (!overturned)
        {
            // Clear the episode on the way back to idle, not just when the
            // car reaches the hysteresis band. "Not overturned" only means
            // below FLIP_ANGLE_THRESHOLD_DEG, so a car settling inside the
            // 30-75 degree dead band would otherwise land in frIdle carrying
            // a tiltStartMs from many seconds ago -- tiltTimedOut would be
            // true again on the very next read and the servo would re-fire
            // on a loop.
            g_FlipState.flipPhase = frIdle;
            g_FlipState.tiltStartMs = 0;
        }
        else if (millis() - g_FlipState.retryReturnTime >= FLIP_RETRY_WAIT_MS)
        {
            if (FLIP_MAX_ATTEMPTS != 0 && g_FlipState.flipAttempts >= FLIP_MAX_ATTEMPTS)
            {
                // The servo has had its go and the car is still over. Stop
                // cycling -- it is not working, and repeating it just drains
                // the pack. The servo is already parked at rest (frMovingToRetry
                // put it there); stay idle until the car reads upright again.
                consolePrintln("Flip recovery failed after retries - giving up until upright.");
                g_FlipState.flipGaveUp = true;
                g_FlipState.flipPhase = frIdle;
            }
            else
            {
                consolePrintln("Retrying flip - moving servo to flip position.");
                g_FlipState.flipServoTargetPos = FLIP_SERVO_FLIP_POS;
                g_FlipState.flipPhase = frMovingToFlip;
                ++g_FlipState.flipAttempts;
            }
        }
        break;

    case frMovingToRest:
        if (atTarget)
        {
            consolePrintln("Car returned to position");
            g_FlipState.flipPhase = frIdle;
            g_FlipState.tiltStartMs = 0;
        }
        break;
    }
}

void flipUpdate()
{
    const uint32_t now = millis();
    const uint32_t elapsedMs = now - g_FlipState.lastMpuRead;
    if (elapsedMs < MPU_READ_INTERVAL_MS)
        return;
    g_FlipState.lastMpuRead = now;

    float azu;
    float pitchDeg;
    float rollDeg;
    float gyroPitchRate;
    float gyroRollRate;
    // A sensor that never initialised is treated exactly like one that has
    // stopped answering, so the recovery path below can bring it in late.
    const MpuSampleResult sample = g_FlipState.mpuReady
        ? mpuReadAngles(azu, pitchDeg, rollDeg, gyroPitchRate, gyroRollRate)
        : msReadFailed;

    if (sample != msOk)
    {
        flipHandleBadSample(sample, now);
        return;
    }

    if (!g_FlipState.mpuHealthy)
    {
        consolePrintln("MPU data OK - orientation armed");
        g_FlipState.mpuHealthy = true;
    }
    g_FlipState.mpuBadSamples = 0;

    // Complementary filter: gyro integration for fast/noise-free short-term
    // motion, blended with the accel angle to correct long-term gyro drift.
    // NOTE: mpuPitchDeg/mpuRollDeg are telemetry only (consolePrintTilt) --
    // flip detection uses g_FlipState.mpuTiltDeg below instead, since pitch is
    // range-limited to +/-90 degrees (see the comment above mpuIsOverturned).
    const float dt = elapsedMs / 1000.0f;
    g_FlipState.mpuPitchDeg = COMPLEMENTARY_FILTER_ALPHA * (g_FlipState.mpuPitchDeg + gyroPitchRate * dt)
                        + (1.0f - COMPLEMENTARY_FILTER_ALPHA) * pitchDeg;
    g_FlipState.mpuRollDeg = COMPLEMENTARY_FILTER_ALPHA * (g_FlipState.mpuRollDeg + gyroRollRate * dt)
                        + (1.0f - COMPLEMENTARY_FILTER_ALPHA) * rollDeg;

    // Angle between "up" and the sensor's Z axis -- a single, full-range
    // (0-180 degree) geometric tilt that has no blind spot regardless of which
    // axis the car rotated around, referenced to gravity rather than to the
    // pose the car happened to be in at power-on.
    float upDot = FLIP_UP_AXIS_SIGN * azu;
    upDot = fmaxf(-1.0f, fminf(1.0f, upDot)); // guard acosf against NaN from float rounding past +/-1
    const float rawTiltDeg = acosf(upDot) * 57.2957795f;
    if (!g_FlipState.tiltInitialized)
    {
        // Seed the low-pass from the first sample rather than letting it ramp
        // up from the zero-initialized state: booting inverted should report
        // ~180 degrees immediately, not slide there over the next ~250ms.
        g_FlipState.mpuTiltDeg = rawTiltDeg;
        g_FlipState.tiltInitialized = true;
    }
    else
    {
        g_FlipState.mpuTiltDeg = TILT_LOWPASS_ALPHA * g_FlipState.mpuTiltDeg + (1.0f - TILT_LOWPASS_ALPHA) * rawTiltDeg;
    }

    consolePrintTilt(g_FlipState.mpuPitchDeg, g_FlipState.mpuRollDeg, g_FlipState.mpuTiltDeg, g_FlipState.flipWasActive);

    const bool overturned = mpuIsOverturned();
    if (FLIP_ENABLED)
    {
        if (overturned && !g_FlipState.flipWasActive)
            consolePrintln("Car flipped: starting recovery");

        if (!overturned && g_FlipState.flipWasActive && g_FlipState.flipPhase == frIdle)
            consolePrintln("Car upright: recovery complete");
    }

    g_FlipState.flipWasActive = overturned || g_FlipState.flipPhase != frIdle;

    if (overturned)
    {
        if (g_FlipState.tiltStartMs == 0)
            g_FlipState.tiltStartMs = millis();
    }
    else if (mpuIsNearHome())
    {
        // Only clear the episode once genuinely back upright (hysteresis),
        // so a brief bounce/vibration dip below the trigger angle while
        // still generally flipped doesn't reset the sustained-tilt timer.
        // Genuinely upright is also what re-arms the attempt budget.
        g_FlipState.tiltStartMs = 0;
        g_FlipState.flipAttempts = 0;
        g_FlipState.flipGaveUp = false;
    }

    // The righting motion, when the arm is the thing on that servo. Not a
    // condition on anything measured above: the tilt is tracked, reported and
    // alarmed on identically either way.
    if (FLIP_ENABLED)
        flipRunRecovery(overturned);
}

// Non-blocking servo sweep: advances flipServoPos by 1 degree toward
// flipServoTargetPos, at most once per FLIP_SERVO_STEP_DELAY_MS, instead of
// snapping straight to the target. Called every loop() iteration (not gated
// behind the MPU_READ_INTERVAL_MS check above) so the sweep stays smooth
// regardless of gyro read rate.
void flipStepServo()
{
    // Called unconditionally from loop(); this is where it stops when the
    // knife owns the output. Nothing above ever moved flipServoTargetPos off
    // rest in that case either, but the pin write is the part that must not
    // happen, so the guard goes here rather than at the call site.
    if (!FLIP_ENABLED)
        return;
    if (g_FlipState.flipServoPos == g_FlipState.flipServoTargetPos)
        return;
    const uint32_t now = millis();
    if (now - g_FlipState.flipServoLastStepMs < FLIP_SERVO_STEP_DELAY_MS)
        return;
    g_FlipState.flipServoLastStepMs = now;
    g_FlipState.flipServoPos += (g_FlipState.flipServoTargetPos > g_FlipState.flipServoPos) ? 1 : -1;
    servoSetUs(AUX_SERVO_INDEX, flipServoPosToUs(g_FlipState.flipServoPos));
}

// Sends the actual value flip detection decides on (g_FlipState.mpuTiltDeg,
// see mpuIsOverturned() above) as standard CRSF telemetry, so it shows up as
// a normal sensor on the transmitter instead of only being visible over the
// debug console.
void flipCheckTelemetry()
{
    if (millis() - g_FlipState.lastFlipTelemetryMs < FLIP_TELEMETRY_INTERVAL_MS)
        return;
    g_FlipState.lastFlipTelemetryMs = millis();

    // CRSF attitude frame: pitch/roll/yaw as radians * 10000, big endian.
    // Yaw isn't tracked (no yaw gyro axis is read), and roll is left at 0 --
    // mpuTiltDeg is a single angle-from-upright covering rotation about any
    // axis, so it goes in the pitch slot since that's what OpenTX/EdgeTX
    // label first.
    crsf_sensor_attitude_t crsfAttitude = { 0 };
    const float tiltRad = g_FlipState.mpuTiltDeg * 0.017453293f; // degrees -> radians
    crsfAttitude.pitch = htobe16((int16_t)(tiltRad * 10000.0f));
    crsf.queuePacket(CRSF_SYNC_BYTE, CRSF_FRAMETYPE_ATTITUDE, &crsfAttitude, sizeof(crsfAttitude));

    // Short human-readable flight-mode string so the flip state is visible at
    // a glance, not just as a raw angle. The two fault states matter most:
    // they are the difference between "the car is fine" and "the car has no
    // working orientation sense / has given up", which is otherwise invisible
    // from the transmitter.
    //
    // "CUT" is the knife rather than the orientation state, and "FLIP"/"STUCK"
    // are the recovery sequence rather than the tilt. All of them take priority
    // over OVER/OK, for the same reason: they are one-shot actions on something
    // that cannot be seen from where the car is being driven, so confirming the
    // blade actually went out -- or that the arm has swung and given up -- is
    // worth more here than repeating a tilt angle that is already going out as
    // the attitude frame above. Only one can ever apply, since the knife and
    // the arm are never both live (AUX_SERVO_FUNCTION).
    const char *modeStr;
    if (!g_FlipState.mpuHealthy)
        modeStr = "NOMPU";
    else if (knifeIsCutting())
        modeStr = "CUT";
    else if (FLIP_ENABLED && g_FlipState.flipGaveUp)
        modeStr = "STUCK";
    else if (FLIP_ENABLED && g_FlipState.flipPhase != frIdle)
        modeStr = "FLIP";
    else
        modeStr = mpuIsOverturned() ? "OVER" : "OK";
    crsf.queuePacket(CRSF_SYNC_BYTE, CRSF_FRAMETYPE_FLIGHT_MODE, modeStr, strlen(modeStr) + 1);
}

void flipSetup()
{
    initMpu6050();

    // No orientation calibration to do: tilt is measured against gravity via
    // the sensor's Z axis (see mpuIsOverturned), so there is no boot pose to
    // capture and nothing to average.
    g_FlipState.mpuPitchDeg = 0.0f;
    g_FlipState.mpuRollDeg = 0.0f;
    g_FlipState.mpuTiltDeg = 0.0f;
    g_FlipState.tiltInitialized = false;
    g_FlipState.tiltStartMs = 0;

    // Start unhealthy regardless of whether init succeeded: the sensor has to
    // produce one plausible gravity reading before it is trusted to fire the
    // servo. If it never does, flipUpdate keeps retrying the bus in the
    // background and the servo simply stays at rest.
    g_FlipState.mpuHealthy = false;
    g_FlipState.mpuBadSamples = 0;
    g_FlipState.lastRecoveryAttemptMs = millis();

    g_FlipState.flipPhase = frIdle;
    g_FlipState.flipAttempts = 0;
    g_FlipState.flipGaveUp = false;
    g_FlipState.flipWasActive = false;
    g_FlipState.flipServoPos = FLIP_SERVO_REST_POS;
    g_FlipState.flipServoTargetPos = FLIP_SERVO_REST_POS;
    g_FlipState.flipServoLastStepMs = millis();
    g_FlipState.returnPending = false;

    // Only when the arm is the thing fitted to that output. With asfKnife
    // selected, knifeSetup() drives it home instead and this module must not
    // touch it -- two owners writing the same PWM pin is exactly the desync
    // the outputs.cpp failsafe comments warn about.
    //
    // flipStepServo() only writes the PWM output when flipServoPos changes, so
    // with pos == target already set above it would never fire -- drive the
    // pin to home explicitly here rather than leaving it unset until the first
    // flip event.
    if (FLIP_ENABLED)
        servoSetUs(AUX_SERVO_INDEX, flipServoPosToUs(FLIP_SERVO_REST_POS));
}
