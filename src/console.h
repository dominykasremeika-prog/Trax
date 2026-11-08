#pragma once

// Debug console: plain log lines, the live channel monitor and orientation
// sensor readout, and the fake-CLI/serial-passthrough handling used to
// reflash the CRSF radio over the same UART used for debug logging.

void consoleSetup();
void consolePrintln(const char *msg);
// Pieces of a log line, for the few lines that carry a number: consolePrint()
// is println() without the line ending, consolePrintValue() is a label and a
// float. They exist so callers do not have to reach for snprintf for a
// single float, which would link ~2KB of stdio into a 64KB part that is over
// 85% full. Finish the line with consolePrintln().
void consolePrint(const char *msg);
void consolePrintValue(const char *before, float value, int decimals);

// Own-line orientation sensor readout: the angles, the raw accelerometer, the
// raw gyro or a combination, per CONSOLE_IMU_VALUES (or the "imu" command).
// Pulls the readings from flip.cpp itself, so it takes nothing. Does nothing
// unless the readout is in its own-line mode (CONSOLE_ACCEL_OUTPUT = caLine
// in config.h, or the "accel" command); in caInline mode
// consolePrintChannels() writes the same fields onto the monitor line.
void consolePrintImu();

// Prints the one-shot raw wire capture once it is full, then disarms. Armed by
// the "raw" console command, or at boot by CONSOLE_RAW_CAPTURE_AT_BOOT. Does
// nothing the rest of the time. Call every loop() iteration.
void consoleDumpRaw();

// Live monitor line for diagnosing link, mapping and range problems: the
// link counters, throttle/steering outputs and knife/trigger states, then the
// orientation readout in caInline mode, then the raw channel values that
// CONSOLE_CHANNEL_VALUES (or the "chvals" command) selects. Toggled by the
// "channels" console command; CONSOLE_CHANNEL_MONITOR_DEFAULT in config.h
// sets whether it starts on.
void consolePrintChannels();
void checkSerialIn();
