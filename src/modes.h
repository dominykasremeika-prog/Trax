#pragma once

#include "config.h"

// Two three-position switches on the transmitter, read every loop, that
// change how the car behaves without reflashing it.
//
//   CH_SPEED_MODE    scales the throttle: low, medium, full
//   CH_AUX_TRIGGER   what is allowed to deploy the aux servo: the switch,
//                    the orientation sensor, or either
//
// Both are runtime selections rather than settings, so the console reports
// which position is live and a channel that is missing or unreadable falls
// back to a configured default rather than to whatever position zero happens
// to be. See config.h sections 2, 4 and 5.

// Call once per loop(); reads the channels and logs any change.
void modesUpdate();

// Current positions. Safe to call before modesUpdate() has ever run: both
// report their configured default until a valid reading arrives.
eSpeedMode speedMode();
eAuxTrigger auxTrigger();

// The throttle scale the current speed mode asks for, 0.0-1.0. Always 1.0
// when SPEED_MODES_ENABLED is false, so callers need no second check.
float speedModeScale();

// Whether the aux servo may be deployed by each source right now. Both are
// true when AUX_TRIGGER_SELECTABLE is false, which is the behaviour this
// firmware had before the selector existed.
bool auxTriggerAllowsSwitch();
bool auxTriggerAllowsGyro();

// The scale the ramp times should be multiplied by. Separate from
// speedModeScale() because SPEED_MODE_SCALES_RAMP decides whether the ramps
// follow the travel or stay as configured.
float speedModeRampScale();

// One word each for the console monitor line.
const char *speedModeName();
const char *auxTriggerName();
