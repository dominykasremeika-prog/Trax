#pragma once

#include <Arduino.h>
#include <functional>
#include <crc8.h>
#include "crsf_protocol.h"
// eReceiverProtocol, eFailsafeAction and the link timings below all live in
// the firmware's one config file, so a receiver change is made in the same
// place as everything else. config.h deliberately does not include this
// header back -- it only needs crsf_protocol.h, which is a leaf.
#include "config.h"


class CrsfSerial
{
public:
    // CRSF_PACKET_TIMEOUT_MS, CRSF_FAILSAFE_STAGE1_MS,
    // TELEMETRY_INTERVAL_ELRS_MS, TELEMETRY_QUEUE_SLOTS and
    // TELEMETRY_SLOT_LEN are in config.h section 12, alongside every other
    // tunable. The member functions below refer to them unqualified and pick
    // them up from there.

    CrsfSerial(HardwareSerial &port, eReceiverProtocol protocol = rpCrsf, uint32_t baud = 0);
    void loop();
    void write(uint8_t b);
    void write(const uint8_t *buf, size_t len);
    void queuePacket(uint8_t addr, uint8_t type, const void *payload, uint8_t len);

    // Return current channel value (1-based) in us.
    //
    // Out of range reads back as 0 rather than running off the array. Channel
    // numbering is 1-based, so CH_NONE (0) -- the "this function is not
    // mapped" entry in main.cpp's channel table -- would otherwise index
    // _channels[-1] and hand back whatever sat in front of it as a live stick
    // position. 0 is outside the 900-2100us window every consumer validates
    // against, so an unmapped channel reads as invalid: the knife parks its
    // blade and the trigger refuses to arm, which is the right way to fail.
    int getChannel(unsigned int ch) const
    {
        return (ch >= 1 && ch <= CRSF_NUM_CHANNELS) ? _channels[ch - 1] : 0;
    }
    const crsfLinkStatistics_t *getLinkStatistics() const { return &_linkStatistics; }
    bool isLinkUp() const { return _linkIsUp; }
    // Milliseconds since the last channels packet that was actually ACCEPTED
    // -- not merely received. A frame refused by the glitch filter, or one
    // carrying the failsafe flag, does not count, because neither delivered a
    // channel value anything should still be acting on.
    //
    // isLinkUp() is not a substitute: it stays true for
    // CRSF_FAILSAFE_STAGE1_MS after the last good frame, and that window is
    // long enough for a throttle ramp to travel most of its range.
    uint32_t msSinceChannels() const { return millis() - _lastChannelsPacket; }

    // Wire-level counters, for telling apart the ways a receiver can fail to
    // deliver channels. Every one of these looks identical from isLinkUp()
    // alone, and they need completely different fixes:
    //
    //   bytes 0             - nothing on the line at all. Wiring, or the
    //                         receiver is set to inverted CRSF, which this
    //                         chip cannot read (see main.cpp).
    //   bytes up, frames 0  - bytes arrive but never form a valid frame:
    //     and crcErrors up    wrong baud, or SBUS wire format being parsed
    //     (shortFrames on     as CRSF -- or the reverse, a receiver still
    //      SBUS)              sending CRSF into the SBUS parser.
    //   frames up,          - frames are good but the receiver says the RF
    //     rfLinkDown true     link is down, so channels are being discarded
    //                         as failsafe filler. Bind/RF problem, not wiring.
    //   channelsFrames up   - channel data is arriving and being used. Any
    //     and link up         remaining problem is mapping or the ESC.
    //
    // All of these work on SBUS as well as CRSF, but two of them are counted
    // from different evidence, because SBUS carries neither a CRC nor a
    // length field:
    //
    //   goodFrames   a 25 byte window whose header and end byte both lined
    //                up. That is the only integrity check SBUS has.
    //   crcErrors    always 0 -- there is no CRC to fail.
    //   shortFrames  bytes discarded while hunting for frame alignment,
    //                rather than frames that arrived truncated. This is the
    //                SBUS equivalent of crcErrors climbing: it is what moves
    //                when the wire carries something that is not SBUS.
    //   rfLinkDown   set from the failsafe bit in the SBUS flags byte, which
    //                is the receiver saying it has lost the transmitter --
    //                the same claim uplink LQ 0 makes on CRSF.
    uint32_t getBytesReceived() const { return _bytesReceived; }
    uint32_t getGoodFrames() const { return _goodFrames; }
    uint32_t getCrcErrors() const { return _crcErrors; }
    uint32_t getChannelsFrames() const { return _channelsFrames; }
    uint32_t getShortFrames() const { return _shortFrames; }
    // SBUS frames refused by the glitch filter (config.h section 12). Always
    // 0 on CRSF, which has a CRC and needs no such thing. A few over a long
    // session is the filter doing its job; a steadily climbing count while
    // the car is being driven means SBUS_GLITCH_JUMP_US is too low and real
    // inputs are being thrown away.
    uint32_t getGlitchFrames() const { return _glitchFrames; }
    bool isRfLinkDown() const { return _rfLinkDown; }
    uint32_t getBaud() const { return _baud; }
    eReceiverProtocol getProtocol() const { return _protocol; }
    const char *getProtocolName() const;
    // True for every CRSF-framed protocol (Crossfire and ExpressLRS alike),
    // false only for SBUS. Use this rather than testing == rpCrsf, which is
    // now one of two CRSF protocols and silently excludes ExpressLRS.
    bool isCrsfFraming() const { return _protocol != rpSbus; }
    bool getPassthroughMode() const { return _passthroughMode; }
    void setProtocolCrsf();
    void setProtocolElrs();
    void setProtocolSbus();
    // Start probing for the link rather than being told what it is. The
    // port is reopened for each candidate in turn until one produces
    // RECEIVER_AUTODETECT_FRAMES valid frames. See config.h section 1.
    void setProtocolAuto();
    // True while still probing -- no protocol has been settled on yet.
    bool isDetecting() const { return _autoDetect; }
    void setPassthroughMode(bool val, unsigned int baud = 0);

    // Stop sending telemetry entirely. Needed when the receiver is wired half
    // duplex -- one pad carrying both directions -- because there our writes
    // collide with the channel data coming the other way and cost us the
    // control link, which matters far more than any telemetry does. Receiving
    // works fine on a single wire; it is only transmitting that has to stop.
    void setTelemetryEnabled(bool val) { _telemetryEnabled = val; }
    bool getTelemetryEnabled() const { return _telemetryEnabled; }

    // Event Handlers
    std::function<void()> onLinkUp;
    std::function<void()> onLinkDown;
    std::function<void(uint8_t)> onShiftyByte;
    // Every byte received, before any protocol parsing, with the gap in
    // milliseconds since the previous one. For the console's one-shot raw
    // capture ("raw"), which is the only way to see what is actually on the
    // wire when a protocol will not decode at all. Normally unset.
    std::function<void(uint8_t, uint32_t)> onRawByte;
    // Fired once when autodetect settles on a protocol, so the console can
    // say which link was found rather than leaving it to the next banner.
    std::function<void(eReceiverProtocol)> onProtocolDetected;
    std::function<void()> onPacketChannels;
    std::function<void(crsfLinkStatistics_t *)> onPacketLinkStatistics;

private:
    HardwareSerial &_port;
    uint8_t _rxBuf[CRSF_MAX_PACKET_LEN+3];
    uint8_t _rxBufPos;
    Crc8 _crc;
    crsfLinkStatistics_t _linkStatistics;
    uint32_t _baud;
    uint32_t _lastReceive;
    uint32_t _lastChannelsPacket;
    eReceiverProtocol _protocol;
    bool _linkIsUp;
    bool _rfLinkDown;
    bool _passthroughMode;
    bool _telemetryEnabled;
    unsigned int _telemetryIntervalMs;
    uint32_t _lastTelemetrySent;
    uint8_t _txQueue[TELEMETRY_QUEUE_SLOTS][TELEMETRY_SLOT_LEN];
    uint8_t _txQueueLen[TELEMETRY_QUEUE_SLOTS];
    uint8_t _txQueueHead;
    uint8_t _txQueueCount;
    uint32_t _bytesReceived;
    uint32_t _goodFrames;
    uint32_t _crcErrors;
    uint32_t _channelsFrames;
    uint32_t _shortFrames;
    uint32_t _glitchFrames;
    int _channels[CRSF_NUM_CHANNELS];
    // Last accepted SBUS reading per channel, and how many frames in a row
    // have been refused against it. See processSbusPacket().
    int _sbusLastUs[CRSF_NUM_CHANNELS];
    bool _sbusRefValid;
    uint8_t _sbusRejects;
    uint8_t _sbusBuf[25];
    uint8_t _sbusBufPos;
    // Whether the SBUS window is currently aligned to a frame boundary. Gates
    // the inter-frame-gap realignment, which is only valid while loop() is
    // keeping up with the wire -- see handleSerialIn().
    bool _sbusSynced;
    // Autodetect state. _protocol is always a real protocol: rpAuto is a
    // configuration value, never something the parser runs as.
    bool _autoDetect;
    uint8_t _autoCandidate;
    uint32_t _autoSwitchedAtMs;
    uint32_t _autoBaselineFrames;
    void autodetectStep();

    void switchProtocol(eReceiverProtocol protocol);
    void applyProtocolDefaults();
    void beginPort();
    void drainTelemetryQueue();
    void handleSerialIn();
    void handleByteReceived();
    void handleSbusByteReceived();
    void shiftRxBuffer(uint8_t cnt);
    void processPacketIn(uint8_t len);
    void processSbusPacket();
    void checkPacketTimeout();
    void checkLinkDown();

    // Packet Handlers
    void packetChannelsPacked(const crsf_header_t *p);
    void packetLinkStatistics(const crsf_header_t *p);
};
