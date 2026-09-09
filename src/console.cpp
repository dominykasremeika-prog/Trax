#include <Arduino.h>
#include "target.h"
#include "globals.h"
#include "console.h"
#include "outputs.h"
#include "knife.h"
#include "trigger.h"
#include "flip.h"
#include "config.h"

static struct
{
    char serialInBuff[64];
    uint8_t serialInBuffLen;
    bool serialEcho;
    bool channelMonitor;
    bool logShiftyBytes;
    uint32_t shiftyDropped;
    // Seeded from CONSOLE_ACCEL_OUTPUT, cycled by the "accel" command. Held
    // as a variable rather than read from config.h at each use so it can be
    // changed on a car that is already flashed -- which is the case that
    // matters, since whether the accelerometer readout is wanted depends on
    // what is being diagnosed at the time, not on how the firmware was built.
    eConsoleAccel accelMode;
} s_Console;

// Appends the orientation reading in the compact single-line form, e.g.
//   ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE
// X/Y are the accelerometer-derived pitch and roll, Z is the angle from
// upright that flip detection acts on. NOMPU means the sensor is not
// currently returning usable gravity readings, which is a different thing
// from the car being level and must not be printed as an angle.
static void consoleWriteAccel()
{
    float pitchDeg, rollDeg, tiltDeg;
    CONSOLE_SERIAL.print(" ACC=");
    if (!flipGetOrientation(pitchDeg, rollDeg, tiltDeg))
    {
        CONSOLE_SERIAL.print("NOMPU");
        return;
    }
    CONSOLE_SERIAL.write('X');
    CONSOLE_SERIAL.print(pitchDeg, 1);
    CONSOLE_SERIAL.print("/Y");
    CONSOLE_SERIAL.print(rollDeg, 1);
    CONSOLE_SERIAL.print("/Z");
    CONSOLE_SERIAL.print(tiltDeg, 1);
    CONSOLE_SERIAL.print(" FLIP=");
    CONSOLE_SERIAL.print(flipIsOverturned() ? "TRUE" : "FALSE");
}

void consolePrintln(const char *msg)
{
    CONSOLE_SERIAL.println(msg);
}

void consolePrintTilt(float pitchDeg, float rollDeg, float tiltDeg, bool flipped)
{
    static uint32_t lastConsoleReportMs = 0;
    // caInline puts the same readings on the channel monitor line instead, so
    // this standalone line is caLine only -- printing both would double the
    // console traffic to say the same thing twice.
    if (s_Console.accelMode != caLine)
        return;
    if (millis() - lastConsoleReportMs < CONSOLE_ACCEL_INTERVAL_MS)
        return;
    lastConsoleReportMs = millis();

    CONSOLE_SERIAL.print("X;");
    CONSOLE_SERIAL.print(pitchDeg, 1);
    CONSOLE_SERIAL.print(" , Y;");
    CONSOLE_SERIAL.print(rollDeg, 1);
    CONSOLE_SERIAL.print(" , Z;");
    CONSOLE_SERIAL.print(tiltDeg, 1);
    CONSOLE_SERIAL.print(" FLIP=");
    CONSOLE_SERIAL.println(flipped ? "TRUE" : "FALSE");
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
    CONSOLE_SERIAL.print(" STR_OUT=");
    CONSOLE_SERIAL.print(outputGetUs(STEERING_OUTPUT_INDEX), DEC);

    // The latch channel and what the knife made of it. SAFE here means the
    // interlock is still holding the blade regardless of the switch.
    CONSOLE_SERIAL.print(" KNIFE=");
    CONSOLE_SERIAL.print(knifeGetState());
    CONSOLE_SERIAL.print("(c");
    CONSOLE_SERIAL.print(knifeGetChannel(), DEC);
    CONSOLE_SERIAL.write('=');
    CONSOLE_SERIAL.print(knifeGetLatchUs(), DEC);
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
        consoleWriteAccel();

    for (unsigned int ch = 1; ch <= 16; ++ch)
    {
        CONSOLE_SERIAL.print(" C");
        CONSOLE_SERIAL.print(ch, DEC);
        CONSOLE_SERIAL.write('=');
        CONSOLE_SERIAL.print(crsf.getChannel(ch), DEC);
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

    else if (strcmp(cmd, "accel") == 0)
    {
        // Cycles rather than toggles, because there are three useful answers
        // to "do I want the accelerometer in this capture": no, on the channel
        // line, or on its own faster line. See CONSOLE_ACCEL_OUTPUT.
        s_Console.accelMode = (s_Console.accelMode == caOff)    ? caInline
                            : (s_Console.accelMode == caInline) ? caLine
                                                                : caOff;
        CONSOLE_SERIAL.println(
            (s_Console.accelMode == caOff)    ? "Accelerometer output OFF"
          : (s_Console.accelMode == caInline) ? "Accelerometer output ON, on the channel monitor line"
                                              : "Accelerometer output ON, own line");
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
    crsf.onShiftyByte = &crsfShiftyByte;
    s_Console.logShiftyBytes = CONSOLE_LOG_RECEIVER_DEFAULT;

    // On by default -- see consolePrintChannels(). Toggle with "channels".
    s_Console.channelMonitor = CONSOLE_CHANNEL_MONITOR_DEFAULT;

    // Off by default -- see CONSOLE_ACCEL_OUTPUT. Cycle with "accel".
    s_Console.accelMode = CONSOLE_ACCEL_OUTPUT;

    // Banner, so a capture of this port says which build and which link
    // settings produced the lines under it. Without it there is no way to
    // tell a stale flash from a live one.
    CONSOLE_SERIAL.println();
    CONSOLE_SERIAL.print("BOOT proto=");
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
    CONSOLE_SERIAL.println((AUX_SERVO_FUNCTION == asfKnife) ? "knife"
                         : (AUX_SERVO_FUNCTION == asfFlip)  ? "flip"
                                                            : "none");
}
