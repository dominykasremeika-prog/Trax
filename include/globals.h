#pragma once

#include <CrsfSerial.h>

// The CRSF link is a single shared resource used by nearly every module
// (channel mixing, telemetry senders, the debug/passthrough console), so it
// lives here rather than being threaded through every function signature.
extern CrsfSerial crsf;

#define CONSOLE_SERIAL Serial1
