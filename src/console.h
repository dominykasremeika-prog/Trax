#pragma once

// Debug console: plain log lines, live tilt/flip telemetry printing, and the
// fake-CLI/serial-passthrough handling used to reflash the CRSF radio over
// the same UART used for debug logging.

void consoleSetup();
void consolePrintln(const char *msg);
// tiltDeg is the value flip detection actually acts on (angle from upright,
// see flip.cpp); pitchDeg/rollDeg are the Euler telemetry that goes alongside it.
// Does nothing unless the accelerometer output is in its own-line mode
// (CONSOLE_ACCEL_OUTPUT = caLine in config.h, or the "accel" command). In the
// caInline mode consolePrintChannels() reads the same values itself.
void consolePrintTilt(float pitchDeg, float rollDeg, float tiltDeg, bool flipped);

// Live per-channel dump for diagnosing channel mapping/range problems, plus
// the accelerometer readout in caInline mode. Toggled by the "channels"
// console command; CONSOLE_CHANNEL_MONITOR_DEFAULT in config.h sets whether
// it starts on.
void consolePrintChannels();
void checkSerialIn();
