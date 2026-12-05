#include <Arduino.h>
#include "config.h"
#include "target.h"
#include "globals.h"
#include "hwconfig.h"

// See hwconfig.h for what the pads are and the open-pad-means-compile-default
// rule they follow. This file is only how they are read.

static struct
{
    bool read;                          // hwConfigRead() has run
    bool bridged[CFG_PAD_COUNT];        // true = jumper soldered, pad at GND
} s_HwConfig;

#if CFG_PADS_PRESENT
static const uint32_t CFG_PAD_PINS[CFG_PAD_COUNT] = { PIN_CFG_PAD0, PIN_CFG_PAD1 };

// One pad, sampled CFG_PAD_SAMPLES times and decided by majority.
//
// The external 10k pull-up and 100nF to GND on each pad already do the real
// work -- the internal pull-up alone is 30-50k, which is a high impedance
// sitting on a vehicle carrying a 2.5W video transmitter. The majority vote
// is the cheap second line: it costs a few milliseconds once, and it means a
// single sample corrupted by RF pickup cannot decide how the receiver is
// parsed for the rest of the flight.
static bool cfgPadSample(unsigned int pad)
{
    unsigned int low = 0;
    for (unsigned int i = 0; i < CFG_PAD_SAMPLES; ++i)
    {
        if (digitalRead(CFG_PAD_PINS[pad]) == LOW)
            ++low;
        delay(1);
    }
    return low >= CFG_PAD_AGREE;
}
#endif

void hwConfigRead()
{
    for (unsigned int pad = 0; pad < CFG_PAD_COUNT; ++pad)
        s_HwConfig.bridged[pad] = false;

#if CFG_PADS_PRESENT
    if (CFG_PADS_ENABLED)
    {
        for (unsigned int pad = 0; pad < CFG_PAD_COUNT; ++pad)
            pinMode(CFG_PAD_PINS[pad], INPUT_PULLUP);

        // The 10k/100nF on each pad is a 1ms time constant, so a read taken
        // immediately after enabling the pull-up catches the pin partway up
        // and returns a spurious LOW -- i.e. exactly the "jumper fitted" the
        // pad does not have. Wait for it to charge before the first sample.
        delay(CFG_PAD_SETTLE_MS);

        for (unsigned int pad = 0; pad < CFG_PAD_COUNT; ++pad)
            s_HwConfig.bridged[pad] = cfgPadSample(pad);
    }
#endif

    // The whole read blocks for roughly CFG_PAD_SETTLE_MS plus one
    // CFG_PAD_SAMPLES run per pad -- about 15ms as configured. That is longer
    // than the 6ms of CRSF the 256 byte UART buffer holds (see platformio.ini),
    // so some receiver bytes are lost here. It costs nothing: this runs before
    // the link has ever been up, the parser resyncs on the next frame start,
    // and CRSF_FAILSAFE_STAGE1_MS is 300ms. The alternative -- reading the
    // pads later, after the link is established -- would mean the protocol
    // could change out from under a running parser, which is worse.
    s_HwConfig.read = true;
}

eReceiverProtocol hwConfigProtocol()
{
    // Open pad, pads disabled, or asked before hwConfigRead(): whatever
    // config.h section 1 was built with.
    if (!s_HwConfig.read || !s_HwConfig.bridged[CFG_PAD_PROTOCOL])
        return RECEIVER_PROTOCOL;
    return CFG_PAD_PROTOCOL_BRIDGED;
}

bool hwConfigTelemetry()
{
    if (!s_HwConfig.read || !s_HwConfig.bridged[CFG_PAD_TELEMETRY])
        return RECEIVER_TELEMETRY;
    return CFG_PAD_TELEMETRY_BRIDGED;
}

// CrsfSerial::switchProtocol() is private -- the public surface is one setter
// per protocol -- so the enum is mapped to them here rather than in setup().
void hwConfigApplyProtocol()
{
    const eReceiverProtocol want = hwConfigProtocol();
    // getProtocol() never reports rpAuto -- it is a configuration value, and
    // the parser always runs a real one -- so an rpAuto request has to be
    // recognised here rather than compared against it. Asking twice would
    // otherwise restart the probe on every call.
    if (want == rpAuto)
    {
        if (!crsf.isDetecting())
            crsf.setProtocolAuto();
        return;
    }
    if (want == crsf.getProtocol())
        return;

    switch (want)
    {
    case rpAuto:
        crsf.setProtocolAuto();
        break;
    case rpSbus:
        crsf.setProtocolSbus();
        break;
    case rpElrs:
        crsf.setProtocolElrs();
        break;
    case rpCrsf:
    default:
        crsf.setProtocolCrsf();
        break;
    }
}

bool hwConfigPadBridged(unsigned int pad)
{
    if (pad >= CFG_PAD_COUNT)
        return false;
    return s_HwConfig.bridged[pad];
}

bool hwConfigPadsPresent()
{
#if CFG_PADS_PRESENT
    return CFG_PADS_ENABLED;
#else
    return false;
#endif
}
