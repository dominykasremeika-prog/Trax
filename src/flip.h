#pragma once

// Anti-flip subsystem: orientation sensing, the Z-axis tilt
// calculation used to decide "is the car flipped", the flip-recovery state
// machine, and the non-blocking servo sweep that carries it out.
//
// Two halves, and only the second is conditional.
//
// ORIENTATION always runs. flipGetOrientation() feeds the movement alarm in
// trigger.cpp, flipCheckTelemetry() puts the tilt angle on the transmitter,
// and console.cpp prints it -- or the raw sample behind it, via
// flipGetRawImu() -- when CONSOLE_ACCEL_OUTPUT / CONSOLE_IMU_VALUES ask for
// it. None of that depends on which servo is fitted.
//
// RECOVERY -- the servo motion that rights the car -- runs only when
// AUX_SERVO_FUNCTION is asfFlip (config.h section 5). The arm and the knife
// blade are the same physical output (AUX_SERVO_INDEX) and cannot both own
// it, so selecting one compiles the other out. Every function below is safe
// to call in either mode; the ones that would move the servo return early.

// Which orientation sensor this build drives, as a word for the boot banner.
// Follows IMU_TYPE in config.h section 9; the driver for the other part is
// not in the binary.
const char *imuTypeName();

void flipSetup();
void flipUpdate();         // gyro/accel read, gated to IMU_READ_INTERVAL_MS internally
void flipStepServo();      // non-blocking servo sweep, call every loop() iteration
void flipCheckTelemetry(); // sends the CRSF telemetry used to monitor flip state

// True whenever the automatic recovery sequence is mid-stroke -- moving the
// arm out, holding it there, or on its way back. Always false unless
// AUX_SERVO_FUNCTION is asfFlip, since the state machine never leaves idle
// when the knife has that output.
//
// Note this is not what keeps RC mixing off the aux servo: outputs.cpp skips
// that output for the whole run whenever a feature owns it, rather than only
// while a sweep is in progress.
bool flipIsActive();

// Whether the car currently reads as overturned. Reported in every mode, not
// just asfFlip: the console readout and the transmitter both show it even
// when there is no arm fitted to do anything about it. False whenever the
// sensor is not producing usable readings.
bool flipIsOverturned();

// Current orientation in degrees: pitch/roll are the Euler telemetry angles,
// tiltDeg is the Z-axis angle from upright that flip detection acts on.
// Returns false if the IMU is not currently producing usable readings, in
// which case none of the outputs are written -- callers must treat that as
// "orientation unknown" rather than "nothing has moved".
bool flipGetOrientation(float &pitchDeg, float &rollDeg, float &tiltDeg);

// The most recent sample as the chip reported it, scaled to g and degrees per
// second but otherwise untouched: the sensor's own axes, no filtering, no
// remapping to the car's pitch/roll. For the console readout only
// (CONSOLE_IMU_VALUES). Returns false if the last bus read failed or the
// sensor never initialised, in which case nothing is written. Unlike
// flipGetOrientation() it does NOT go false when the sample is merely
// implausible as gravity -- that sample is the one worth looking at raw.
bool flipGetRawImu(float &axG, float &ayG, float &azG,
                   float &gxDps, float &gyDps, float &gzDps);

// Largest total acceleration, in g, the sensor has reported since this was
// last called, and resets it -- so each call answers "was there a hit since
// you last asked", whether that is one sample ago or twenty. For the impact
// trigger (config.h section 7), which takes it every pass so that nothing is
// carried over from a time the trigger was not armed. 0 if the sensor has not
// produced a sample in the interval. Not gated on the gravity check: a hit is
// precisely a sample that check throws out.
float flipTakeImpactPeakG();

// The same peak, held separately for the console readout (PEAK_G in the
// accelerometer group), so that the trigger taking its copy every pass does
// not leave the readout with nothing to show. Reset on each call likewise.
float flipTakeReadoutPeakG();
