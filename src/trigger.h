#pragma once

// PB5 "armed trigger" output -- fires an external mechanism that must NEVER
// activate unintentionally. See trigger.cpp for the full safety design.
//
// Summary: PB5 is written LOW the instant triggerSetup() runs (call it
// first, before anything else in setup()), and from then on is only ever
// driven HIGH by triggerUpdate() when an arm switch AND a separate fire
// switch have both been read as firmly ON, over a valid link, for a
// sustained confirm period, following an explicit "arm switch was off at
// boot/reconnect" safe-start check. Any missing link, invalid channel data,
// or the arm switch not being ON drops PB5 back to LOW immediately, with no
// debounce delay on the way down.
//
// With IMPACT_ENABLED (config.h section 7) a hit on the accelerometer over
// IMPACT_THRESHOLD_G can stand in for the fire switch -- but only for the
// fire switch: it needs the same ARMED state, reached the same way, and is
// held until the arm switch is turned off.
//
// Underneath all of that sit two interlocks on the output itself, which
// nothing can be asked for past -- not the switches, and not the unattended
// alarm (config.h section 8), which is off by default:
//
//   ARM_TIMER_MINUTES
//             PB5 cannot go HIGH until this long after power-up. Set in
//              config.h section 7; the clock starts in triggerSetup().
//   LOCKOUT    if the arm channel OR the fire channel is reading ON at either
//              of the two moments that matter -- the first valid frame after
//              power-up, or anywhere in the ARM_TIMER_CHECK_MS window that
//              opens when it expires -- PB5 can never go HIGH again
//              until the board is power cycled. Not configurable.

void triggerSetup();   // MUST be called first, before any other setup() code.
void triggerUpdate();  // Call every loop() iteration.

// One word for the console monitor, mirroring knifeGetState(). SAFESTART is
// the state worth seeing: the interlock has not yet read the arm switch in
// its idle position, so nothing can arm however the switches are moved, and
// that is indistinguishable from a dead channel unless it is printed.
//
//   OFF       - feature compiled out for this target (no DPIN_TRIGGER)
//   LOCKOUT   - arm or fire was on at boot or when the lockout expired;
//               dead until a power cycle
//   NOLINK    - link down or a channel reading outside 900-2100us
//   BOOTWAIT  - inside the boot lockout, so the output is held low
//               whatever the switches say
//   SAFESTART - waiting to see the arm switch idle at least once
//   DISARMED  - safe start satisfied, arm switch not on
//   ARMED     - arm switch confirmed, waiting on the fire switch
//   FIRING    - output driven high
const char *triggerGetState();

// The two switch channels the state above was decided from.
unsigned int triggerGetArmChannel();
unsigned int triggerGetFireChannel();

// True while the unattended alarm is in its final ALARM_WARNING_MS before
// firing on signal loss -- the last chance to switch the transmitter back on.
// outputs.cpp turns this into the steering sweep that makes it visible; see
// steeringWarningUpdate(). Always false until the link has been up long
// enough to qualify (ALARM_LINK_QUALIFY_MS), false once the alarm has
// actually fired, and false on targets with no trigger output.
//
// Also always false when ALARM_ENABLED is false, which is the default: there
// is then no alarm to warn about and the steering is never taken over.
bool triggerAlarmWarning();
