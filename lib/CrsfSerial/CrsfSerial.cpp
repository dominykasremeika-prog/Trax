#include "CrsfSerial.h"

// SBUS frame markers. See handleSbusByteReceived() for why both ends of the
// frame have to be validated rather than just the header.
#define SBUS_HEADER 0x0F
// Minimum quiet time on the line that indicates a frame boundary. Frames are
// a ~3ms burst repeating every 7ms (or 14ms), so the inter-frame gap is 4ms
// at worst -- comfortably clear of the ~0.12ms between bytes within a burst.
#define SBUS_FRAME_GAP_MS 2
// Flags byte bits. Only failsafe means the link is genuinely gone; frame-lost
// is a routine single-frame miss -- see processSbusPacket().
#define SBUS_FLAG_FRAME_LOST 0x04
#define SBUS_FLAG_FAILSAFE 0x08

// Bounds applied to every decoded channel, on both protocols.
//
// The nominal tick range maps to 988-2011us, but neither protocol guarantees
// it stays there. SBUS in particular carries a full 11-bit field, and a
// switch parked at an endpoint routinely sits at raw 0 or 2047 -- which map
// to 881us and 2159us. Sticks never reach those values, which is why an
// out-of-range channel shows up as "switches do nothing" while the sticks
// behave perfectly.
//
// Left unclamped those values are both handed to a servo as an out-of-spec
// pulse width and rejected downstream: trigger.cpp treats anything outside
// 900-2100us as a channel that is unset, disconnected or corrupt and forces
// its output low. Clamping keeps an endpoint reading as a usable endpoint.
// It does not weaken that check -- a genuinely dead channel still clamps to
// an extreme that reads as "off" and so can never arm anything.
#define CHANNEL_MIN_US 900
#define CHANNEL_MAX_US 2100

// Shared by both protocols so a given stick or switch position produces
// identical microseconds on either. See processSbusPacket() for why CRSF and
// SBUS can share one mapping.
static int channelTicksToUs(int ticks)
{
    const int us = map(ticks, CRSF_CHANNEL_VALUE_1000, CRSF_CHANNEL_VALUE_2000, 1000, 2000);
    return constrain(us, CHANNEL_MIN_US, CHANNEL_MAX_US);
}

// static void hexdump(void *p, size_t len)
// {
//     char *data = (char *)p;
//     while (len > 0)
//     {
//         uint8_t linepos = 0;
//         char* linestart = data;
//         // Binary part
//         while (len > 0 && linepos < 16)
//         {
//             if (*data < 0x0f)
//             Serial.write('0');
//             Serial.print(*data, HEX);
//             Serial.write(' ');
//             ++data;
//             ++linepos;
//             --len;
//         }

//         // Spacer to align last line
//         for (uint8_t i = linepos; i < 16; ++i)
//             Serial.print("   ");

//         // ASCII part
//         for (uint8_t i = 0; i < linepos; ++i)
//             Serial.write((linestart[i] < ' ') ? '.' : linestart[i]);
//         Serial.println();
//     }
// }

// The protocols tried, in order, when RECEIVER_PROTOCOL is rpAuto.
//
// SBUS first and deliberately: its parser needs the port at 100000 8E2, and
// a CRSF stream arriving into that configuration produces framing errors
// rather than frames, so the probe fails quickly and moves on. The reverse
// is also true, which is what makes alternating work at all -- neither
// protocol can be mistaken for the other, it simply fails to decode.
static const eReceiverProtocol AUTODETECT_CANDIDATES[] = { rpSbus, rpElrs };
static const uint8_t AUTODETECT_COUNT =
    sizeof(AUTODETECT_CANDIDATES) / sizeof(AUTODETECT_CANDIDATES[0]);

CrsfSerial::CrsfSerial(HardwareSerial &port, eReceiverProtocol protocol, uint32_t baud) :
    // Declaration order, so -Wreorder stays quiet. _rxBufPos and _sbusBufPos
    // were previously left out of this list entirely and only happened to
    // start at zero because `crsf` is a global and lands in .bss -- true
    // today, but not something the parser should be depending on.
    _port(port), _rxBufPos(0), _crc(0xd5), _baud(baud ? baud : CRSF_BAUDRATE),
    _lastReceive(0), _lastChannelsPacket(0),
    _protocol(protocol), _linkIsUp(false), _rfLinkDown(false),
    _passthroughMode(false), _telemetryEnabled(true), _telemetryIntervalMs(0),
    _lastTelemetrySent(0), _txQueueHead(0), _txQueueCount(0),
    _bytesReceived(0), _goodFrames(0), _crcErrors(0), _channelsFrames(0),
    _shortFrames(0), _glitchFrames(0),
    _sbusRefValid(false), _sbusRejects(0),
    _sbusBufPos(0), _sbusSynced(false),
    _autoDetect(false), _autoCandidate(0), _autoSwitchedAtMs(0),
    _autoBaselineFrames(0)
{
    // rpAuto is a configuration value, not a wire format. Resolve it here so
    // that _protocol is always something the parser can actually run.
    if (_protocol == rpAuto)
    {
        _protocol = AUTODETECT_CANDIDATES[0];
        _autoDetect = true;
    }
    applyProtocolDefaults();
    beginPort();
}

// Telemetry pacing and whether telemetry is sent at all are properties of the
// protocol, not of the caller, so they are set here and reset on every
// protocol change rather than being left for each site to remember.
void CrsfSerial::applyProtocolDefaults()
{
    switch (_protocol)
    {
    case rpElrs:
        _telemetryEnabled = true;
        _telemetryIntervalMs = TELEMETRY_INTERVAL_ELRS_MS;
        break;
    case rpSbus:
        // SBUS is one way by definition -- the receiver has no back-channel
        // and nothing is listening. Writing CRSF frames onto a 100000 baud
        // 8E2 line, as this used to, put nothing but noise on the wire.
        _telemetryEnabled = false;
        _telemetryIntervalMs = 0;
        break;
    case rpCrsf:
    default:
        _telemetryEnabled = true;
        _telemetryIntervalMs = 0;
        break;
    }
}

// Single place that knows how each protocol wants the UART opened, so the
// constructor, the protocol switches and leaving passthrough mode cannot
// disagree about it.
void CrsfSerial::beginPort()
{
    if (_protocol == rpSbus)
        _port.begin(100000, SERIAL_8E2);
    else
        _port.begin(_baud);
}

// Call from main loop to update
void CrsfSerial::loop()
{
    handleSerialIn();
    if (_autoDetect)
        autodetectStep();
    drainTelemetryQueue();
}

// One tick of the probe: has the current candidate produced frames, and if
// not, is it time to try the next one?
//
// Frames rather than bytes, because bytes prove nothing -- a CRSF stream
// read at SBUS's baud delivers plenty of them and none of them decode. Only
// a frame that satisfied its CRC (CRSF) or its markers and reserved bits
// (SBUS) counts, and neither is something noise supplies three times over.
void CrsfSerial::autodetectStep()
{
    if (_goodFrames - _autoBaselineFrames >= RECEIVER_AUTODETECT_FRAMES)
    {
        _autoDetect = false;
        if (onProtocolDetected)
            onProtocolDetected(_protocol);
        return;
    }

    if (millis() - _autoSwitchedAtMs < RECEIVER_AUTODETECT_DWELL_MS)
        return;

    // Nothing from this one. Try the next, and keep going round: the
    // transmitter may simply not be on yet, and the car must lock on
    // whenever it appears rather than giving up at boot.
    _autoCandidate = (uint8_t)((_autoCandidate + 1) % AUTODETECT_COUNT);
    const bool wasDetecting = _autoDetect;
    switchProtocol(AUTODETECT_CANDIDATES[_autoCandidate]);
    _autoDetect = wasDetecting;          // switchProtocol() does not clear it
    _autoBaselineFrames = _goodFrames;
    _autoSwitchedAtMs = millis();
}

void CrsfSerial::setProtocolAuto()
{
    _autoCandidate = 0;
    _autoBaselineFrames = _goodFrames;
    _autoSwitchedAtMs = millis();
    switchProtocol(AUTODETECT_CANDIDATES[0]);
    _autoDetect = true;
}

void CrsfSerial::handleSerialIn()
{
    while (_port.available())
    {
        uint8_t b = _port.read();
        ++_bytesReceived;
        const uint32_t now = millis();
        const uint32_t sinceLastByte = now - _lastReceive;
        _lastReceive = now;

        // Ahead of every protocol decision, so a capture shows the wire and
        // not this firmware's idea of it.
        if (onRawByte)
            onRawByte(b, sinceLastByte);

        if (_passthroughMode)
        {
            if (onShiftyByte)
                onShiftyByte(b);
            continue;
        }

        if (_protocol == rpSbus)
        {
            // A frame is 25 bytes sent as a single ~3ms burst at 100k baud,
            // repeating every 7ms (or 14ms in analogue mode), so a quiet line
            // means we are sitting on a frame boundary. Realigning on that is
            // far cheaper than hunting for it in the byte pattern, and unlike
            // the marker check below it cannot be fooled by payload data.
            //
            // ONLY WHILE UNSYNCHRONIZED, and that condition is the whole
            // point. The timestamp is taken when the byte is pulled out of
            // the UART buffer, not when it arrived, so this gap is only the
            // real inter-frame gap while loop() is keeping up with the wire.
            // Once it is not -- and at 7ms per frame it does not take much,
            // an I2C read and a console line are enough -- each pass drains
            // a backlog of bytes that begins mid-frame, and the first byte of
            // that drain carries the whole of the loop's delay as its
            // apparent gap. Resetting there would realign the buffer onto a
            // mid-frame byte, throwing away the alignment the marker check
            // had already found, every single pass. Frames then decode only
            // by luck, or never.
            //
            // So the gap is used to acquire lock and the markers to keep it:
            // a matched frame is consumed exactly, 25 bytes for 25, which
            // leaves the buffer aligned for the next one without needing any
            // timing at all. A discard in handleSbusByteReceived() means the
            // alignment is genuinely gone, and clears the flag to let this
            // help find it again.
            if (!_sbusSynced && sinceLastByte >= SBUS_FRAME_GAP_MS)
                _sbusBufPos = 0;

            _sbusBuf[_sbusBufPos++] = b;
            handleSbusByteReceived();
        }
        else
        {
            _rxBuf[_rxBufPos++] = b;
            handleByteReceived();

            if (_rxBufPos == (sizeof(_rxBuf)/sizeof(_rxBuf[0])))
            {
                // Packet buffer filled and no valid packet found, dump the whole thing
                _rxBufPos = 0;
            }
        }
    }

    checkPacketTimeout();
    checkLinkDown();
}

void CrsfSerial::handleByteReceived()
{
    bool reprocess;
    do
    {
        reprocess = false;
        if (_rxBufPos > 1)
        {
            uint8_t len = _rxBuf[1];
            // Sanity check the declared length, can't be shorter than Type, X, CRC
            if (len < 3 || len > CRSF_MAX_PACKET_LEN)
            {
                shiftRxBuffer(1);
                reprocess = true;
            }

            else if (_rxBufPos >= (len + 2))
            {
                uint8_t inCrc = _rxBuf[2 + len - 1];
                uint8_t crc = _crc.calc(&_rxBuf[2], len - 1);
                if (crc == inCrc)
                {
                    ++_goodFrames;
                    processPacketIn(len);
                    shiftRxBuffer(len + 2);
                    reprocess = true;
                }
                else
                {
                    // Counted, but expect this to be non-zero even on a
                    // healthy link: resyncing after any disturbance walks the
                    // buffer a byte at a time and every failed position lands
                    // here. It is the ratio against _goodFrames that means
                    // something, not the raw number.
                    ++_crcErrors;
                    shiftRxBuffer(1);
                    reprocess = true;
                }
            }  // if complete packet
        } // if pos > 1
    } while (reprocess);
}

void CrsfSerial::checkPacketTimeout()
{
    // If we haven't received data in a long time, flush the buffer a byte at a time (to trigger shiftyByte)
    if (_rxBufPos > 0 && millis() - _lastReceive > CRSF_PACKET_TIMEOUT_MS)
        while (_rxBufPos)
            shiftRxBuffer(1);
}

void CrsfSerial::checkLinkDown()
{
    if (_linkIsUp && millis() - _lastChannelsPacket > CRSF_FAILSAFE_STAGE1_MS)
    {
        if (onLinkDown)
            onLinkDown();
        _linkIsUp = false;
    }
}

void CrsfSerial::processPacketIn(uint8_t len)
{
    const crsf_header_t *hdr = (crsf_header_t *)_rxBuf;
    if (hdr->device_addr == CRSF_ADDRESS_FLIGHT_CONTROLLER)
    {
        // The frame length field counts type + payload + crc, so the payload
        // is two bytes shorter. handleByteReceived() has already rejected
        // len < 3, so this cannot underflow.
        const uint8_t payloadLen = len - 2;

        // Both handlers below cast the payload straight to a fixed-size
        // struct and read every field of it. Neither used to check that the
        // frame actually contained that many bytes, so a short frame that
        // happened to carry the right address and type was decoded out of
        // whatever stale bytes were sitting further up _rxBuf -- 22 bytes of
        // channel data read out of a frame that might have carried three.
        //
        // That is not a hypothetical during a resync: the parser walks the
        // buffer a byte at a time looking for a frame boundary, and CRC8 lets
        // roughly one in 256 wrong positions through. Every one of those that
        // lands on address 0xC8 and type 0x16 becomes sixteen channels of
        // uniformly random 11-bit values, which channelTicksToUs() clamps to
        // 900-2100us and hands to the ESC and the servos as real stick input.
        switch (hdr->type)
        {
        case CRSF_FRAMETYPE_RC_CHANNELS_PACKED:
            if (payloadLen >= CRSF_FRAME_RC_CHANNELS_PAYLOAD_SIZE)
                packetChannelsPacked(hdr);
            else
                ++_shortFrames;
            break;
        case CRSF_FRAMETYPE_LINK_STATISTICS:
            if (payloadLen >= CRSF_FRAME_LINK_STATISTICS_PAYLOAD_SIZE)
                packetLinkStatistics(hdr);
            else
                ++_shortFrames;
            break;
        }
    } // CRSF_ADDRESS_FLIGHT_CONTROLLER
}

// 0x00 is the standard SBUS end byte. Futaba receivers also emit 0x04, 0x14,
// 0x24 and 0x34 there to flag 18-channel and high-speed modes, so the whole
// family is accepted rather than risk rejecting a working receiver outright.
// 0x00 is the standard end byte; Futaba also emits 0x04, 0x14, 0x24 and 0x34
// to flag 18-channel and high-speed modes. Those five are the documented set.
//
// This used to accept any byte with a low nibble of 4, which is sixteen
// values, not four. SBUS has no CRC, so the two frame markers are the only
// integrity check it has, and widening one of them by a factor of three
// widens the rate at which noise satisfies both by the same factor.
static bool isSbusEndByte(uint8_t b)
{
    if (!SBUS_STRICT_FRAME_CHECKS)
        return b == 0x00 || (b & 0x0F) == 0x04;
    return b == 0x00 || b == 0x04 || b == 0x14 || b == 0x24 || b == 0x34;
}

void CrsfSerial::handleSbusByteReceived()
{
    while (_sbusBufPos >= sizeof(_sbusBuf))
    {
        // SBUS carries no CRC and no length field, so these two markers are
        // the only integrity check that exists -- and they have to be checked
        // together. The header byte alone is not enough: 0x0F is ordinary
        // payload data, appearing freely among the 22 packed channel bytes.
        // Locking onto one of those decodes a 25 byte window straddling two
        // real frames, which yields plausible-looking but wrong channel
        // values AND shifts the flags byte onto arbitrary payload -- whose
        // failsafe bits then trip at random, dropping the link and forcing
        // the outputs to their failsafe positions. Worse, the false lock is
        // stable rather than self-correcting, because the frame length
        // divides the byte stream evenly.
        if (_sbusBuf[0] == SBUS_HEADER && isSbusEndByte(_sbusBuf[sizeof(_sbusBuf) - 1]))
        {
            // Counted here rather than in processSbusPacket() so it means the
            // same thing as on the CRSF path: a frame came off the wire
            // intact. SBUS has no CRC, so "the two markers lined up" is the
            // whole of what intact can mean for it.
            ++_goodFrames;
            processSbusPacket();
            _sbusBufPos = 0;
            // Locked: the window ended exactly on a frame boundary, so the
            // next 25 bytes are the next frame. See handleSerialIn().
            _sbusSynced = true;
            return;
        }

        // Not a frame. Drop the oldest byte and re-test once the next one
        // arrives, walking the window forward until the markers line up.
        //
        // Counted, because a byte thrown away here is the one symptom that
        // separates "nothing on the wire" from "the wrong thing on the wire".
        // A receiver still sending CRSF at 420000 into this parser, or a baud
        // or parity mismatch, delivers bytes that never form a frame: bytes
        // and shortFrames climb together while goodFrames stays at zero. On a
        // healthy link this moves only at startup, while the first partial
        // frame is walked off.
        ++_shortFrames;
        // Whatever alignment we had is gone -- let the inter-frame gap help
        // find it again rather than walking the window a byte at a time.
        _sbusSynced = false;
        memmove(_sbusBuf, _sbusBuf + 1, --_sbusBufPos);
    }
}

void CrsfSerial::processSbusPacket()
{
    if (_sbusBuf[0] != 0x0F)
        return;

    const uint8_t *data = &_sbusBuf[1];

    // Counted before the failsafe guard below, exactly as the CRSF path
    // counts before its _rfLinkDown guard, so the console can tell "no
    // channel frames are arriving" from "channel frames are arriving and
    // being thrown away".
    ++_channelsFrames;

    // Byte 22 of the payload is the SBUS flags byte. Only the failsafe bit is
    // a real link loss: the receiver keeps sending frames rather than
    // stopping, and the channel data it sends then is receiver-defined
    // (commonly decoding to full scale, i.e. max throttle), so it must never
    // be treated as live control input.
    //
    // The frame-lost bit is NOT a failsafe and must not be handled as one. It
    // means the receiver missed a single frame from the transmitter, which
    // happens routinely at range, and the channel data it sends is simply the
    // last known good position -- perfectly usable. Dropping the link on it
    // cuts the throttle and jolts the steering every time one frame is
    // missed, and it is also far twitchier than the CRSF path, which only
    // gives up once uplink LQ reaches zero or frames stop for 300ms.
    const uint8_t flags = data[22];

    // Bits 4-7 of the flags byte are reserved and a conforming receiver sends
    // them as zero. A frame with any of them set did not survive the wire
    // intact, whatever its channel values look like.
    //
    // This is the check that catches what the jump filter cannot. That one
    // needs SBUS_GLITCH_CHANNELS channels to move at once, so a corruption
    // confined to one channel passes it; this one looks at the frame rather
    // than at the movement, and so does not care how many channels changed
    // or whether there is a previous frame to compare against -- it works on
    // the very first frame after power-up, which the jump filter cannot.
    if (SBUS_STRICT_FRAME_CHECKS && (flags & 0xF0) != 0)
    {
        ++_glitchFrames;
        return;
    }

    // The receiver's own statement that it has no transmitter. Mirrored onto
    // _rfLinkDown -- the same flag the CRSF path sets from uplink LQ 0 -- so
    // that one console field answers "is the receiver in failsafe" on either
    // protocol, instead of this being invisible on SBUS. Cleared by any frame
    // that is not in failsafe, since SBUS keeps streaming either way and a
    // flag left set would never clear.
    _rfLinkDown = (flags & SBUS_FLAG_FAILSAFE) != 0;

    if (_rfLinkDown)
    {
        // Returns without touching _channels, so a failsafe frame cannot be
        // mistaken for control input. That also means the channels stay at
        // whatever they last were -- zero if no good frame has ever arrived,
        // which is itself diagnostic: every decoded channel is clamped to
        // 900-2100us, so a reading of 0 can only mean "never decoded".
        if (_linkIsUp && onLinkDown)
            onLinkDown();
        _linkIsUp = false;
        return;
    }

    int ch[16] = { 0 };
    ch[0]  = ((data[0]      | data[1] << 8) & 0x07FF);
    ch[1]  = ((data[1] >> 3 | data[2] << 5) & 0x07FF);
    ch[2]  = ((data[2] >> 6 | data[3] << 2 | data[4] << 10) & 0x07FF);
    ch[3]  = ((data[4] >> 1 | data[5] << 7) & 0x07FF);
    ch[4]  = ((data[5] >> 4 | data[6] << 4) & 0x07FF);
    ch[5]  = ((data[6] >> 7 | data[7] << 1 | data[8] << 9) & 0x07FF);
    ch[6]  = ((data[8] >> 2 | data[9] << 6) & 0x07FF);
    ch[7]  = ((data[9] >> 5 | data[10] << 3) & 0x07FF);
    ch[8]  = ((data[11]     | data[12] << 8) & 0x07FF);
    ch[9]  = ((data[12] >> 3| data[13] << 5) & 0x07FF);
    ch[10] = ((data[13] >> 6| data[14] << 2 | data[15] << 10) & 0x07FF);
    ch[11] = ((data[15] >> 1| data[16] << 7) & 0x07FF);
    ch[12] = ((data[16] >> 4| data[17] << 4) & 0x07FF);
    ch[13] = ((data[17] >> 7| data[18] << 1 | data[19] << 9) & 0x07FF);
    ch[14] = ((data[19] >> 2| data[20] << 6) & 0x07FF);
    ch[15] = ((data[20] >> 5| data[21] << 3) & 0x07FF);

    // Deliberately the same conversion as the CRSF path in
    // packetChannelsPacked(). CRSF tick values and SBUS channel values share
    // the same 11-bit scale by design (172 / 992 / 1811 mean the same stick
    // position in both), so converting them identically is what makes a given
    // stick position produce the same output microseconds on either
    // protocol. Scaling SBUS from 172-1811 instead -- as this did -- lands
    // centre in the same place but stretches the travel about 2% wider at
    // the endpoints, so throws and trims no longer match a CRSF-tuned setup.
    int us[CRSF_NUM_CHANNELS];
    for (unsigned int i = 0; i < CRSF_NUM_CHANNELS; ++i)
        us[i] = channelTicksToUs(ch[i]);

    // The glitch filter. SBUS has no checksum, so a corrupt frame can satisfy
    // the header and end byte and arrive here looking like data; this is the
    // only place it can still be caught. See the section 12 notes in config.h
    // for how the two thresholds are chosen and why the count is what makes
    // it safe against fast stick movement.
    if (SBUS_GLITCH_JUMP_US > 0 && _sbusRefValid)
    {
        unsigned int jumped = 0;
        for (unsigned int i = 0; i < CRSF_NUM_CHANNELS; ++i)
        {
            if (abs(us[i] - _sbusLastUs[i]) > SBUS_GLITCH_JUMP_US)
                ++jumped;
        }
        if (jumped >= SBUS_GLITCH_CHANNELS
            && _sbusRejects < SBUS_GLITCH_MAX_REJECTS)
        {
            // Dropped whole: no channel is updated and _lastChannelsPacket is
            // deliberately left alone, so an unbroken stream of garbage still
            // reaches the failsafe timeout instead of being held up by a
            // filter that believes it is helping.
            ++_sbusRejects;
            ++_glitchFrames;
            return;
        }
    }
    _sbusRejects = 0;

    for (unsigned int i = 0; i < CRSF_NUM_CHANNELS; ++i)
    {
        _channels[i] = us[i];
        _sbusLastUs[i] = us[i];
    }
    _sbusRefValid = true;

    if (!_linkIsUp && onLinkUp)
        onLinkUp();
    _linkIsUp = true;
    _lastChannelsPacket = millis();

    if (onPacketChannels)
        onPacketChannels();
}

const char *CrsfSerial::getProtocolName() const
{
    switch (_protocol)
    {
    case rpCrsf:
        return "CRSF";
    case rpElrs:
        return "ELRS";
    case rpSbus:
        return "SBUS";
    case rpAuto:
        return "AUTO";
    default:
        return "CRSF";
    }
}

// Shared by all three switches below. Everything that could carry state from
// the outgoing protocol into the incoming one gets cleared in one place:
// partly-parsed frames in either buffer, the queued telemetry that was paced
// for the old link, and _rfLinkDown -- which is set by CRSF link statistics
// frames that SBUS never sends, so left stale it would never clear again.
void CrsfSerial::switchProtocol(eReceiverProtocol protocol)
{
    _protocol = protocol;
    _rxBufPos = 0;
    _sbusBufPos = 0;
    _sbusSynced = false;
    // The glitch filter's reference belongs to the old protocol's stream.
    _sbusRefValid = false;
    _sbusRejects = 0;
    _rfLinkDown = false;
    _txQueueHead = 0;
    _txQueueCount = 0;
    applyProtocolDefaults();
    _port.end();
    beginPort();
}

void CrsfSerial::setProtocolCrsf()
{
    _autoDetect = false;
    switchProtocol(rpCrsf);
}

void CrsfSerial::setProtocolElrs()
{
    _autoDetect = false;
    switchProtocol(rpElrs);
}

void CrsfSerial::setProtocolSbus()
{
    _autoDetect = false;
    switchProtocol(rpSbus);
}

// Shift the bytes in the RxBuf down by cnt bytes
void CrsfSerial::shiftRxBuffer(uint8_t cnt)
{
    // If removing the whole thing, just set pos to 0
    if (cnt >= _rxBufPos)
    {
        _rxBufPos = 0;
        return;
    }

    if (cnt == 1 && onShiftyByte)
        onShiftyByte(_rxBuf[0]);

    // Otherwise do the slow shift down
    uint8_t *src = &_rxBuf[cnt];
    uint8_t *dst = &_rxBuf[0];
    _rxBufPos -= cnt;
    uint8_t left = _rxBufPos;
    while (left--)
        *dst++ = *src++;
}

void CrsfSerial::packetChannelsPacked(const crsf_header_t *p)
{
    // A CRSF receiver (e.g. ExpressLRS) does not stop sending RC_CHANNELS
    // frames once it loses its RF link to the transmitter -- it keeps
    // streaming frames at the configured failsafe channel positions
    // (user-settable, often left at whatever the last calibration produced,
    // which can be full-scale/max throttle). That means the "no channels
    // packet for CRSF_FAILSAFE_STAGE1_MS" check in checkLinkDown() never
    // fires, because packets never actually stop. packetLinkStatistics()
    // below sets _rfLinkDown as soon as the receiver itself reports the RF
    // link is gone (uplink LQ == 0, which is the receiver's own failsafe
    // trigger condition) -- while that's set, treat any channels packet as
    // the receiver's local failsafe filler, not a live control input.
    // Counted before the guard, so the console can distinguish "no channel
    // frames arriving" from "channel frames arriving but being thrown away
    // because the receiver reports the RF link down".
    ++_channelsFrames;

    if (_rfLinkDown)
        return;

    crsf_channels_t *ch = (crsf_channels_t *)&p->data;
    _channels[0] = ch->ch0;
    _channels[1] = ch->ch1;
    _channels[2] = ch->ch2;
    _channels[3] = ch->ch3;
    _channels[4] = ch->ch4;
    _channels[5] = ch->ch5;
    _channels[6] = ch->ch6;
    _channels[7] = ch->ch7;
    _channels[8] = ch->ch8;
    _channels[9] = ch->ch9;
    _channels[10] = ch->ch10;
    _channels[11] = ch->ch11;
    _channels[12] = ch->ch12;
    _channels[13] = ch->ch13;
    _channels[14] = ch->ch14;
    _channels[15] = ch->ch15;

    for (unsigned int i=0; i<CRSF_NUM_CHANNELS; ++i)
        _channels[i] = channelTicksToUs(_channels[i]);

    if (!_linkIsUp && onLinkUp)
        onLinkUp();
    _linkIsUp = true;
    _lastChannelsPacket = millis();

    if (onPacketChannels)
        onPacketChannels();
}

void CrsfSerial::packetLinkStatistics(const crsf_header_t *p)
{
    const crsfLinkStatistics_t *link = (crsfLinkStatistics_t *)p->data;
    memcpy(&_linkStatistics, link, sizeof(_linkStatistics));

    // Per the receiver's own failsafe rule, uplink LQ hitting 0 means it has
    // lost the RF link to the transmitter -- react immediately instead of
    // waiting for channels packets to stop, since they won't (see the
    // comment in packetChannelsPacked()).
    _rfLinkDown = (link->uplink_Link_quality == 0);
    if (_rfLinkDown && _linkIsUp)
    {
        if (onLinkDown)
            onLinkDown();
        _linkIsUp = false;
    }

    if (onPacketLinkStatistics)
        onPacketLinkStatistics(&_linkStatistics);
}

void CrsfSerial::write(uint8_t b)
{
    _port.write(b);
}

void CrsfSerial::write(const uint8_t *buf, size_t len)
{
    _port.write(buf, len);
}

void CrsfSerial::queuePacket(uint8_t addr, uint8_t type, const void *payload, uint8_t len)
{
    if (!_linkIsUp)
        return;
    if (_passthroughMode)
        return;
    if (!_telemetryEnabled)
        return;
    if (len > CRSF_MAX_PACKET_LEN)
        return;

    uint8_t buf[CRSF_MAX_PACKET_LEN+4];
    buf[0] = addr;
    buf[1] = len + 2; // type + payload + crc
    buf[2] = type;
    memcpy(&buf[3], payload, len);
    buf[len+3] = _crc.calc(&buf[2], len + 1);
    const uint8_t frameLen = len + 4;

    // Unpaced link (Crossfire): straight out, as this has always done.
    if (_telemetryIntervalMs == 0)
    {
        write(buf, frameLen);
        return;
    }

    // Paced link (ExpressLRS). A plain "too soon, drop it" gate would not do
    // here: flipCheckTelemetry() queues its attitude and flight-mode frames
    // back to back in the same millisecond, so the second would be discarded
    // every single time and the flight-mode string -- which is how NOMPU and
    // CUT get reported -- would never once reach the transmitter. Holding
    // them in a queue and letting them out one interval apart means every
    // frame goes, just slower.
    if (frameLen > TELEMETRY_SLOT_LEN || _txQueueCount >= TELEMETRY_QUEUE_SLOTS)
        return;

    const uint8_t slot = (_txQueueHead + _txQueueCount) % TELEMETRY_QUEUE_SLOTS;
    memcpy(_txQueue[slot], buf, frameLen);
    _txQueueLen[slot] = frameLen;
    ++_txQueueCount;
}

void CrsfSerial::drainTelemetryQueue()
{
    if (_txQueueCount == 0 || _passthroughMode)
        return;
    if (millis() - _lastTelemetrySent < _telemetryIntervalMs)
        return;

    _lastTelemetrySent = millis();
    write(_txQueue[_txQueueHead], _txQueueLen[_txQueueHead]);
    _txQueueHead = (_txQueueHead + 1) % TELEMETRY_QUEUE_SLOTS;
    --_txQueueCount;
}

void CrsfSerial::setPassthroughMode(bool val, unsigned int baud)
{
    _passthroughMode = val;
    _port.flush();
    // Anything queued was framed for the receiver, not for whatever is on the
    // other end of a passthrough session, and on the way back out it would be
    // stale by however long the session lasted.
    _txQueueHead = 0;
    _txQueueCount = 0;

    _port.end();
    if (val && baud != 0)
        _port.begin(baud);
    else
        // Not _port.begin(_baud): leaving passthrough while the receiver is
        // an SBUS one has to go back to 100000 8E2, and this reopened it at
        // the CRSF baud in 8N1 instead -- SBUS never recovered afterwards.
        beginPort();
}
