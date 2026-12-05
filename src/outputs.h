#pragma once

#include "config.h"

// CRSF-to-PWM channel mixing, failsafe, link-status LED, and the low level
// PWM primitive shared with the knife servo's own motion control (knife.cpp).
//
// Everything this module can be told to do -- steering direction and travel
// limits, throttle mode, both ramps, the brake ceiling, the reverse dwell,
// the failsafe positions and the output order -- is set in include/config.h
// (sections 3, 4 and 5). Nothing is configured here.

void outputsSetup();
void updateLinkLed();
void throttleUpdate(); // advances the throttle ramp, call every loop() iteration
// The microseconds currently being sent to the ESC, after the brake limit and
// both ramps -- i.e. what the ESC actually sees, not what the stick asked for.
int throttleGetOutputUs();

// Cut or restore the pulses on the outputs sleep mode is configured to hold
// off. Restoring replays the last value each output was commanded while it
// was asleep, because the features that own them only write on a change and
// would otherwise leave a woken servo unpowered. Called by sleepmode.cpp.
void outputsApplySleep(bool asleep);

// Flight recorder for unexplained throttle. The console monitor prints twice
// a second and a surge can fall between two lines, so the peak is held until
// reset rather than having to be caught live. See throttleRecordPeak().
int throttleGetPeakUs();
int throttleGetPeakTargetUs();
int throttleGetPeakChannelUs();
uint32_t throttleGetPeakAgeMs();
uint32_t throttleGetPeakAtMs();
void throttleResetPeak();

// Stick readings refused by the step gate (STICK_MAX_STEP_US).
uint32_t stickGateRejects();
// What the stick (or failsafe) is currently asking the throttle to do, before
// the ramp carries the output towards it. Printed alongside the value above so
// a runaway can be pinned on the input rather than the shaping: if the target
// is already at the extreme the channel is wrong, and if the target is neutral
// while the output is not, the ramp or the PWM is.
int throttleGetTargetUs();
// The last microseconds actually written to a given output pin, by index.
int outputGetUs(unsigned int out);
// Which input channel drives a given output, negative if the channel is
// inverted on the way through. Reported in the boot banner so a console
// capture records what the firmware was actually looking at.
int outputGetMappedChannel(unsigned int out);
void servoSetUs(unsigned int servo, int usec);

// Sweeps the steering left and right while the unattended alarm is about to
// fire, and re-centres it when it is not. Pass triggerAlarmWarning(); call
// every loop() iteration. Safe to call in every state -- it only drives the
// output while the warning is actually up, and only writes the pin on a
// change. See ALARM_WARNING_MS in config.h section 8.
void steeringWarningUpdate(bool active);
