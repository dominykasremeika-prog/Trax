"""Parser for what the firmware prints on its debug console.

This is the other half of CFG-FLASH. The settings table edits `config.h` and
flashes it; this reads the board back, so the window can show what the
firmware is actually seeing rather than only what it was built with.

Everything here is pure Python with no Qt and no serial port, because the
parsing is the part worth testing: the console format is defined by
`src/console.cpp` and changes with it, and a field that silently stops being
recognised would show as a gauge frozen at its last value -- which looks
exactly like a board that has stopped sending. The tests feed it recorded
console output and assert on the state it produces.

FOUR KINDS OF LINE arrive, and they are told apart by shape rather than by
order, since they interleave freely:

  BOOT banner      printed once by consoleSetup(), carries the build stamp and
                   every compile-time choice the board is running
  monitor line     the periodic dump: link counters, outputs, knife/trigger
                   state, and the raw channel values
  sensor readout   orientation and/or the raw accelerometer and gyro, either
                   on its own line or riding on the end of the monitor line
  log line         anything else -- events, faults, command replies

See `include/config.h` section 11 for what the firmware chooses to print and
`src/console.cpp` for the exact formatting.
"""

from __future__ import annotations

import re
from collections import deque
from dataclasses import dataclass, field

# Line kinds, returned by ConsoleParser.feed() so a caller can react to a
# fresh monitor line without re-rendering on every log message.
KIND_BOOT = "boot"
KIND_MONITOR = "monitor"
KIND_SENSOR = "sensor"
KIND_RAW = "raw"
KIND_LOG = "log"
KIND_EMPTY = "empty"

NUM_CHANNELS = 16

# The BOOT banner's own keys, in the order consoleSetup() writes them. The
# build stamp is first and is the only value containing spaces (`__DATE__` is
# "Nov  8 2026"), so values are sliced between known keys rather than split on
# whitespace -- splitting would truncate the build to "Nov".
_BOOT_KEYS = ["build", "proto", "baud", "telem", "thr_ch", "str_ch",
              "aux", "imu", "cfg"]
_RE_BOOT_KEY = re.compile(r"\b(%s)=" % "|".join(_BOOT_KEYS))

# "CRSF UP  " / "SBUS DOWN " -- the protocol name comes from
# CrsfSerial::getProtocolName(), so it is read rather than matched against a
# list of the names this firmware happens to support today.
_RE_MONITOR_HEAD = re.compile(r"^([A-Za-z][A-Za-z0-9_]*)\s+(UP|DOWN)\b")

_RE_COUNTER = re.compile(
    r"\b(B|F|CRCERR|CH|SHORT|GLITCH|LQ|THR_TGT|THR_OUT|STR_OUT)=(-?\d+)\b")
# Printed as "RSSI=-42": the firmware writes the minus itself and the value
# after it is unsigned, so the sign is part of the format, not of the number.
_RE_RSSI = re.compile(r"\bRSSI=-(\d+)\b")
_RE_CHANNEL = re.compile(r"\bC(\d{1,2})=(-?\d+)\b")
_RE_KNIFE = re.compile(r"\bKNIFE=([A-Z]+)\(c(\d+)=(-?\d+)\)")
_RE_TRIG = re.compile(r"\bTRIG=([A-Z]+)\(arm c(\d+) fire c(\d+)\)")

# "X-66.4/Y-166.3/Z113.2" -- one shape for all three sensor groups, written by
# consoleWriteXyz().
_XYZ = r"X(-?\d+(?:\.\d+)?)/Y(-?\d+(?:\.\d+)?)/Z(-?\d+(?:\.\d+)?)"
_RE_ACC = re.compile(r"\bACC=(?:%s|(NOIMU))" % _XYZ)
_RE_FLIP = re.compile(r"\bFLIP=(TRUE|FALSE)\b")
_RE_ACCEL_G = re.compile(r"\bACCEL_G=(?:%s|(NOIMU))" % _XYZ)
_RE_GYRO = re.compile(r"\bGYRO_DPS=(?:%s|(NOIMU))" % _XYZ)
_RE_PEAK_G = re.compile(r"\bPEAK_G=(-?\d+(?:\.\d+)?)")

_RE_RAW_HEAD = re.compile(r"^RAW\s+(\S+)\s+baud=(\d+)")
_RE_RAW_BYTE = re.compile(r"\b([0-9A-Fa-f]{2}):(\d+)\b")

# A channel reading outside this band is not a switch position -- it is an
# unset or corrupt value. Matches TRIGGER_CHANNEL_VALID_MIN_US/MAX_US in
# config.h section 7, which is what the firmware itself refuses to act on.
CHANNEL_VALID_MIN_US = 900
CHANNEL_VALID_MAX_US = 2100


@dataclass
class BoardInfo:
    """The compile-time choices, straight off the BOOT banner.

    All strings, deliberately: these are shown, not computed with, and the
    banner is the authoritative record of which binary is running. `build` in
    particular is how a capture is tied to a firmware -- a board that silently
    failed to take an upload is otherwise indistinguishable from one that took
    it and behaved the same.
    """

    build: str = ""
    proto: str = ""
    baud: str = ""
    telem: str = ""
    thr_ch: str = ""
    str_ch: str = ""
    aux: str = ""
    imu: str = ""
    cfg: str = ""
    seen: bool = False


@dataclass
class LinkStats:
    """Wire-level counters. Which of these moves says where a fault is.

    See the table above the getters in lib/CrsfSerial/CrsfSerial.h: bytes with
    no frames is the wrong wire format, frames with rf_down is a bind problem,
    and channel frames with the link up means the receiver end is healthy.
    """

    protocol: str = ""
    up: bool = False
    rf_down: bool = False
    bytes_received: int | None = None
    good_frames: int | None = None
    crc_errors: int | None = None
    channel_frames: int | None = None
    short_frames: int | None = None
    # SBUS frames refused by the firmware's glitch filter. 0 on CRSF, which
    # has a CRC and needs none. A count that climbs while the car is being
    # driven means the threshold is too low and real input is being thrown
    # away -- the opposite of the fault it was added for.
    glitch_frames: int | None = None
    lq: int | None = None
    rssi_dbm: int | None = None
    # Derived from consecutive monitor lines rather than sent by the board:
    # the absolute byte count is hard to read at a glance, while the rate
    # answers "is anything arriving right now".
    byte_rate: float | None = None


@dataclass
class Outputs:
    """What the firmware is commanding, and the state of each feature.

    thr_target vs thr_output is the whole of the throttle shaping: if the
    target is already extreme the channel is wrong, and if the target is
    neutral while the output is not, the ramp or the PWM is.
    """

    thr_target: int | None = None
    thr_output: int | None = None
    str_output: int | None = None
    knife_state: str = ""
    knife_channel: int | None = None
    knife_us: int | None = None
    trigger_state: str = ""
    trigger_arm_channel: int | None = None
    trigger_fire_channel: int | None = None


@dataclass
class Imu:
    """Orientation, and the raw sample behind it.

    `angles_valid` false means the firmware said ACC=NOIMU: the sensor is not
    returning usable gravity readings, which is a different thing from the car
    being level and must not be drawn as an angle. The raw groups can still be
    present in that case, and are exactly what shows why.
    """

    pitch_deg: float | None = None
    roll_deg: float | None = None
    tilt_deg: float | None = None
    flipped: bool | None = None
    angles_valid: bool = False
    accel_g: tuple[float, float, float] | None = None
    gyro_dps: tuple[float, float, float] | None = None
    peak_g: float | None = None
    raw_valid: bool = False


@dataclass
class RawCapture:
    """One `raw` command's dump: the bytes on the wire, with inter-byte gaps.

    The gaps are measured when each byte is read out of the UART, not when it
    arrived, so they are meaningful inside a burst and near-zero across a
    backlog that a late loop() drained in one go.
    """

    protocol: str = ""
    baud: int | None = None
    bytes: list[int] = field(default_factory=list)
    gaps_us: list[int] = field(default_factory=list)
    complete: bool = False


@dataclass
class ChannelStats:
    """Lowest and highest each channel has reached since the last reset.

    The span between them is the thing worth seeing. A channel nobody is
    touching should hold one value; what it actually does is wander a few
    microseconds, and that wander is what a servo answers by twitching. Having
    the number makes "the wheels move on their own" a measurement instead of
    an impression, and tells you what to set STEERING_DEADBAND_US above.

    An occasional large span on a channel that is otherwise quiet is a
    different fault from a steady small one: it is a corrupt frame getting
    through, which on SBUS is possible because the format carries no CRC.
    """

    lo: list[int | None] = field(
        default_factory=lambda: [None] * NUM_CHANNELS)
    hi: list[int | None] = field(
        default_factory=lambda: [None] * NUM_CHANNELS)
    samples: int = 0

    def observe(self, channels: list[int | None]) -> None:
        counted = False
        for n, value in enumerate(channels):
            if value is None:
                continue
            counted = True
            if self.lo[n] is None or value < self.lo[n]:
                self.lo[n] = value
            if self.hi[n] is None or value > self.hi[n]:
                self.hi[n] = value
        if counted:
            self.samples += 1

    def span(self, index: int) -> int | None:
        """Peak-to-peak for one channel, 0-based, or None if never seen."""
        lo, hi = self.lo[index], self.hi[index]
        if lo is None or hi is None:
            return None
        return hi - lo

    def reset(self) -> None:
        self.lo = [None] * NUM_CHANNELS
        self.hi = [None] * NUM_CHANNELS
        self.samples = 0


@dataclass
class BoardState:
    info: BoardInfo = field(default_factory=BoardInfo)
    link: LinkStats = field(default_factory=LinkStats)
    outputs: Outputs = field(default_factory=Outputs)
    imu: Imu = field(default_factory=Imu)
    raw: RawCapture | None = None
    channels: list[int | None] = field(
        default_factory=lambda: [None] * NUM_CHANNELS)
    stats: ChannelStats = field(default_factory=ChannelStats)
    monitor_lines: int = 0

    def mapped_channels(self, fallback: dict[int, str] | None = None
                        ) -> dict[int, str]:
        """Channel number -> short tag, for the channels the firmware uses.

        Preferred from what the board reports, because that describes the
        firmware actually running rather than whatever config.h says today. A
        feature compiled out reports channel 0 (CH_NONE) and is left out.

        `fallback` fills in from config.h for anything the board has not told
        us yet -- the assignments come from the BOOT banner and the monitor
        line, so a console attached after the board booted would otherwise
        show no labels at all until the next power cycle.
        """
        out: dict[int, str] = dict(fallback or {})

        def put(raw, tag):
            try:
                num = int(raw)
            except (TypeError, ValueError):
                return
            if 1 <= num <= NUM_CHANNELS:
                out.setdefault(num, tag)

        reported = [(self.info.thr_ch, "THR"), (self.info.str_ch, "STR"),
                    (self.outputs.knife_channel, "KNIFE"),
                    (self.outputs.trigger_arm_channel, "ARM"),
                    (self.outputs.trigger_fire_channel, "FIRE")]

        # Once the board has placed a tag, that tag belongs to its channel and
        # to no other. Clearing only the slot it named would leave a stale
        # fallback entry behind when config.h has since been edited to move
        # the function -- two channels both labelled THR, which is worse than
        # no label at all.
        placed = set()
        for raw, tag in reported:
            try:
                num = int(raw)
            except (TypeError, ValueError):
                continue
            if 1 <= num <= NUM_CHANNELS:
                placed.add(tag)
        for number in [n for n, tag in out.items() if tag in placed]:
            out.pop(number, None)

        for raw, tag in reported:
            put(raw, tag)
        return out


def channel_is_valid(us: int | None) -> bool:
    """Whether a reading is a real switch/stick position at all."""
    if us is None:
        return False
    return CHANNEL_VALID_MIN_US <= us <= CHANNEL_VALID_MAX_US


def _xyz(match: re.Match, start: int) -> tuple[float, float, float] | None:
    """Three floats out of an X/Y/Z group, or None if it said NOIMU."""
    if match.group(start) is None:
        return None
    return (float(match.group(start)),
            float(match.group(start + 1)),
            float(match.group(start + 2)))


def parse_boot_banner(line: str) -> dict[str, str]:
    """The BOOT banner's key=value pairs, with spaces kept inside values."""
    body = line[line.index("BOOT") + 4:]
    hits = list(_RE_BOOT_KEY.finditer(body))
    out: dict[str, str] = {}
    for n, m in enumerate(hits):
        end = hits[n + 1].start() if n + 1 < len(hits) else len(body)
        out[m.group(1)] = body[m.end():end].strip()
    return out


class ConsoleParser:
    """Folds console lines into a BoardState.

    Stateful on purpose. The firmware prints only what it has been asked to
    print -- the channel monitor can be off, the sensor readout can be off or
    on its own line -- so a field absent from one line means "not reported",
    never "zero". Each line therefore updates what it carries and leaves the
    rest standing.
    """

    def __init__(self, log_lines: int = 500):
        self.state = BoardState()
        self.log: deque[str] = deque(maxlen=log_lines)
        self._last_bytes: int | None = None
        self._last_monotonic: float | None = None
        self._raw_in_progress: RawCapture | None = None

    # ---- feeding ---------------------------------------------------------

    def feed(self, line: str, now: float | None = None) -> str:
        """Absorb one line. Returns the KIND_* it was treated as."""
        text = line.strip()
        if not text:
            return KIND_EMPTY

        if self._raw_in_progress is not None:
            if self._absorb_raw_body(text):
                return KIND_RAW

        if text.startswith("BOOT ") or text.startswith("BOOT\t"):
            self._apply_boot(text)
            self.log.append(text)
            return KIND_BOOT

        head = _RE_RAW_HEAD.match(text)
        if head:
            self._raw_in_progress = RawCapture(
                protocol=head.group(1), baud=int(head.group(2)))
            return KIND_RAW

        monitor = _RE_MONITOR_HEAD.match(text)
        if monitor:
            self._apply_monitor(text, monitor, now)
            return KIND_MONITOR

        # A sensor readout on its own line. Tested after the monitor line,
        # because in caInline mode the same groups ride on the end of one.
        if _RE_ACC.search(text) or _RE_ACCEL_G.search(text) or _RE_GYRO.search(text):
            self._apply_sensors(text)
            return KIND_SENSOR

        self.log.append(text)
        return KIND_LOG

    def reset_channel_stats(self) -> None:
        """Start the min/max window again, e.g. after moving the sticks."""
        self.state.stats.reset()

    def feed_chunk(self, chunk: str, now: float | None = None) -> list[str]:
        """Split a serial read on newlines and feed each complete line.

        Returns the kinds seen. An unterminated tail is held until the rest of
        it arrives, so a line split across two reads is not parsed twice.
        """
        kinds: list[str] = []
        buffered = getattr(self, "_tail", "") + chunk.replace("\r\n", "\n").replace("\r", "\n")
        parts = buffered.split("\n")
        self._tail = parts.pop()
        for part in parts:
            kinds.append(self.feed(part, now))
        return kinds

    # ---- per-kind handling ----------------------------------------------

    def _apply_boot(self, text: str) -> None:
        fields = parse_boot_banner(text)
        info = self.state.info
        for key in _BOOT_KEYS:
            if key in fields:
                setattr(info, key, fields[key])
        info.seen = True
        # A banner means the board has restarted, so counters that only ever
        # climb have gone back to zero. Drop the baseline rather than
        # reporting a large negative jump -- and drop the rate with it, since
        # the figure standing there describes the run that has just ended.
        self._last_bytes = None
        self._last_monotonic = None
        self.state.link.byte_rate = None

    def _apply_monitor(self, text: str, head: re.Match, now: float | None) -> None:
        link = self.state.link
        link.protocol = head.group(1)
        link.up = head.group(2) == "UP"
        link.rf_down = "RFDOWN" in text

        counters = {m.group(1): int(m.group(2)) for m in _RE_COUNTER.finditer(text)}
        link.bytes_received = counters.get("B", link.bytes_received)
        link.good_frames = counters.get("F", link.good_frames)
        link.crc_errors = counters.get("CRCERR", link.crc_errors)
        link.channel_frames = counters.get("CH", link.channel_frames)
        link.short_frames = counters.get("SHORT", link.short_frames)
        link.glitch_frames = counters.get("GLITCH", link.glitch_frames)
        link.lq = counters.get("LQ", link.lq)

        rssi = _RE_RSSI.search(text)
        if rssi:
            link.rssi_dbm = -int(rssi.group(1))

        outputs = self.state.outputs
        outputs.thr_target = counters.get("THR_TGT", outputs.thr_target)
        outputs.thr_output = counters.get("THR_OUT", outputs.thr_output)
        outputs.str_output = counters.get("STR_OUT", outputs.str_output)

        knife = _RE_KNIFE.search(text)
        if knife:
            outputs.knife_state = knife.group(1)
            outputs.knife_channel = int(knife.group(2))
            outputs.knife_us = int(knife.group(3))

        trig = _RE_TRIG.search(text)
        if trig:
            outputs.trigger_state = trig.group(1)
            outputs.trigger_arm_channel = int(trig.group(2))
            outputs.trigger_fire_channel = int(trig.group(3))

        # Channel values are stripped out before the counters are scanned in
        # spirit only -- C1=.. cannot collide with a counter name -- but a
        # channel list that CONSOLE_CHANNEL_VALUES has switched off simply
        # yields no matches, and the last known values are kept.
        for m in _RE_CHANNEL.finditer(text):
            num = int(m.group(1))
            if 1 <= num <= NUM_CHANNELS:
                self.state.channels[num - 1] = int(m.group(2))

        self.state.stats.observe(self.state.channels)
        self._update_byte_rate(link, now)
        self._apply_sensors(text)
        self.state.monitor_lines += 1

    def _update_byte_rate(self, link: LinkStats, now: float | None) -> None:
        if now is None or link.bytes_received is None:
            return
        if self._last_bytes is not None and self._last_monotonic is not None:
            elapsed = now - self._last_monotonic
            delta = link.bytes_received - self._last_bytes
            # A negative delta means the board restarted between lines.
            if elapsed > 0 and delta >= 0:
                link.byte_rate = delta / elapsed
        self._last_bytes = link.bytes_received
        self._last_monotonic = now

    def _apply_sensors(self, text: str) -> None:
        imu = self.state.imu

        acc = _RE_ACC.search(text)
        if acc:
            angles = _xyz(acc, 1)
            if angles is None:
                imu.angles_valid = False
            else:
                imu.pitch_deg, imu.roll_deg, imu.tilt_deg = angles
                imu.angles_valid = True

        flip = _RE_FLIP.search(text)
        if flip:
            imu.flipped = flip.group(1) == "TRUE"

        accel = _RE_ACCEL_G.search(text)
        if accel:
            imu.accel_g = _xyz(accel, 1)
            imu.raw_valid = imu.accel_g is not None

        gyro = _RE_GYRO.search(text)
        if gyro:
            imu.gyro_dps = _xyz(gyro, 1)
            if imu.gyro_dps is not None:
                imu.raw_valid = True

        peak = _RE_PEAK_G.search(text)
        if peak:
            imu.peak_g = float(peak.group(1))

    def _absorb_raw_body(self, text: str) -> bool:
        """A line inside a RAW block. False if the block has ended."""
        capture = self._raw_in_progress
        if text.startswith("RAW end"):
            capture.complete = True
            self.state.raw = capture
            self._raw_in_progress = None
            return True
        pairs = _RE_RAW_BYTE.findall(text)
        if not pairs:
            # Not part of the dump after all -- a log line landed inside it.
            # Keep what was collected rather than discarding the block.
            self.state.raw = capture
            self._raw_in_progress = None
            return False
        for value, gap in pairs:
            capture.bytes.append(int(value, 16))
            capture.gaps_us.append(int(gap))
        return True


# The console commands the firmware answers, from handleSerialCommand() in
# src/console.cpp. Exposed as data so the window can offer buttons for them
# without a second list to keep in step.
COMMANDS = [
    ("channels", "cmd.channels"),
    ("chvals", "cmd.chvals"),
    ("accel", "cmd.accel"),
    ("imu", "cmd.imu"),
    ("log", "cmd.log"),
    ("raw", "cmd.raw"),
]
