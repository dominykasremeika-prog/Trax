#pragma once

#include "config.h"

// Hardware selector pads -- solder jumpers the firmware reads once at boot to
// learn how this particular board is wired, for the settings that are a
// property of the HARDWARE rather than of how the car is driven.
//
// Two pads, both on otherwise-dead pins (PB15/PB14 have no ADC channel and
// only TIM1's complementary outputs, which are useless for servo PWM), so
// they cost nothing that any other feature wanted. See target.h for which pad
// is which pin, and config.h section 13 for what each one selects.
//
// The rule both pads follow, and the reason this is safe to fit to an
// existing board: AN OPEN PAD MEANS "USE THE COMPILE-TIME SETTING". A board
// with nothing soldered behaves identically to this firmware without the
// feature at all -- the pads can only ever move a setting away from what
// config.h already says, never silently pick something neither file asked
// for. An unpopulated pull-up resistor cannot strand the board on a protocol
// it was not built for, because the internal pull-up is enabled as well.
//
// Read once, at boot, and never again: these encode how the board is BUILT,
// so re-reading them in loop() would only add a way for RF pickup to change
// the protocol mid-drive. hwConfigRead() must therefore run before anything
// consumes the values.

void hwConfigRead();   // Call early in setup(), right after triggerSetup().

// What the pads resolved to, with the compile-time setting already applied as
// the default for an open pad. Both are safe to call before hwConfigRead(),
// and return the config.h value if they are.
eReceiverProtocol hwConfigProtocol();
bool hwConfigTelemetry();

// Applies the pad-selected protocol to the link. A no-op when the pad agrees
// with what CrsfSerial was constructed with, so the port is only torn down
// and reopened when a jumper actually asked for something else.
//
// MUST be called before any telemetry setting is applied: it ends in
// CrsfSerial::applyProtocolDefaults(), which resets _telemetryEnabled to the
// incoming protocol's default and would undo an earlier
// setTelemetryEnabled(false). See setup() in main.cpp.
void hwConfigApplyProtocol();

// Raw pad states for the boot banner, so a console capture records how the
// board was actually strapped rather than only what the strapping selected --
// "protocol is SBUS" and "pad 0 is bridged" are different facts, and when a
// pad is misread only the pair of them says so. true = bridged to GND.
bool hwConfigPadBridged(unsigned int pad);
// False when this target has no pads defined, or CFG_PADS_ENABLED is off --
// the banner prints "cfg=off" rather than two meaningless zeroes.
bool hwConfigPadsPresent();
