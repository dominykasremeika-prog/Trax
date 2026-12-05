#pragma once

#include "config.h"

// Knife servo: a blade on the shared aux servo output, fired from a latch
// switch on the transmitter to cut a wire.
//
// ACTIVE ONLY WHEN AUX_SERVO_FUNCTION IS asfKnife (config.h section 5). That
// output carries either this blade or the anti-flip arm, never both -- see
// flip.h. With asfFlip or asfNone selected, every function here returns
// without touching the servo and the state machine compiles out.
//
// While it is selected this module owns that PWM output outright: outputs.cpp
// deliberately skips it in both packetChannels() and the failsafe path,
// exactly as it does for the anti-flip state machine (see flip.cpp).
//
// Which channel fires it, which end of that channel means "cut", the blade
// positions, the sweep speed, the confirm delay and the stall guard are all
// set in include/config.h (section 6). AUX_SERVO_INDEX -- which physical
// output this is -- is in section 5 alongside the other output indices.

void knifeSetup();
void knifeUpdate(); // switch read + non-blocking servo sweep, call every loop() iteration

// True while the blade is out or on its way out.
bool knifeIsCutting();

// One word for the console monitor. The state that matters is SAFE: the
// safe-start interlock has not seen the latch in its idle position yet, so
// the blade cannot fire however the switch is moved. That is indistinguishable
// from a dead channel or a broken servo unless it is printed.
//
//   OFF   - not selected; the aux servo is the flip arm, or nothing
//   SAFE  - interlock not released (latch has never read firmly idle)
//   ARMED - interlock released, waiting on the latch
//   CUT   - blade driven out
//   STALL - stall guard pulled the blade home with the latch still on
const char *knifeGetState();

// The microseconds currently read from the latch channel, and which channel
// that is, so the monitor can show the number the decision was made from.
int knifeGetLatchUs();
unsigned int knifeGetChannel();

// Commanded blade position in degrees. Worth seeing on its own in
// kcProportional, where the state word alone cannot say how far out it is.
int knifeGetPositionDeg();
