#pragma once

#include "config.h"

// Sleep mode: stop driving the servos once the car has plainly been parked.
//
// A servo holding a position is not free. It hunts around it, draws current
// doing so, and makes a noise -- all of which is wasted on a car sitting
// still. Cutting the pulses lets it go limp, which is what an idle car wants
// and what a parked one can safely have.
//
// WHAT IT NEVER TOUCHES. The throttle is excluded by default, because an ESC
// reads absent pulses as a lost signal and many answer with a beep, a
// re-arm, or a refusal to start until the signal has been clean for a
// while -- a worse idle than the one this is trying to improve. The armed
// trigger output is not a servo and is not involved at all: its interlocks
// are in trigger.cpp and nothing here can reach them.
//
// See config.h section 4 for the thresholds, which outputs are cut, and what
// combination of idle conditions is required.

void sleepUpdate();          // call every loop() iteration
bool sleepActive();          // true while asleep

// Whether this output's pulses are currently being withheld. outputs.cpp
// consults this inside servoSetUs(), so there is no path to a sleeping
// output that can forget to check.
bool sleepSuppressesOutput(unsigned int out);

const char *sleepStateName();   // "AWAKE" / "ASLEEP", for the console
