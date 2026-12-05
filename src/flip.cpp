#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "flip.h"
#include "modes.h"
#include "knife.h"
#include "config.h"

// Both sensors' register sets are below. IMU_TYPE in config.h section 9
// selects between them, and because it is constexpr every dispatch on it
// folds at compile time -- the part that is not fitted contributes no code to
// the binary, only these few constants.

// --- MPU6050 registers ---------------------------------------------------
constexpr uint8_t MPU6050_REG_CONFIG = 0x1A;
constexpr uint8_t MPU6050_REG_GYRO_CONFIG = 0x1B;
constexpr uint8_t MPU6050_REG_ACCEL_CONFIG = 0x1C;
constexpr uint8_t MPU6050_REG_ACCEL_XOUT_H = 0x3B;
constexpr uint8_t MPU6050_REG_PWR_MGMT_1 = 0x6B;
constexpr uint8_t MPU6050_REG_WHO_AM_I = 0x75;

// +/-4g, for the reason given under CTRL1_XL below -- the two parts are set
// to the same range so the health bands in config.h section 9 mean the same
// thing whichever is fitted.
constexpr uint8_t MPU6050_ACCEL_CONFIG_4G = 0x08;
constexpr float MPU6050_ACCEL_SCALE_4G = 8192.0f;    // LSB per g at +/-4g
constexpr float MPU6050_GYRO_SCALE_250DPS = 131.0f;  // LSB per deg/s at +/-250 dps

// --- LSM6DSL registers --------------------------------------------------
constexpr uint8_t LSM6DSL_REG_WHO_AM_I = 0x0F;
constexpr uint8_t LSM6DSL_REG_CTRL1_XL = 0x10;
constexpr uint8_t LSM6DSL_REG_CTRL2_G  = 0x11;
constexpr uint8_t LSM6DSL_REG_CTRL3_C  = 0x12;
constexpr uint8_t LSM6DSL_REG_CTRL8_XL = 0x17;
constexpr uint8_t LSM6DSL_REG_OUTX_L_G = 0x22;

// WHO_AM_I is fixed at 0x6A on every LSM6DSL. The MPU6050 this replaced was
// checked loosely on purpose -- the clones in circulation report all sorts of
// values -- but an exact compare is the right test for this part, and is
// worth more than it looks: the neighbouring ST parts answer with different
// IDs (LSM6DS3 0x69, LSM6DSR 0x6B, LSM6DSO 0x6C) and lay their registers out
// differently. Accepting one of those would not be lenient, it would be
// silently reading the wrong registers and reporting the result as attitude.
constexpr uint8_t LSM6DSL_WHO_AM_I_ID = 0x6A;

// CTRL1_XL = ODR_XL[7:4] | FS_XL[3:2] | LPF1_BW_SEL[1] | BW0_XL[0].
// 0x48 is 104Hz, +/-4g.
//
// +/-4g rather than the tighter +/-2g range: a car sharing a chassis with a
// running motor sees multi-g vibration, and anything that clips the ADC first
// is already lost -- asymmetric clipping biases the measured gravity
// direction and can't be filtered back out. The halved resolution is
// irrelevant against a 75 degree threshold, and the extra headroom keeps the
// magnitude check below honest.
//
// WATCH THE FS_XL ENCODING -- it is not in magnitude order:
//   00 = +/-2g   01 = +/-16g   10 = +/-4g   11 = +/-8g
// so +/-4g is 0b10. The obvious guess of 0b01 selects +/-16g, quartering the
// sensitivity while still producing entirely plausible-looking angles, which
// is exactly the kind of wrong that survives a bench test.
constexpr uint8_t LSM6DSL_CTRL1_XL_104HZ_4G = 0x48;
constexpr float LSM6DSL_ACCEL_SCALE_4G = 8196.72f; // LSB per g (0.122 mg/LSB)

// CTRL2_G = ODR_G[7:4] | FS_G[3:2] | FS_125[1]. 0x40 is 104Hz, +/-245 dps.
// Note 245, not the MPU6050's 250: the scale factor below differs by the same
// proportion, and the two are a matched pair that must change together.
constexpr uint8_t LSM6DSL_CTRL2_G_104HZ_245DPS = 0x40;
constexpr float LSM6DSL_GYRO_SCALE_245DPS = 114.286f; // LSB per deg/s (8.75 mdps/LSB)

// CTRL3_C: BDU (bit 6) | IF_INC (bit 2).
//
// IF_INC is already set at power-on and is what lets the burst read below
// walk from one register to the next. It is rewritten here anyway, so a
// brownout that clears it cannot leave every read returning the same byte
// twelve times over.
//
// BDU is NOT set at power-on, and matters more than it looks. Without it the
// output registers update in the middle of a read, so a 12-byte burst can
// return the low half of one sample and the high half of the next. That does
// not fail -- it returns a wrong number -- and on a 16-bit value split across
// a sample boundary the error lands in the high byte, which is the half that
// decides the angle.
constexpr uint8_t LSM6DSL_CTRL3_C_BDU_IFINC = 0x44;

// CTRL8_XL: LPF2_XL_EN (bit 7), with HPCF_XL[6:5] left at 00 for a cutoff of
// ODR/4 -- about 26Hz at the 104Hz ODR set above. This is the nearest
// equivalent to the ~44Hz digital low-pass the MPU6050 was configured with,
// and is here for the same reason: to keep motor vibration out of the gravity
// vector before it is ever sampled.
constexpr uint8_t LSM6DSL_CTRL8_XL_LPF2_ODR4 = 0x80;

// The LSM6DSL register addresses and the two scale factors above stay here:
// each scale is only correct for the range byte written beside it, so they
// are a matched pair with the hardware rather than something to tune. Every
// orientation setting that IS tunable -- read rate, filter constants, tilt
// thresholds, sensor-health bands, and the flip-recovery motion -- is in
// include/config.h, section 9.

// --- What the selected sensor resolves to --------------------------------
//
// The address and the two scale factors are the only per-sensor values the
// shared code below needs; everything else about the difference is confined
// to imuReadRaw() and imuConfigure().
constexpr uint8_t IMU_ADDR = (IMU_TYPE == imuMpu6050) ? IMU_ADDR_MPU6050
                                                      : IMU_ADDR_LSM6DSL;
constexpr float IMU_ACCEL_SCALE = (IMU_TYPE == imuMpu6050) ? MPU6050_ACCEL_SCALE_4G
                                                           : LSM6DSL_ACCEL_SCALE_4G;
constexpr float IMU_GYRO_SCALE = (IMU_TYPE == imuMpu6050) ? MPU6050_GYRO_SCALE_250DPS
                                                          : LSM6DSL_GYRO_SCALE_245DPS;

// The largest reading the accelerometer can return at the range set above:
// full-scale ADC over LSB-per-g. A threshold at or past it could never fire,
// and the impact trigger would be silently switched off by a number that
// looked perfectly reasonable.
static_assert(!IMPACT_ENABLED || IMPACT_THRESHOLD_G < 32767.0f / IMU_ACCEL_SCALE,
    "IMPACT_THRESHOLD_G (config.h section 7) is beyond what the accelerometer "
    "can measure at its +/-4g range and would never fire. Keep it under 3.9.");
static_assert(!IMPACT_ENABLED || IMPACT_SAMPLE_INTERVAL_MS > 0,
    "IMPACT_SAMPLE_INTERVAL_MS (config.h section 7) of 0 would read the sensor "
    "on every pass of loop() and starve the CRSF link of bus time.");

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

enum ImuSampleResult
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
    bool imuReady;         // device is configured and answering on the bus
    bool imuHealthy;       // ...and the samples it returns are usable gravity readings
    uint8_t imuBadSamples; // consecutive unusable samples, saturating at IMU_FAULT_SAMPLES
    // Last sample as the chip reported it, kept only for the console readout
    // (CONSOLE_IMU_VALUES = ivAccel/ivGyro/...). Valid whenever the bus read
    // succeeded, whether or not the sample then passed the gravity check --
    // the raw numbers are most wanted precisely when it did not.
    bool rawValid;
    int16_t rawAx, rawAy, rawAz;
    int16_t rawGx, rawGy, rawGz;
    float rawMagG;         // total acceleration of that sample, in g
    // Largest rawMagG seen since each was last taken -- one for the impact
    // trigger (config.h section 7), one for the console readout, because
    // each resets it on reading and they read at different times. Peak-held
    // rather than last-sample so a hit cannot fall between two looks.
    float impactPeakG;
    float readoutPeakG;
    uint32_t lastSampleMs; // last imuSample(), at either rate
    uint32_t lastRecoveryAttemptMs;
    float imuPitchDeg;
    float imuRollDeg;
    float imuTiltDeg;      // smoothed angle (degrees) between "up" and the sensor's Z axis
    bool tiltInitialized;  // false until the first sample seeds imuTiltDeg
    uint32_t lastImuRead;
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

static bool imuWriteRegister(uint8_t reg, uint8_t value)
{
    Wire.beginTransmission(IMU_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool imuReadRegisters(uint8_t reg, uint8_t *buf, size_t len)
{
    Wire.beginTransmission(IMU_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0)
        return false;

    if (Wire.requestFrom((int)IMU_ADDR, (int)len) != (int)len)
        return false;

    for (size_t i = 0; i < len; ++i)
    {
        if (!Wire.available())
            return false;
        buf[i] = Wire.read();
    }

    return true;
}

// One burst read, returning the five raw counts the angle maths needs. This
// and imuConfigure() are the entire difference between the two sensors; the
// filtering, health checks and flip logic below never learn which is fitted.
//
// Three things differ, and every one of them fails silently rather than
// loudly if it is got wrong -- byte-swapped or mis-offset samples still vary
// with motion and still pass the gravity magnitude check often enough to look
// like a noisy sensor rather than a wrong one:
//
//   layout   MPU6050 is accel, then a temperature pair, then gyro, so gyro
//            starts at offset 8. LSM6DSL is gyro then accel with no
//            temperature between them, so accel starts at offset 6.
//   order    MPU6050 leads with accel; LSM6DSL leads with GYRO.
//   endian   MPU6050 is big-endian, high byte first. LSM6DSL is LITTLE-endian.
static ImuSampleResult imuReadRaw(int16_t &ax, int16_t &ay, int16_t &az,
                                  int16_t &gx, int16_t &gy, int16_t &gz)
{
    if (IMU_TYPE == imuMpu6050)
    {
        // Accel (0x3B-0x40), temp (0x41-0x42), gyro (0x43-0x48), contiguous.
        uint8_t raw[14];
        if (!imuReadRegisters(MPU6050_REG_ACCEL_XOUT_H, raw, sizeof(raw)))
            return msReadFailed;

        ax = (int16_t)(((uint16_t)raw[0] << 8) | raw[1]);
        ay = (int16_t)(((uint16_t)raw[2] << 8) | raw[3]);
        az = (int16_t)(((uint16_t)raw[4] << 8) | raw[5]);
        gx = (int16_t)(((uint16_t)raw[8] << 8) | raw[9]);
        gy = (int16_t)(((uint16_t)raw[10] << 8) | raw[11]);
        gz = (int16_t)(((uint16_t)raw[12] << 8) | raw[13]);
        return msOk;
    }

    // LSM6DSL: gyro X/Y/Z (0x22-0x27) then accel X/Y/Z (0x28-0x2D).
    uint8_t raw[12];
    if (!imuReadRegisters(LSM6DSL_REG_OUTX_L_G, raw, sizeof(raw)))
        return msReadFailed;

    gx = (int16_t)(((uint16_t)raw[1] << 8) | raw[0]);
    gy = (int16_t)(((uint16_t)raw[3] << 8) | raw[2]);
    gz = (int16_t)(((uint16_t)raw[5] << 8) | raw[4]);
    ax = (int16_t)(((uint16_t)raw[7] << 8) | raw[6]);
    ay = (int16_t)(((uint16_t)raw[9] << 8) | raw[8]);
    az = (int16_t)(((uint16_t)raw[11] << 8) | raw[10]);
    return msOk;
}

// One sample off the sensor into g_FlipState.raw*, with its total
// acceleration folded into the two peak-holds. This is the fast half of
// flipUpdate(): with impact firing on it runs every IMPACT_SAMPLE_INTERVAL_MS,
// and is the only thing that does -- the orientation pipeline below takes
// whichever sample is current at its own, slower tick.
//
// Nothing here is gated on the sample being plausible as gravity, and
// deliberately so: a sample past IMU_ACCEL_VALID_MAX_G is thrown out of the
// orientation pipeline as transient, and a hit is exactly that sample. The
// raw console readout wants it for the same reason.
static ImuSampleResult imuSample()
{
    int16_t ax, ay, az, gx, gy, gz;
    const ImuSampleResult raw = imuReadRaw(ax, ay, az, gx, gy, gz);
    g_FlipState.rawValid = (raw == msOk);
    if (raw != msOk)
        return raw;

    g_FlipState.rawAx = ax;
    g_FlipState.rawAy = ay;
    g_FlipState.rawAz = az;
    g_FlipState.rawGx = gx;
    g_FlipState.rawGy = gy;
    g_FlipState.rawGz = gz;

    const float axf = (float)ax;
    const float ayf = (float)ay;
    const float azf = (float)az;
    const float magG = sqrtf(axf * axf + ayf * ayf + azf * azf) / IMU_ACCEL_SCALE;
    g_FlipState.rawMagG = magG;
    if (IMPACT_ENABLED && magG > g_FlipState.impactPeakG)
        g_FlipState.impactPeakG = magG;
    if (magG > g_FlipState.readoutPeakG)
        g_FlipState.readoutPeakG = magG;
    return msOk;
}

// The orientation pipeline's view of the sample imuSample() left in
// g_FlipState. azu is the Z component of the normalized (unit-length)
// accelerometer vector, i.e. the cosine of the angle between the sensor's Z
// axis and "up" -- used by the gimbal-lock-free tilt calculation below.
// pitchDeg/rollDeg are kept only for the live console readout
// (consolePrintImu); see the comment above imuIsOverturned() for why they are
// NOT used for flip detection.
static ImuSampleResult imuAnglesFromRaw(float &azu, float &pitchDeg, float &rollDeg, float &gyroPitchRate, float &gyroRollRate)
{
    const float axf = (float)g_FlipState.rawAx;
    const float ayf = (float)g_FlipState.rawAy;
    const float azf = (float)g_FlipState.rawAz;
    const float magG = g_FlipState.rawMagG;

    // Gate on the magnitude before normalizing. A sleeping or disconnected
    // sensor returns all zeros, which would otherwise normalize to azu = 0 --
    // indistinguishable from the car genuinely lying on its side at 90
    // degrees. See the sensor health notes above the constants.
    if (magG < IMU_ACCEL_FAULT_MIN_G)
        return msImplausible;
    if (magG < IMU_ACCEL_VALID_MIN_G || magG > IMU_ACCEL_VALID_MAX_G)
        return msTransient;

    azu = (azf / IMU_ACCEL_SCALE) / magG; // magG is guaranteed non-zero by the checks above

    pitchDeg = atan2f(-axf, sqrtf(ayf * ayf + azf * azf)) * 57.2957795f;
    rollDeg = atan2f(ayf, azf) * 57.2957795f;

    // Signs matched to the accel-derived pitch/roll axes above; flip if the
    // board ends up mounted in a non-standard orientation on the chassis.
    gyroPitchRate = -(float)g_FlipState.rawGy / IMU_GYRO_SCALE;
    gyroRollRate = (float)g_FlipState.rawGx / IMU_GYRO_SCALE;
    return msOk;
}

// pitchDeg/rollDeg (used only for the console readout) are a 2-angle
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
// g_FlipState.imuTiltDeg sidesteps this: it's the angle between the sensor's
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
static bool imuIsOverturned()
{
    return g_FlipState.imuTiltDeg > FLIP_ANGLE_THRESHOLD_DEG;
}

// Hysteresis check: only counts as "recovered" once back within a tighter
// band of upright (30 degrees) than the trigger threshold (75), so we don't
// flap in and out of the recovery cycle right at the trigger angle.
static bool imuIsNearHome()
{
    return g_FlipState.imuTiltDeg < FLIP_RECOVERY_HYSTERESIS_DEG;
}

// Register configuration only -- no Wire.begin() and no delay(), so this is
// safe to re-run from the main loop when the sensor has to be brought back
// after a brownout.
//
// Both parts come back from a brownout in a state where they answer the bus
// but return nothing usable, and for both this function is the fix -- which
// is why it doubles as the "wake it back up" path:
//
//   MPU6050  resets into SLEEP. Writing PWR_MGMT_1 clears it.
//   LSM6DSL  has no SLEEP bit; it resets with both ODR fields at zero, which
//            is power-down. Writing CTRL1_XL and CTRL2_G starts it again.
static bool imuConfigure()
{
    // WHO_AM_I is the cheapest liveness test on the bus. What a sane answer
    // looks like differs sharply between the two, and deliberately so.
    uint8_t whoAmI = 0;
    if (!imuReadRegisters(IMU_TYPE == imuMpu6050 ? MPU6050_REG_WHO_AM_I
                                                 : LSM6DSL_REG_WHO_AM_I,
                          &whoAmI, 1))
        return false;

    if (IMU_TYPE == imuMpu6050)
    {
        // Deliberately NOT compared against 0x68: the many MPU6050 clones in
        // circulation report other values, and refusing to run on one would
        // be worse than the check is worth. All 0x00 / all 0xFF is what a
        // hung bus reads back, and that is what this is actually screening
        // for.
        if (whoAmI == 0x00 || whoAmI == 0xFF)
            return false;

        if (!imuWriteRegister(MPU6050_REG_PWR_MGMT_1, 0x00)) // clear SLEEP
            return false;

        imuWriteRegister(MPU6050_REG_CONFIG, 0x03);      // DLPF ~44Hz accel / 42Hz gyro
        imuWriteRegister(MPU6050_REG_GYRO_CONFIG, 0x00); // +/- 250 deg/s
        imuWriteRegister(MPU6050_REG_ACCEL_CONFIG, MPU6050_ACCEL_CONFIG_4G);
        return true;
    }

    // An exact compare is the right test for the LSM6DSL where a loose one is
    // right for the MPU6050 -- see LSM6DSL_WHO_AM_I_ID above. It still
    // catches the all-0x00 / all-0xFF of a hung bus, neither being 0x6A.
    if (whoAmI != LSM6DSL_WHO_AM_I_ID)
        return false;

    // BDU before the ODRs: block-data-update has to be in force before there
    // is any data for a burst read to tear in half.
    if (!imuWriteRegister(LSM6DSL_REG_CTRL3_C, LSM6DSL_CTRL3_C_BDU_IFINC))
        return false;

    imuWriteRegister(LSM6DSL_REG_CTRL8_XL, LSM6DSL_CTRL8_XL_LPF2_ODR4);
    imuWriteRegister(LSM6DSL_REG_CTRL1_XL, LSM6DSL_CTRL1_XL_104HZ_4G);
    imuWriteRegister(LSM6DSL_REG_CTRL2_G, LSM6DSL_CTRL2_G_104HZ_245DPS);
    return true;
}

const char *imuTypeName()
{
    return (IMU_TYPE == imuMpu6050) ? "MPU6050" : "LSM6DSL";
}

static void imuInit()
{
    Wire.begin();
    Wire.setClock(400000);
    delay(50);

    g_FlipState.imuReady = imuConfigure();
}

// Rebuilds the I2C peripheral and re-applies the sensor config. Covers both
// halves of a brownout: the sensor reset back to its power-on state, which on
// the LSM6DSL is both ODRs at zero -- power-down -- and is fixed by
// imuConfigure rewriting CTRL1_XL/CTRL2_G; and a bus left hung by a slave
// holding SDA low through a partial transfer, fixed by tearing the peripheral
// down and back up. Rate-limited and free of delay() so it can run from the
// main loop.
static void imuAttemptRecovery(uint32_t now)
{
    if (now - g_FlipState.lastRecoveryAttemptMs < IMU_RECOVERY_INTERVAL_MS)
        return;
    g_FlipState.lastRecoveryAttemptMs = now;

    Wire.end();
    Wire.begin();
    Wire.setClock(400000);
    g_FlipState.imuReady = imuConfigure();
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
    return g_FlipState.imuHealthy && imuIsOverturned();
}

bool flipGetOrientation(float &pitchDeg, float &rollDeg, float &tiltDeg)
{
    if (!g_FlipState.imuHealthy)
        return false;
    pitchDeg = g_FlipState.imuPitchDeg;
    rollDeg = g_FlipState.imuRollDeg;
    tiltDeg = g_FlipState.imuTiltDeg;
    return true;
}

float flipTakeImpactPeakG()
{
    const float peak = g_FlipState.impactPeakG;
    g_FlipState.impactPeakG = 0.0f;
    return peak;
}

float flipTakeReadoutPeakG()
{
    const float peak = g_FlipState.readoutPeakG;
    g_FlipState.readoutPeakG = 0.0f;
    return peak;
}

bool flipGetRawImu(float &axG, float &ayG, float &azG,
                   float &gxDps, float &gyDps, float &gzDps)
{
    // Gated on the bus read, not on imuHealthy: unlike the angles, a raw
    // sample from a sensor the gravity check has rejected is still a true
    // statement about what the chip said, and is what shows why it was
    // rejected. imuReady covers the never-initialised case, where rawValid
    // has not been written at all.
    if (!g_FlipState.imuReady || !g_FlipState.rawValid)
        return false;
    axG = (float)g_FlipState.rawAx / IMU_ACCEL_SCALE;
    ayG = (float)g_FlipState.rawAy / IMU_ACCEL_SCALE;
    azG = (float)g_FlipState.rawAz / IMU_ACCEL_SCALE;
    gxDps = (float)g_FlipState.rawGx / IMU_GYRO_SCALE;
    gyDps = (float)g_FlipState.rawGy / IMU_GYRO_SCALE;
    gzDps = (float)g_FlipState.rawGz / IMU_GYRO_SCALE;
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

static void flipHandleBadSample(ImuSampleResult result, uint32_t now)
{
    // Dynamic acceleration is normal on a driven car -- the sample tells us
    // nothing about which way is up, but the sensor is fine. Drop it and wait
    // for the next one without touching the fault counter or the state
    // machine; the sustained-tilt timers are millis()-based, so a skipped
    // tick doesn't distort them.
    if (result == msTransient)
        return;

    if (g_FlipState.imuBadSamples < IMU_FAULT_SAMPLES)
    {
        ++g_FlipState.imuBadSamples;
        if (g_FlipState.imuBadSamples < IMU_FAULT_SAMPLES)
            return; // short burst: skip the sample, leave the state machine alone

        // Sustained -- the sensor is not merely bouncing, it is unusable.
        g_FlipState.imuHealthy = false;
        consolePrintln(result == msReadFailed
            ? "IMU not responding - flip recovery disabled, servo parked"
            : "IMU data implausible - flip recovery disabled, servo parked");
        flipAbortToRest();
    }

    imuAttemptRecovery(now);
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
    // Sustained tilt, and the selector allowing the sensor to act on it.
    // Checked at the point of starting a sweep rather than earlier, so a
    // sweep already running is never abandoned half way by the switch being
    // moved -- the arm finishes its stroke and comes home.
    const bool tiltTimedOut = g_FlipState.tiltStartMs != 0
        && auxTriggerAllowsGyro()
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

    // Two clocks. The orientation pipeline runs every IMU_READ_INTERVAL_MS as
    // it always has. With impact firing on, the sensor is also sampled every
    // IMPACT_SAMPLE_INTERVAL_MS in between, for the peak-hold alone: a hit is
    // over in a few tens of milliseconds, and at the pipeline's rate half of
    // them would fall between two reads. The filters below never see the
    // extra samples -- they take whichever one is current at their own tick
    // -- so their time constants, and the fault counting, are unchanged.
    const uint32_t elapsedMs = now - g_FlipState.lastImuRead;
    const bool pipelineTick = elapsedMs >= IMU_READ_INTERVAL_MS;
    const bool impactTick = IMPACT_ENABLED
        && now - g_FlipState.lastSampleMs >= IMPACT_SAMPLE_INTERVAL_MS;
    if (!pipelineTick && !impactTick)
        return;
    g_FlipState.lastSampleMs = now;

    // A sensor that never initialised is treated exactly like one that has
    // stopped answering, so the recovery path below can bring it in late.
    const ImuSampleResult sampled = g_FlipState.imuReady ? imuSample() : msReadFailed;

    if (!pipelineTick)
        return;
    g_FlipState.lastImuRead = now;

    float azu;
    float pitchDeg;
    float rollDeg;
    float gyroPitchRate;
    float gyroRollRate;
    const ImuSampleResult sample = (sampled == msOk)
        ? imuAnglesFromRaw(azu, pitchDeg, rollDeg, gyroPitchRate, gyroRollRate)
        : sampled;

    if (sample != msOk)
    {
        flipHandleBadSample(sample, now);
        return;
    }

    if (!g_FlipState.imuHealthy)
    {
        consolePrintln("IMU data OK - orientation armed");
        g_FlipState.imuHealthy = true;
    }
    g_FlipState.imuBadSamples = 0;

    // Complementary filter: gyro integration for fast/noise-free short-term
    // motion, blended with the accel angle to correct long-term gyro drift.
    // NOTE: imuPitchDeg/imuRollDeg are console readout only (flipGetOrientation) --
    // flip detection uses g_FlipState.imuTiltDeg below instead, since pitch is
    // range-limited to +/-90 degrees (see the comment above imuIsOverturned).
    const float dt = elapsedMs / 1000.0f;
    g_FlipState.imuPitchDeg = COMPLEMENTARY_FILTER_ALPHA * (g_FlipState.imuPitchDeg + gyroPitchRate * dt)
                        + (1.0f - COMPLEMENTARY_FILTER_ALPHA) * pitchDeg;
    g_FlipState.imuRollDeg = COMPLEMENTARY_FILTER_ALPHA * (g_FlipState.imuRollDeg + gyroRollRate * dt)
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
        g_FlipState.imuTiltDeg = rawTiltDeg;
        g_FlipState.tiltInitialized = true;
    }
    else
    {
        g_FlipState.imuTiltDeg = TILT_LOWPASS_ALPHA * g_FlipState.imuTiltDeg + (1.0f - TILT_LOWPASS_ALPHA) * rawTiltDeg;
    }

    const bool overturned = imuIsOverturned();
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
    else if (imuIsNearHome())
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
// behind the IMU_READ_INTERVAL_MS check above) so the sweep stays smooth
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

// Sends the actual value flip detection decides on (g_FlipState.imuTiltDeg,
// see imuIsOverturned() above) as standard CRSF telemetry, so it shows up as
// a normal sensor on the transmitter instead of only being visible over the
// debug console.
void flipCheckTelemetry()
{
    if (millis() - g_FlipState.lastFlipTelemetryMs < FLIP_TELEMETRY_INTERVAL_MS)
        return;
    g_FlipState.lastFlipTelemetryMs = millis();

    // CRSF attitude frame: pitch/roll/yaw as radians * 10000, big endian.
    // Yaw isn't tracked (no yaw gyro axis is read), and roll is left at 0 --
    // imuTiltDeg is a single angle-from-upright covering rotation about any
    // axis, so it goes in the pitch slot since that's what OpenTX/EdgeTX
    // label first.
    crsf_sensor_attitude_t crsfAttitude = { 0 };
    const float tiltRad = g_FlipState.imuTiltDeg * 0.017453293f; // degrees -> radians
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
    if (!g_FlipState.imuHealthy)
        modeStr = "NOIMU";
    else if (knifeIsCutting())
        modeStr = "CUT";
    else if (FLIP_ENABLED && g_FlipState.flipGaveUp)
        modeStr = "STUCK";
    else if (FLIP_ENABLED && g_FlipState.flipPhase != frIdle)
        modeStr = "FLIP";
    else
        modeStr = imuIsOverturned() ? "OVER" : "OK";
    crsf.queuePacket(CRSF_SYNC_BYTE, CRSF_FRAMETYPE_FLIGHT_MODE, modeStr, strlen(modeStr) + 1);
}

void flipSetup()
{
    imuInit();

    // No orientation calibration to do: tilt is measured against gravity via
    // the sensor's Z axis (see imuIsOverturned), so there is no boot pose to
    // capture and nothing to average.
    g_FlipState.imuPitchDeg = 0.0f;
    g_FlipState.imuRollDeg = 0.0f;
    g_FlipState.imuTiltDeg = 0.0f;
    g_FlipState.tiltInitialized = false;
    g_FlipState.tiltStartMs = 0;

    // Start unhealthy regardless of whether init succeeded: the sensor has to
    // produce one plausible gravity reading before it is trusted to fire the
    // servo. If it never does, flipUpdate keeps retrying the bus in the
    // background and the servo simply stays at rest.
    g_FlipState.imuHealthy = false;
    g_FlipState.imuBadSamples = 0;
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
