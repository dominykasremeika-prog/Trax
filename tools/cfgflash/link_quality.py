"""Turns the link counters into a verdict.

The counters already say everything needed to tell a healthy receiver link
from a broken one, but only if you divide the right pair of them. That is the
step this module does, because the division is where the diagnosis lives:

    bytes arriving, frames decoding      -> the link works
    bytes arriving, frames NOT decoding  -> the wire is delivering corruption

The second case is the one worth building for. It looks like a dead receiver
from every individual field -- the channels freeze, the link reads DOWN -- and
it is nothing of the sort: the transmitter is fine, the receiver is fine, the
baud is right, and something between them is mangling bits. Nothing in the
firmware can fix that, so the tool's job is to say so quickly instead of
letting it be mistaken for a configuration problem.

THE KEY RATIO is decode efficiency: how many of the bytes that arrived ended
up inside a frame that decoded. On SBUS every frame is exactly 25 bytes, so
the arithmetic is honest and direct:

    efficiency = frames_per_second * 25 / bytes_per_second

Real numbers from a car whose fibre link had a dirty connector, against the
same car with it cleaned:

    dirty    2421 B/s,   0.5 frames/s  ->   0.5%   nothing decodes
    clean    2778 B/s, 111.1 frames/s  -> 100.0%   every byte accounted for

Those two are not a matter of degree, and no single counter separates them.

CRSF is assessed differently and deliberately so: its frames vary in length,
so bytes per frame is not a constant and the ratio above has no meaning. It
carries a CRC instead, which SBUS does not, so corruption shows up directly
as crcErrors rather than having to be inferred.

Pure arithmetic, no Qt: the thresholds are the part worth testing.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass, field

# Verdicts, worst to best.
NO_DATA = "no_data"        # nothing is arriving at all
NO_DECODE = "no_decode"    # bytes arrive, nothing decodes -- the interesting one
POOR = "poor"
DEGRADED = "degraded"
GOOD = "good"
UNKNOWN = "unknown"        # not enough samples yet

SEVERITY_INFO = "info"
SEVERITY_WARN = "warn"
SEVERITY_BAD = "bad"

# One SBUS frame, always. This is what makes the efficiency ratio exact.
SBUS_FRAME_BYTES = 25

# Frames per second a healthy SBUS link delivers: every 7ms in high-speed
# mode, every 14ms in analogue mode, so anything in this band is normal.
SBUS_FRAME_RATE_MIN = 50.0
SBUS_FRAME_RATE_MAX = 160.0

# Decode efficiency bands. 0.95 rather than 1.0 because a capture window that
# starts or ends mid-frame costs a fraction of a frame either way.
EFFICIENCY_GOOD = 0.95
EFFICIENCY_DEGRADED = 0.80
EFFICIENCY_POOR = 0.40

# A link cannot be judged from one sample, and a short window exaggerates
# whatever happened to land in it.
MIN_SAMPLES = 3
MIN_SECONDS = 1.5


@dataclass
class Finding:
    """One thing worth saying, with the measurement that justifies it."""

    severity: str
    key: str                 # i18n key for the sentence
    detail: str = ""         # the number, already formatted
    values: dict = field(default_factory=dict)   # for the i18n format call


@dataclass
class LinkAssessment:
    verdict: str = UNKNOWN
    score: int | None = None          # 0-100, for a bar
    efficiency: float | None = None   # fraction of bytes that became frames
    byte_rate: float | None = None
    frame_rate: float | None = None
    glitch_rate: float | None = None
    short_rate: float | None = None
    crc_rate: float | None = None
    window_s: float = 0.0
    findings: list[Finding] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return self.verdict == GOOD


class RateWindow:
    """A rolling window of counter snapshots, for differencing into rates.

    Rates and not totals: the totals have been climbing since the board booted
    and say nothing about what the link is doing now. A window also means a
    link that recovers stops being judged on how it behaved before.
    """

    def __init__(self, seconds: float = 8.0):
        self.seconds = seconds
        self._samples: deque = deque()

    def add(self, now: float, counters: dict) -> None:
        self._samples.append((now, dict(counters)))
        while len(self._samples) > 2 and now - self._samples[0][0] > self.seconds:
            self._samples.popleft()

    def reset(self) -> None:
        self._samples.clear()

    @property
    def span(self) -> float:
        if len(self._samples) < 2:
            return 0.0
        return self._samples[-1][0] - self._samples[0][0]

    @property
    def samples(self) -> int:
        return len(self._samples)

    def rate(self, key: str) -> float | None:
        """Counts per second for one counter across the window."""
        if len(self._samples) < 2:
            return None
        t0, first = self._samples[0]
        t1, last = self._samples[-1]
        a, b = first.get(key), last.get(key)
        if a is None or b is None or t1 <= t0:
            return None
        delta = b - a
        if delta < 0:
            return None          # the board restarted inside the window
        return delta / (t1 - t0)


def assess(window: RateWindow, protocol: str, link_up: bool,
           rf_down: bool = False, lq: int | None = None) -> LinkAssessment:
    """Judge the link from a window of counters."""
    out = LinkAssessment(window_s=window.span)
    if window.samples < MIN_SAMPLES or window.span < MIN_SECONDS:
        out.findings.append(Finding(SEVERITY_INFO, "lq.collecting"))
        return out

    out.byte_rate = window.rate("B")
    out.frame_rate = window.rate("F")
    out.glitch_rate = window.rate("GLITCH")
    out.short_rate = window.rate("SHORT")
    out.crc_rate = window.rate("CRCERR")

    if out.byte_rate is None:
        out.findings.append(Finding(SEVERITY_INFO, "lq.collecting"))
        return out

    # --- nothing on the wire ---------------------------------------------
    if out.byte_rate < 1.0:
        out.verdict = NO_DATA
        out.score = 0
        out.findings.append(Finding(SEVERITY_BAD, "lq.no_bytes"))
        return out

    is_sbus = protocol.upper() == "SBUS"

    if is_sbus:
        _assess_sbus(out, link_up)
    else:
        _assess_crsf(out, link_up)

    # --- things that apply to either protocol ----------------------------
    if rf_down:
        out.findings.append(Finding(SEVERITY_BAD, "lq.rf_down"))
    if lq is not None and lq > 0 and lq < 50:
        out.findings.append(Finding(
            SEVERITY_WARN, "lq.low_lq", values={"lq": lq}))

    if out.glitch_rate:
        out.findings.append(Finding(
            SEVERITY_WARN, "lq.glitches",
            values={"rate": "%.1f" % out.glitch_rate}))

    return out


def _assess_sbus(out: LinkAssessment, link_up: bool) -> None:
    """SBUS: every frame is 25 bytes, so efficiency is exact."""
    frame_rate = out.frame_rate or 0.0
    out.efficiency = min(1.0, frame_rate * SBUS_FRAME_BYTES / out.byte_rate)

    # Bytes arriving and nothing decoding. The whole reason this exists.
    if frame_rate < 1.0:
        out.verdict = NO_DECODE
        out.score = 0
        out.findings.append(Finding(
            SEVERITY_BAD, "lq.no_decode",
            values={"bytes": "%.0f" % out.byte_rate}))
        out.findings.append(Finding(SEVERITY_INFO, "lq.no_decode_hint"))
        return

    eff = out.efficiency
    out.score = int(round(100 * eff))

    if eff >= EFFICIENCY_GOOD:
        out.verdict = GOOD
        out.findings.append(Finding(
            SEVERITY_INFO, "lq.healthy",
            values={"frames": "%.0f" % frame_rate,
                    "pct": "%.0f" % (100 * eff)}))
    else:
        lost = 100.0 * (1.0 - eff)
        out.verdict = (DEGRADED if eff >= EFFICIENCY_DEGRADED
                       else POOR if eff >= EFFICIENCY_POOR else NO_DECODE)
        out.findings.append(Finding(
            SEVERITY_BAD if eff < EFFICIENCY_DEGRADED else SEVERITY_WARN,
            "lq.byte_loss",
            values={"pct": "%.0f" % lost, "frames": "%.0f" % frame_rate}))
        out.findings.append(Finding(SEVERITY_INFO, "lq.byte_loss_hint"))

    if frame_rate < SBUS_FRAME_RATE_MIN:
        out.findings.append(Finding(
            SEVERITY_WARN, "lq.slow_frames",
            values={"frames": "%.0f" % frame_rate}))
    elif frame_rate > SBUS_FRAME_RATE_MAX:
        out.findings.append(Finding(
            SEVERITY_WARN, "lq.fast_frames",
            values={"frames": "%.0f" % frame_rate}))

    # On SBUS this counts bytes thrown away hunting for frame alignment, so
    # it moves only when frames are failing to line up.
    if out.short_rate and out.short_rate > 10:
        out.findings.append(Finding(
            SEVERITY_WARN, "lq.resync",
            values={"rate": "%.0f" % out.short_rate}))

    if not link_up:
        out.findings.append(Finding(SEVERITY_BAD, "lq.link_down"))


def _assess_crsf(out: LinkAssessment, link_up: bool) -> None:
    """CRSF: variable frame length, but it carries a CRC that SBUS lacks."""
    frame_rate = out.frame_rate or 0.0
    crc_rate = out.crc_rate or 0.0

    if frame_rate < 1.0:
        out.verdict = NO_DECODE
        out.score = 0
        out.findings.append(Finding(
            SEVERITY_BAD, "lq.no_decode",
            values={"bytes": "%.0f" % out.byte_rate}))
        out.findings.append(Finding(SEVERITY_INFO, "lq.no_decode_hint"))
        return

    total = frame_rate + crc_rate
    good_fraction = frame_rate / total if total > 0 else 0.0
    out.efficiency = good_fraction
    out.score = int(round(100 * good_fraction))

    if good_fraction >= 0.99:
        out.verdict = GOOD
        out.findings.append(Finding(
            SEVERITY_INFO, "lq.healthy",
            values={"frames": "%.0f" % frame_rate, "pct": "100"}))
    else:
        bad = 100.0 * (1.0 - good_fraction)
        out.verdict = DEGRADED if good_fraction >= 0.95 else POOR
        out.findings.append(Finding(
            SEVERITY_WARN if good_fraction >= 0.95 else SEVERITY_BAD,
            "lq.crc_errors",
            values={"pct": "%.1f" % bad, "rate": "%.0f" % crc_rate}))

    if not link_up:
        out.findings.append(Finding(SEVERITY_BAD, "lq.link_down"))
