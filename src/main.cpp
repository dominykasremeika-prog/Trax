#include <Arduino.h>
#include "config.h"
#include "target.h"
#include "globals.h"
#include "console.h"
#include "battery.h"
#include "outputs.h"
#include "flip.h"
#include "knife.h"
#include "trigger.h"
#include "hwconfig.h"
#include "modes.h"
#include "sleepmode.h"

// Every tunable in this firmware lives in include/config.h -- receiver
// protocol, channel assignment, steering direction and limits, throttle
// ramps, knife, trigger, alarm, telemetry and console. Nothing is configured
// in this file.
//
// The CRSF UART stream and the CrsfSerial object are the one truly global,
// shared resource here (see include/globals.h) -- every other module
// (console.cpp, battery.cpp, outputs.cpp, flip.cpp, trigger.cpp) reaches it
// through the `crsf` extern declared there instead of passing it around.
static HardwareSerial CrsfSerialStream(USART_INPUT);
CrsfSerial crsf(CrsfSerialStream, RECEIVER_PROTOCOL, RECEIVER_BAUD);

void setup()
{
    // Must run before anything else: forces the trigger pin to a driven LOW
    // as early as possible during boot. See trigger.cpp for why that pin gets
    // this treatment and the full arming/interlock design.
    triggerSetup();

    // Resolves the two selector pads (config.h section 13) into the values
    // the calls below consume. After triggerSetup(), which owns the very
    // first instant of boot, and before anything that reads the link.
    hwConfigRead();

    // Protocol BEFORE telemetry, and not the other way round.
    // switchProtocol() ends in applyProtocolDefaults(), which resets
    // _telemetryEnabled to whatever the incoming protocol wants -- so a
    // setTelemetryEnabled(false) made before the switch is silently undone by
    // it. This order is the only one that survives both pads being bridged.
    //
    // Nothing has been received yet, so tearing the port down and reopening
    // it here costs nothing; doing it any later would mean changing the wire
    // format underneath a parser that is mid-frame.
    hwConfigApplyProtocol();

    if (!hwConfigTelemetry())
        crsf.setTelemetryEnabled(false);

    CONSOLE_SERIAL.begin(CONSOLE_BAUD);

    outputsSetup();
    batterySetup();
    // Both of these run in every mode. Which of them actually drives the aux
    // servo is AUX_SERVO_FUNCTION in config.h -- the other returns without
    // touching it, so the ordering here does not decide the owner. flipSetup()
    // still initialises the MPU6050 either way, since the movement alarm in
    // trigger.cpp and the tilt telemetry need it whichever servo is fitted.
    flipSetup();
    knifeSetup();
    consoleSetup();
}

// crsf.loop() is called between the slow steps rather than only at the top,
// because the UART receive buffer is small enough that one pass of this
// function can overrun it.
//
// The core gives each port SERIAL_RX_BUFFER_SIZE bytes (raised to 256 in
// platformio.ini -- it defaults to 64). At the CRSF baud of 420000 the
// receiver fills 64 bytes in 1.5ms, so anything that blocks longer than that
// between drains loses bytes off the end of a frame. The frame then fails its
// CRC, the parser resyncs by shifting a byte at a time, and the channels in
// it never arrive. Several steps here block for longer than that: flipUpdate()
// waits on an I2C burst read from the MPU6050, and consolePrintChannels()
// pushes ~150 bytes at 115200 baud, which stalls for over 10ms once the
// console TX buffer backs up.
//
// This is why the receiver being ExpressLRS rather than SBUS changes anything
// at all here. SBUS runs at 100000 baud and sends a 25 byte frame every 7ms,
// so 64 bytes is 6.4ms of slack and the old single drain per pass was fine.
// CRSF at 420000 with ExpressLRS interleaving link-statistics frames between
// channel frames is four times the byte rate, and the same code that worked
// on SBUS drops frames instead.
void loop()
{
    crsf.loop();
    // Before anything that acts on them: the throttle scale and the aux
    // trigger permissions are inputs to the updates below, not outputs.
    modesUpdate();
    triggerUpdate();
    throttleUpdate();

    crsf.loop();
    flipUpdate();      // orientation always; recovery only under asfFlip
    flipStepServo();   // no-op unless the arm is the servo's owner
    consolePrintImu(); // own-line sensor readout, if CONSOLE_ACCEL_OUTPUT asks for one

    crsf.loop();
    // After the features have had their say, so entering sleep cuts the
    // pulses they have just written rather than racing them.
    sleepUpdate();
    knifeUpdate();
    // Must follow triggerUpdate() above, which is what decides whether the
    // warning is up. Runs every iteration rather than on a change, since the
    // sweep is driven from millis() rather than from packets.
    steeringWarningUpdate(triggerAlarmWarning());
    updateLinkLed();
    checkVbatt();
    flipCheckTelemetry();

    crsf.loop();
    checkSerialIn();
    consolePrintChannels();
    consoleDumpRaw(); // no-op unless a raw capture is armed and full
}
