#include <Arduino.h>
#include "target.h"
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "knife.h"
#include "trigger.h"
#include "flip.h"
#include "config.h"
#include "hwconfig.h"
#include "modes.h"
#include "sleepmode.h"

static struct
{
    char serialInBuff[64];
    uint8_t serialInBuffLen;
    bool serialEcho;
    bool channelMonitor;
    bool logShiftyBytes;
    uint32_t shiftyDropped;
    // Seeded from config.h section 11, cycled by the "chvals", "accel" and
    // "imu" commands. Held as variables rather than read from config.h at
    // each use so they can be changed on a car that is already flashed --
    // which is the case that matters, since which readout is wanted depends
    // on what is being diagnosed at the time, not on how the firmware was
    // built.
    eConsoleChannels channelValues; // which C<n>= values the monitor line ends with
    eConsoleAccel accelMode;        // where the sensor readout goes
    eConsoleImuValues imuValues;    // what the sensor readout contains

    // One-shot raw capture, armed by the "raw" command. See consoleRawByte().
    // Bounded and printed only once it is full, because dumping every byte as
    // it arrives would put three times the receiver's own data rate onto a
    // console a third of its speed, and the blocking writes that produces
    // would themselves break the parsing being diagnosed.
    bool rawArmed;
    uint8_t rawLen;
    uint8_t rawBuf[CONSOLE_RAW_CAPTURE_BYTES];
    // MICROseconds since the previous byte, capped at 65535. Microseconds and
    // not milliseconds: one byte at 100000 baud 8E2 is 120us, so a whole byte
    // time is invisible at millisecond resolution -- and "is a byte missing
    // from this frame" is exactly the question a capture has to answer. The
    // timestamp is still taken when the byte is read rather than when it
    // arrived, so a backlog drained by a late loop() reads as near-zero gaps;
    // the gaps are meaningful within a burst, which is where the frame
    // structure is.
    uint16_t rawGapUs[CONSOLE_RAW_CAPTURE_BYTES];
    uint32_t rawLastUs;
} s_Console;

// One X/Y/Z triple in the compact form used by every sensor field, e.g.
//   X-66.4/Y-166.3/Z113.2
static void consoleWriteXyz(float x, float y, float z, int decimals)
{
    CONSOLE_SERIAL.write('X');
    CONSOLE_SERIAL.print(x, decimals);
    CONSOLE_SERIAL.print("/Y");
    CONSOLE_SERIAL.print(y, decimals);
    CONSOLE_SERIAL.print("/Z");
    CONSOLE_SERIAL.print(z, decimals);
}

// Writes the orientation sensor readout, whichever fields CONSOLE_IMU_VALUES
// selects, as space-separated KEY=value groups with no lead-in and no line
// ending -- the same text whether it lands on the end of the monitor line
// (caInline) or on a line of its own (caLine), so a capture reads the same
// either way.
//
//   ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE     derived angles: X/Y are the
//        filtered pitch and roll, Z the angle from upright that flip detection
//        acts on. NOIMU means the sensor is not currently returning usable
//        gravity readings, which is a different thing from the car being
//        level and must not be printed as an angle.
//   ACCEL_G=X0.02/Y-0.01/Z0.99 PEAK_G=1.03  raw accelerometer, in g, and the
//        largest total acceleration since the previous line -- what the
//        impact trigger sees, since a hit is over long before the X/Y/Z
//        sample that happens to be current when the line prints.
//   GYRO_DPS=X0.3/Y-1.2/Z0.0                raw gyro, in degrees per second
//
// The raw groups come straight off the chip on its own axes, and print even
// while the firmware has the sensor marked unhealthy: that is when someone
// wants to see them. NOIMU on those means the bus read itself failed.
static void consoleWriteImu()
{
    const eConsoleImuValues what = s_Console.imuValues;
    const bool angles = (what == ivAngles) || (what == ivAll);
    const bool accel  = (what == ivAccel)  || (what == ivAccelGyro) || (what == ivAll);
    const bool gyro   = (what == ivGyro)   || (what == ivAccelGyro) || (what == ivAll);

    if (angles)
    {
        float pitchDeg, rollDeg, tiltDeg;
        CONSOLE_SERIAL.print("ACC=");
        if (!flipGetOrientation(pitchDeg, rollDeg, tiltDeg))
        {
            CONSOLE_SERIAL.print("NOIMU");
        }
        else
        {
            consoleWriteXyz(pitchDeg, rollDeg, tiltDeg, 1);
            CONSOLE_SERIAL.print(" FLIP=");
            CONSOLE_SERIAL.print(flipIsOverturned() ? "TRUE" : "FALSE");
        }
    }

    if (!accel && !gyro)
        return;

    float axG, ayG, azG, gxDps, gyDps, gzDps;
    const bool rawOk = flipGetRawImu(axG, ayG, azG, gxDps, gyDps, gzDps);
    if (accel)
    {
        if (angles)
            CONSOLE_SERIAL.write(' ');
        CONSOLE_SERIAL.print("ACCEL_G=");
        if (rawOk)
            consoleWriteXyz(axG, ayG, azG, 2);
        else
            CONSOLE_SERIAL.print("NOIMU");
        CONSOLE_SERIAL.print(" PEAK_G=");
        CONSOLE_SERIAL.print(flipTakeReadoutPeakG(), 2);
    }
    if (gyro)
    {
        if (angles || accel)
            CONSOLE_SERIAL.write(' ');
        CONSOLE_SERIAL.print("GYRO_DPS=");
        if (rawOk)
            consoleWriteXyz(gxDps, gyDps, gzDps, 1);
        else
            CONSOLE_SERIAL.print("NOIMU");
    }
}

void consolePrintln(const char *msg)
{
    CONSOLE_SERIAL.println(msg);
}

// Collects the first CONSOLE_RAW_CAPTURE_BYTES bytes off the wire after "raw",
// then prints them as hex with the inter-byte gap in milliseconds. Runs from
// inside the receive drain, so it only ever stores -- the printing happens in
// consoleDumpRaw() from loop().
//
// This exists for the case no other diagnostic covers: a protocol that will
// not decode at all. The frame counters say THAT nothing decodes; only the
// bytes themselves say what is actually arriving, and the format is
// recognisable on sight -- SBUS is 0x0F then 24 bytes ending 0x00, repeating
// with a gap every 25; CRSF is 0xC8 followed by a length byte; a baud or
// parity mismatch is neither, and shows as bytes with no repeating structure.
static void consoleRawByte(uint8_t b, uint32_t sinceLastByte)
{
    (void)sinceLastByte; // millisecond resolution is too coarse here
    if (!s_Console.rawArmed || s_Console.rawLen >= CONSOLE_RAW_CAPTURE_BYTES)
        return;
    const uint32_t now = micros();
    const uint32_t gap = (s_Console.rawLen == 0) ? 0 : (now - s_Console.rawLastUs);
    s_Console.rawLastUs = now;
    s_Console.rawGapUs[s_Console.rawLen] = (gap > 65535) ? 65535 : (uint16_t)gap;
    s_Console.rawBuf[s_Console.rawLen] = b;
    ++s_Console.rawLen;
}

// Prints a full capture, once, and disarms. Called from loop() so the blocking
// console writes happen nowhere near the receive path.
void consoleDumpRaw()
{
    if (!s_Console.rawArmed || s_Console.rawLen < CONSOLE_RAW_CAPTURE_BYTES)
        return;
    s_Console.rawArmed = false;

    CONSOLE_SERIAL.print("RAW ");
    CONSOLE_SERIAL.print(crsf.getProtocolName());
    CONSOLE_SERIAL.print(" baud=");
    CONSOLE_SERIAL.print(crsf.getBaud(), DEC);
    CONSOLE_SERIAL.println(" (byte:gap_us, oldest first)");

    for (uint8_t i = 0; i < s_Console.rawLen; ++i)
    {
        // A gap is what separates one frame from the next, so it is printed
        // alongside every byte rather than only the bytes: where the gaps
        // fall is what identifies the frame length, and a capture with no
        // gaps at all means loop() is draining a backlog rather than
        // keeping up with the wire.
        if (s_Console.rawBuf[i] < 0x10)
            CONSOLE_SERIAL.write('0');
        CONSOLE_SERIAL.print(s_Console.rawBuf[i], HEX);
        CONSOLE_SERIAL.write(':');
        CONSOLE_SERIAL.print(s_Console.rawGapUs[i], DEC);
        if ((i % 10) == 9)
            CONSOLE_SERIAL.println();
        else
            CONSOLE_SERIAL.write(' ');
    }
    CONSOLE_SERIAL.println();
    CONSOLE_SERIAL.println("RAW end");
}

void consolePrint(const char *msg)
{
    CONSOLE_SERIAL.print(msg);
}

void consolePrintValue(const char *before, float value, int decimals)
{
    CONSOLE_SERIAL.print(before);
    CONSOLE_SERIAL.print(value, decimals);
}

// Called from loop() rather than from inside flipUpdate(), and deliberately
// not gated on the sample being good: a sensor the gravity check is rejecting
// is exactly what the raw modes exist to show, and the angle mode should say
// NOIMU on its own line just as it does on the monitor line rather than go
// silent. Readings are at most one IMU_READ_INTERVAL_MS old, against a print
// interval five times that.
void consolePrintImu()
{
    static uint32_t lastConsoleReportMs = 0;
    // caInline puts the same readout on the channel monitor line instead, so
    // this standalone line is caLine only -- printing both would double the
    // console traffic to say the same thing twice.
    if (s_Console.accelMode != caLine)
        return;
    if (millis() - lastConsoleReportMs < CONSOLE_ACCEL_INTERVAL_MS)
        return;
    lastConsoleReportMs = millis();

    consoleWriteImu();
    CONSOLE_SERIAL.println();
}

// The channels this firmware is actually listening to, as a bit per channel
// (bit 0 = C1), for the ccMapped readout. Recomputed per line rather than
// once at boot because it is cheap and the getters are the single source of
// truth for what is mapped -- knifeGetChannel() in particular answers CH_NONE
// when the knife is compiled out, which is exactly the channel that should
// then vanish from the list.
static uint16_t consoleMappedChannelMask()
{
    const int chans[] = {
        outputGetMappedChannel(THROTTLE_OUTPUT_INDEX),
        outputGetMappedChannel(STEERING_OUTPUT_INDEX),
        (int)knifeGetChannel(),
        (int)triggerGetArmChannel(),
        (int)triggerGetFireChannel(),
    };
    uint16_t mask = 0;
    for (unsigned int i = 0; i < sizeof(chans) / sizeof(chans[0]); ++i)
    {
        if (chans[i] >= 1 && chans[i] <= 16)
            mask |= (uint16_t)(1u << (chans[i] - 1));
    }
    return mask;
}

// Live dump of every decoded channel, in the same microseconds the rest of
// the firmware acts on -- the ground truth for "which channel is my switch
// actually on, and what value does it send". Toggle with the "channels"
// console command. Rate limited because SBUS delivers a frame every 7ms and
// printing all 16 channels that often would swamp the link.
//
// On by default. A receiver that is not delivering channels looks exactly
// like a receiver that is not connected, and the difference is only visible
// here -- so the monitor has to be running before anyone thinks to ask for
// it, not after.
void consolePrintChannels()
{
    static uint32_t lastChannelReportMs = 0;
    if (!s_Console.channelMonitor)
        return;
    if (millis() - lastChannelReportMs < CONSOLE_CHANNEL_MONITOR_INTERVAL_MS)
        return;
    lastChannelReportMs = millis();

    CONSOLE_SERIAL.print(crsf.getProtocolName());
    CONSOLE_SERIAL.print(crsf.isLinkUp() ? " UP  " : " DOWN ");

    // Wire-level counters first: which of these is moving says whether the
    // problem is the cable, the baud rate, the RF link or the mapping. See
    // the getters in CrsfSerial.h for how to read the combinations.
    CONSOLE_SERIAL.print("B=");
    CONSOLE_SERIAL.print(crsf.getBytesReceived(), DEC);
    CONSOLE_SERIAL.print(" F=");
    CONSOLE_SERIAL.print(crsf.getGoodFrames(), DEC);
    CONSOLE_SERIAL.print(" CRCERR=");
    CONSOLE_SERIAL.print(crsf.getCrcErrors(), DEC);
    CONSOLE_SERIAL.print(" CH=");
    CONSOLE_SERIAL.print(crsf.getChannelsFrames(), DEC);
    CONSOLE_SERIAL.print(" SHORT=");
    CONSOLE_SERIAL.print(crsf.getShortFrames(), DEC);

    // SBUS only, and 0 everywhere else: frames the glitch filter refused
    // because too many channels moved at once to be a hand on a stick. A
    // filter whose work cannot be seen is a filter nobody can tell is
    // misbehaving, and this one can refuse real input if its threshold is
    // set too low -- so the count is on the line next to the frames it came
    // out of. See SBUS_GLITCH_JUMP_US in config.h section 12.
    CONSOLE_SERIAL.print(" GLITCH=");
    CONSOLE_SERIAL.print(crsf.getGlitchFrames(), DEC);
    if (crsf.isRfLinkDown())
        CONSOLE_SERIAL.print(" RFDOWN");

    const crsfLinkStatistics_t *link = crsf.getLinkStatistics();
    CONSOLE_SERIAL.print(" LQ=");
    CONSOLE_SERIAL.print(link->uplink_Link_quality, DEC);
    CONSOLE_SERIAL.print(" RSSI=-");
    CONSOLE_SERIAL.print(link->uplink_RSSI_1, DEC);

    // The commanded throttle alongside the raw channels: the gap between the
    // two is every limit and ramp in outputs.cpp, which is exactly what you
    // need to see when the car will not do what the stick is asking for.
    // THR_TGT is what the channel is asking for and THR_OUT is what the ESC
    // is being sent, so a runaway lands on one side of that pair or the other.
    CONSOLE_SERIAL.print(" THR_TGT=");
    CONSOLE_SERIAL.print(throttleGetTargetUs(), DEC);
    CONSOLE_SERIAL.print(" THR_OUT=");
    CONSOLE_SERIAL.print(throttleGetOutputUs(), DEC);
    // The two runtime mode switches. Without these on the line, a car that
    // is slower than expected or a blade that will not fire by hand look
    // like faults rather than like a switch in the wrong position.
    CONSOLE_SERIAL.print(" SLP=");
    CONSOLE_SERIAL.print(sleepStateName());

    CONSOLE_SERIAL.print(" SPD=");
    CONSOLE_SERIAL.print(speedModeName());
    CONSOLE_SERIAL.print(" AUXTRG=");
    CONSOLE_SERIAL.print(auxTriggerName());

    CONSOLE_SERIAL.print(" STR_OUT=");
    CONSOLE_SERIAL.print(outputGetUs(STEERING_OUTPUT_INDEX), DEC);

    // The flight recorder. THR_OUT above is the output right now, which is
    // no use for a surge that is over before the next line prints; this is
    // the furthest it ever went, with what the firmware believed it had been
    // told at that moment. A peak well away from neutral with ch= sitting at
    // neutral is the whole diagnosis: the output moved without the channel
    // asking it to. Clear it with the "thrpeak" command.
    CONSOLE_SERIAL.print(" THR_PK=");
    CONSOLE_SERIAL.print(throttleGetPeakUs(), DEC);
    CONSOLE_SERIAL.print("(tgt=");
    CONSOLE_SERIAL.print(throttleGetPeakTargetUs(), DEC);
    CONSOLE_SERIAL.print(" ch=");
    CONSOLE_SERIAL.print(throttleGetPeakChannelUs(), DEC);
    CONSOLE_SERIAL.print(" age=");
    CONSOLE_SERIAL.print(throttleGetPeakAgeMs(), DEC);
    CONSOLE_SERIAL.print(" at=");
    CONSOLE_SERIAL.print(throttleGetPeakAtMs() / 1000, DEC);
    CONSOLE_SERIAL.print("s)");
    CONSOLE_SERIAL.print(" STICKREJ=");
    CONSOLE_SERIAL.print(stickGateRejects(), DEC);

    // The latch channel and what the knife made of it. SAFE here means the
    // interlock is still holding the blade regardless of the switch.
    CONSOLE_SERIAL.print(" KNIFE=");
    CONSOLE_SERIAL.print(knifeGetState());
    CONSOLE_SERIAL.print("(c");
    CONSOLE_SERIAL.print(knifeGetChannel(), DEC);
    CONSOLE_SERIAL.write('=');
    CONSOLE_SERIAL.print(knifeGetLatchUs(), DEC);
    // The commanded angle, because in kcProportional the state word cannot
    // say how far out the blade is and the channel value alone does not say
    // where that maps to.
    CONSOLE_SERIAL.print(" pos=");
    CONSOLE_SERIAL.print(knifeGetPositionDeg(), DEC);
    CONSOLE_SERIAL.write(')');

    // Same for the armed-trigger path, and for the same reason: SAFESTART is
    // invisible from the outside and looks exactly like a broken switch.
    CONSOLE_SERIAL.print(" TRIG=");
    CONSOLE_SERIAL.print(triggerGetState());
    CONSOLE_SERIAL.print("(arm c");
    CONSOLE_SERIAL.print(triggerGetArmChannel(), DEC);
    CONSOLE_SERIAL.print(" fire c");
    CONSOLE_SERIAL.print(triggerGetFireChannel(), DEC);
    CONSOLE_SERIAL.write(')');

    // Orientation on the same line as the channels, when asked for. This is
    // the mode that costs nothing: the line is being printed anyway, so the
    // readings ride along for ~30 characters instead of a second line at its
    // own rate. See CONSOLE_ACCEL_OUTPUT in config.h section 11.
    if (s_Console.accelMode == caInline)
    {
        CONSOLE_SERIAL.write(' ');
        consoleWriteImu();
    }

    // The raw channel values last, and only the ones CONSOLE_CHANNEL_VALUES
    // asks for: none, the handful the firmware is mapped to, or all sixteen.
    // Last because they are the bulk of the line -- ~110 characters for all
    // sixteen -- and the fields that say whether the link is even up should
    // not scroll off the right edge behind them.
    if (s_Console.channelValues != ccNone)
    {
        const uint16_t mask = (s_Console.channelValues == ccMapped)
            ? consoleMappedChannelMask() : 0xFFFF;
        for (unsigned int ch = 1; ch <= 16; ++ch)
        {
            if (!(mask & (1u << (ch - 1))))
                continue;
            CONSOLE_SERIAL.print(" C");
            CONSOLE_SERIAL.print(ch, DEC);
            CONSOLE_SERIAL.write('=');
            CONSOLE_SERIAL.print(crsf.getChannel(ch), DEC);
        }
    }
    CONSOLE_SERIAL.println();
}

// A shifty byte is any byte the CRSF parser could not fit into a frame --
// usually ExpressLRS log output, which it writes onto the same pad as the
// channel data.
//
// This must never block, and it used to. It is called from inside
// shiftRxBuffer(), which runs inside the parser's own `while (available())`
// drain loop, and CONSOLE_SERIAL runs at 115200 against a CRSF link at
// 420000: 87us to push one byte out versus 2.4us for another to arrive.
// Print::write() spins once the TX buffer is full, so every byte forwarded
// from a resync let 36 more pile up in the receive buffer -- which overran
// it, which corrupted the next frame, which produced more shifty bytes. Once
// that started it sustained itself and the link never came back.
//
// So forward only what fits in the buffer right now and drop the rest, and
// keep the feature off by default: ELRS log spam interleaved into the channel
// monitor makes the one diagnostic that matters unreadable. "log" turns it on.
static void crsfShiftyByte(uint8_t b)
{
    if (!s_Console.logShiftyBytes)
        return;
    if (CONSOLE_SERIAL.availableForWrite() <= 0)
    {
        ++s_Console.shiftyDropped;
        return;
    }
    CONSOLE_SERIAL.write(b);
}

static bool handleSerialCommand(char *cmd)
{
    // Fake a CRSF RX on UART6
    bool prompt = true;
    if (strcmp(cmd, "#") == 0)
    {
        CONSOLE_SERIAL.println("Fake CLI Mode, type 'exit' or 'help' to do nothing\r\n");
        s_Console.serialEcho = true;
    }

    else if (strcmp(cmd, "serial") == 0)
        CONSOLE_SERIAL.println("serial 5 64 0 0 0 0\r\n");

    else if (strcmp(cmd, "channels") == 0)
    {
        s_Console.channelMonitor = !s_Console.channelMonitor;
        CONSOLE_SERIAL.println(s_Console.channelMonitor
            ? "Channel monitor ON" : "Channel monitor OFF");
    }

    else if (strcmp(cmd, "thrpeak") == 0)
    {
        throttleResetPeak();
        CONSOLE_SERIAL.println("Throttle peak recorder cleared");
    }

    else if (strcmp(cmd, "raw") == 0)
    {
        s_Console.rawLen = 0;
        s_Console.rawLastUs = 0;
        s_Console.rawArmed = true;
        CONSOLE_SERIAL.println("Raw capture armed - waiting for bytes");
    }

    else if (strcmp(cmd, "chvals") == 0)
    {
        // Cycles through the three answers to "which channel values do I want
        // on the line": none, the mapped ones, all sixteen. See
        // CONSOLE_CHANNEL_VALUES.
        s_Console.channelValues = (s_Console.channelValues == ccNone)   ? ccMapped
                                : (s_Console.channelValues == ccMapped) ? ccAll
                                                                        : ccNone;
        CONSOLE_SERIAL.println(
            (s_Console.channelValues == ccNone)   ? "Channel values OFF"
          : (s_Console.channelValues == ccMapped) ? "Channel values ON, mapped channels only"
                                                  : "Channel values ON, all 16");
    }

    else if (strcmp(cmd, "accel") == 0)
    {
        // Cycles rather than toggles, because there are three useful answers
        // to "where do I want the sensor readout in this capture": nowhere,
        // on the channel line, or on its own faster line. See
        // CONSOLE_ACCEL_OUTPUT. What the readout contains is "imu" below.
        s_Console.accelMode = (s_Console.accelMode == caOff)    ? caInline
                            : (s_Console.accelMode == caInline) ? caLine
                                                                : caOff;
        CONSOLE_SERIAL.println(
            (s_Console.accelMode == caOff)    ? "Sensor readout OFF"
          : (s_Console.accelMode == caInline) ? "Sensor readout ON, on the channel monitor line"
                                              : "Sensor readout ON, own line");
    }

    else if (strcmp(cmd, "imu") == 0)
    {
        // Cycles what the sensor readout contains, in the order of
        // eConsoleImuValues: angles, raw accel, raw gyro, both raw, all.
        // See CONSOLE_IMU_VALUES. Placement is "accel" above; this changes
        // nothing on its own while that is off.
        s_Console.imuValues = (s_Console.imuValues == ivAngles)    ? ivAccel
                            : (s_Console.imuValues == ivAccel)     ? ivGyro
                            : (s_Console.imuValues == ivGyro)      ? ivAccelGyro
                            : (s_Console.imuValues == ivAccelGyro) ? ivAll
                                                                   : ivAngles;
        CONSOLE_SERIAL.print("Sensor readout shows ");
        CONSOLE_SERIAL.print(
            (s_Console.imuValues == ivAngles)    ? "angles"
          : (s_Console.imuValues == ivAccel)     ? "raw accelerometer"
          : (s_Console.imuValues == ivGyro)      ? "raw gyro"
          : (s_Console.imuValues == ivAccelGyro) ? "raw accelerometer + gyro"
                                                 : "angles + raw accelerometer + gyro");
        CONSOLE_SERIAL.println(s_Console.accelMode == caOff
            ? " (readout is OFF -- \"accel\" turns it on)" : "");
    }

    else if (strcmp(cmd, "log") == 0)
    {
        s_Console.logShiftyBytes = !s_Console.logShiftyBytes;
        CONSOLE_SERIAL.print(s_Console.logShiftyBytes
            ? "Receiver log passthrough ON, dropped so far: "
            : "Receiver log passthrough OFF, dropped so far: ");
        CONSOLE_SERIAL.println(s_Console.shiftyDropped, DEC);
    }

    else if (strcmp(cmd, "get serialrx_provider") == 0)
        CONSOLE_SERIAL.println("serialrx_provider = CRSF\r\n");

    else if (strcmp(cmd, "get serialrx_inverted") == 0)
        CONSOLE_SERIAL.println("serialrx_inverted = OFF\r\n");

    else if (strcmp(cmd, "get serialrx_halfduplex") == 0)
        CONSOLE_SERIAL.println("serialrx_halfduplex = OFF\r\n");

    else if (strncmp(cmd, "serialpassthrough 5 ", 20) == 0)
    {
        CONSOLE_SERIAL.println("Passthrough serial 5");
        // Force a reboot command since we want to send the reboot
        // at 420000 then switch to what the user wanted
        const uint8_t rebootcmd[] = { 0xEC,0x04,0x32,0x62,0x6c,0x0A };
        crsf.write(rebootcmd, sizeof(rebootcmd));

        unsigned int baud = atoi(cmd+20);
        crsf.setPassthroughMode(true, baud);
        s_Console.serialEcho = false;
        return false;
    }

    else
        prompt = false;

    if (prompt)
        CONSOLE_SERIAL.print("# ");

    return true;
}

static void checkSerialInPassthrough()
{
    static uint32_t lastData = 0;
    static bool LED = false;
    bool gotData = false;

    // Simple data passthrough from in to crsf
    unsigned int avail;
    while ((avail = Serial.available()) != 0)
    {
        uint8_t buf[16];
        avail = Serial.readBytes((char *)buf, min(sizeof(buf), avail));
        crsf.write(buf, avail);
        digitalWrite(DPIN_LED, LED);
        LED = !LED;
        gotData = true;
    }

    // If longer than X seconds since last data, switch out of passthrough
    if (gotData || !lastData)
        lastData = millis();
    else if (millis() - lastData > 3000)
    {
        lastData = 0;
        digitalWrite(DPIN_LED, HIGH ^ LED_INVERTED);
        delay(250);
        digitalWrite(DPIN_LED, LOW ^ LED_INVERTED);
        crsf.setPassthroughMode(false);
    }
}

// Commands arrive on either port. They used to be read from Serial (the USB
// CDC) alone while every reply went out on CONSOLE_SERIAL, so on a board whose
// USB is not enumerated -- a bare CH340 on the console pins, which is how this
// is usually hooked up on the bench -- the console was output only and
// "channels" could not be typed at all.
static void consoleReadCommandByte(char c)
{
    if (s_Console.serialEcho && c != '\n')
        CONSOLE_SERIAL.write(c);

    if (c == '\r' || c == '\n')
    {
        if (s_Console.serialInBuffLen != 0)
        {
            CONSOLE_SERIAL.write('\n');
            CONSOLE_SERIAL.flush();
            s_Console.serialInBuff[s_Console.serialInBuffLen] = '\0';
            handleSerialCommand(s_Console.serialInBuff);
            s_Console.serialInBuffLen = 0;
        }
        return;
    }

    s_Console.serialInBuff[s_Console.serialInBuffLen++] = c;
    // if the buffer fills without getting a newline, just reset
    if (s_Console.serialInBuffLen >= sizeof(s_Console.serialInBuff))
        s_Console.serialInBuffLen = 0;
}

static void checkSerialInNormal()
{
    while (CONSOLE_SERIAL.available())
        consoleReadCommandByte(CONSOLE_SERIAL.read());

    while (Serial.available())
        consoleReadCommandByte(Serial.read());
}

void checkSerialIn()
{
    if (crsf.getPassthroughMode())
        checkSerialInPassthrough();
    else
        checkSerialInNormal();
}

void consoleSetup()
{
    // Autodetect settles after the banner has printed, so the banner cannot
    // report it; this is how the console says which link was found.
    crsf.onProtocolDetected = [](eReceiverProtocol found) {
        CONSOLE_SERIAL.print("Receiver detected: ");
        CONSOLE_SERIAL.println(
            (found == rpSbus) ? "SBUS"
          : (found == rpElrs) ? "ELRS/CRSF"
                              : "CRSF");
    };

    crsf.onShiftyByte = &crsfShiftyByte;
    crsf.onRawByte = &consoleRawByte;
    s_Console.rawArmed = CONSOLE_RAW_CAPTURE_AT_BOOT;
    s_Console.rawLen = 0;
    s_Console.rawLastUs = 0;
    s_Console.logShiftyBytes = CONSOLE_LOG_RECEIVER_DEFAULT;

    // See consolePrintChannels(). Toggle with "channels"; the C<n>= list on
    // the end of the line cycles with "chvals".
    s_Console.channelMonitor = CONSOLE_CHANNEL_MONITOR_DEFAULT;
    s_Console.channelValues = CONSOLE_CHANNEL_VALUES;

    // Where the sensor readout goes and what is in it -- see
    // CONSOLE_ACCEL_OUTPUT and CONSOLE_IMU_VALUES. Cycle with "accel" / "imu".
    s_Console.accelMode = CONSOLE_ACCEL_OUTPUT;
    s_Console.imuValues = CONSOLE_IMU_VALUES;

    // Banner, so a capture of this port says which build and which link
    // settings produced the lines under it. Without it there is no way to
    // tell a stale flash from a live one.
    // The build stamp is first, and it is the one field here that says
    // something about the firmware rather than the car: it is how a capture
    // proves WHICH binary produced it. Without it a board that silently
    // failed to take an upload is indistinguishable from one that took it and
    // behaved the same, which is a trap worth one string literal to avoid.
    CONSOLE_SERIAL.println();
    CONSOLE_SERIAL.print("BOOT build=" __DATE__ " " __TIME__ " proto=");
    if (crsf.isDetecting())
        CONSOLE_SERIAL.print("AUTO/");
    CONSOLE_SERIAL.print(crsf.getProtocolName());
    CONSOLE_SERIAL.print(" baud=");
    CONSOLE_SERIAL.print(crsf.getBaud(), DEC);
    CONSOLE_SERIAL.print(" telem=");
    CONSOLE_SERIAL.print(crsf.getTelemetryEnabled() ? "on" : "off");
    CONSOLE_SERIAL.print(" thr_ch=");
    CONSOLE_SERIAL.print(outputGetMappedChannel(THROTTLE_OUTPUT_INDEX), DEC);
    CONSOLE_SERIAL.print(" str_ch=");
    CONSOLE_SERIAL.print(outputGetMappedChannel(STEERING_OUTPUT_INDEX), DEC);

    // Which feature has the aux servo. This is a compile-time choice, so the
    // banner is the only place a capture records which of the two firmwares
    // is actually on the board -- and "the knife does nothing" looks identical
    // to a broken switch until you can see that the arm was selected instead.
    CONSOLE_SERIAL.print(" aux=");
    CONSOLE_SERIAL.print((AUX_SERVO_FUNCTION == asfKnife) ? "knife"
                       : (AUX_SERVO_FUNCTION == asfFlip)  ? "flip"
                                                          : "none");

    // How the board is strapped, as the raw pad states rather than only as
    // the settings they chose. "proto=SBUS cfg=--" is a firmware built for
    // SBUS; "proto=SBUS cfg=X-" is a jumper that chose it. Those are
    // different faults -- a wrong build versus a wrong or bridged-by-accident
    // pad -- and they look identical from proto= alone. First character is
    // pad 0, second is pad 1; X is bridged to GND, - is open. "off" means
    // this board has no pads, or CFG_PADS_ENABLED is false, in which case
    // every setting above came from config.h.
    // Which orientation sensor the driver in this binary is talking to. A
    // build flashed with the wrong IMU_TYPE looks exactly like a dead sensor
    // from every other line -- "IMU not responding", orientation unknown --
    // and this is the only place that separates the two.
    CONSOLE_SERIAL.print(" imu=");
    CONSOLE_SERIAL.print(imuTypeName());

    CONSOLE_SERIAL.print(" cfg=");
    if (!hwConfigPadsPresent())
    {
        CONSOLE_SERIAL.println("off");
    }
    else
    {
        CONSOLE_SERIAL.write(hwConfigPadBridged(CFG_PAD_PROTOCOL)  ? 'X' : '-');
        CONSOLE_SERIAL.write(hwConfigPadBridged(CFG_PAD_TELEMETRY) ? 'X' : '-');
        CONSOLE_SERIAL.println();
    }
}
