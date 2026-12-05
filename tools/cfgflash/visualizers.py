"""Graphical views of the settings that are hard to read as numbers.

A throttle ramp is five settings that only make sense together: how far a
"full" application is, how long one takes, what shape it follows, how much of
the travel skips the ramp entirely, and how much brake is allowed. Reading
those five numbers and picturing the result is the part people get wrong, so
this draws it instead.

THE MATHS HERE MIRRORS THE FIRMWARE, and that is the whole value of it. Every
curve is computed the way src/outputs.cpp computes it -- the same free zone,
the same proportional duration, the same squared progress for trExponential,
the same brake scaling. A pretty curve that did not match what the ESC
receives would be worse than the numbers it replaced, because it would be
believed. The model functions are pure and unit-tested against the firmware's
own arithmetic; only the painting lives in the widgets.

See config.h sections 3 and 4 for the settings, and throttleUpdate() and
steeringApplyLimit() in src/outputs.cpp for the originals.
"""

from __future__ import annotations

from dataclasses import dataclass

from PySide6.QtCore import QPointF, Qt
from PySide6.QtGui import QColor, QFont, QPainter, QPainterPath, QPen, QPolygonF
from PySide6.QtWidgets import QSizePolicy, QWidget

from i18n import tr

# Shared with monitor.py; style.qss carries the same values for QSS-styled
# widgets. Painted widgets cannot read QSS, so the palette is repeated.
COL_BG = QColor("#1A1C17")
COL_PANEL = QColor("#23261F")
COL_BORDER = QColor("#3A3F33")
COL_TEXT = QColor("#C8CCB8")
COL_AMBER = QColor("#D4A017")
COL_GREEN = QColor("#6B8E23")
COL_RED = QColor("#B22222")
COL_DIM = QColor("#6A6F5C")

# Ramp mode tokens, as they appear in config.h (eThrottleRamp).
RAMP_LINEAR = "trLinear"
RAMP_EXPONENTIAL = "trExponential"


# ==========================================================================
# Model -- pure arithmetic, mirroring src/outputs.cpp
# ==========================================================================


@dataclass
class SpeedMode:
    """One position of the CH_SPEED_MODE switch.

    A mode scales how far from neutral the stick may command, and -- when
    SPEED_MODE_SCALES_RAMP is set -- the ramp times by the same figure.
    Scaling both is what makes a mode feel like a smaller version of the car
    rather than the same car with less top end, and it is worth seeing drawn
    because of what it does to the rate: ramp duration already scales with
    distance, so a third of the travel over a third of the time is three
    times the acceleration. A low mode set up that way is brisk to its lower
    limit, not gentle to it.
    """

    name: str
    scale: float


@dataclass
class ThrottleSettings:
    """The section 4 settings a ramp is made of."""

    neutral_us: int = 1500
    span_us: int = 500
    ramp_ms: int = 1000
    ramp_mode: str = RAMP_EXPONENTIAL
    brake_ramp_ms: int = 1000
    brake_ramp_mode: str = RAMP_EXPONENTIAL
    ramp_start_pct: float = 10.0
    brake_ramp_start_pct: float = 100.0
    brake_limit_pct: float = 100.0
    reverse_dwell_ms: int = 100
    calibration: bool = False
    # Travel scale of the mode being drawn, and whether it scales the ramps.
    speed_scale: float = 1.0
    speed_scales_ramp: bool = True


def shape_progress(fraction: float, mode: str) -> float:
    """throttleShapeProgress(): linear passes through, exponential squares.

    Squared and not an exponential decay, despite the name: the curve has to
    accelerate, so that a power application stays off the traction limit at
    the start and a brake leads with a light touch. A first-order lag would
    make its largest jump on the very first tick, which is the opposite.
    """
    fraction = max(0.0, min(1.0, fraction))
    if mode != RAMP_EXPONENTIAL:
        return fraction
    return fraction * fraction


def free_zone_us(settings: ThrottleSettings, forward: bool) -> float:
    """throttleFreeZoneMilli(): travel either side of neutral that skips the ramp.

    Separate percentages per side. At 100% the whole of that side is free,
    which is how a ramp is switched off without zeroing its time.
    """
    pct = settings.ramp_start_pct if forward else settings.brake_ramp_start_pct
    return settings.span_us * max(0.0, pct) / 100.0


def apply_brake_limit(settings: ThrottleSettings, us: float) -> float:
    """throttleApplyBrakeLimit(): scales the brake side rather than clipping it.

    Scaling keeps the far half of the stick doing something; clipping would
    leave it dead.
    """
    if settings.calibration or us >= settings.neutral_us:
        return us
    if settings.brake_limit_pct >= 100.0:
        return us
    travel = settings.neutral_us - us
    return settings.neutral_us - travel * settings.brake_limit_pct / 100.0


def ramp_duration_ms(settings: ThrottleSettings, distance_us: float,
                     leg_ramp_ms: int) -> float:
    """Duration scales with distance, which is what keeps the *rate* constant.

    A half-throw application takes half as long as a full one rather than
    being stretched over the same period. THROTTLE_RAMP_SPAN_US is the
    distance a quoted ramp time refers to.
    """
    if leg_ramp_ms <= 0 or settings.span_us <= 0:
        return 0.0
    return abs(distance_us) * leg_ramp_ms / float(settings.span_us)


def scaled_for_mode(settings: ThrottleSettings, scale: float) -> ThrottleSettings:
    """The same settings as the given speed mode sees them.

    THROTTLE_RAMP_SPAN_US is NOT scaled, and that is the whole subtlety. In
    the firmware the span is a fixed reference -- the distance a quoted ramp
    time refers to -- while the mode scales the commanded travel and the ramp
    times. Scaling the span here as well would quietly cancel the effect out:
    duration is distance * ramp_ms / span, so shrinking all three leaves the
    duration at ramp_ms/3 instead of the ramp_ms/9 the firmware produces.

    Getting that wrong is exactly the failure this module exists to avoid --
    a curve that looks reasonable and is not what the ESC will receive.
    """
    out = ThrottleSettings(**vars(settings))
    out.speed_scale = scale
    if scale >= 1.0:
        return out
    if settings.speed_scales_ramp:
        out.ramp_ms = max(1, int(round(settings.ramp_ms * scale)))
        out.brake_ramp_ms = max(1, int(round(settings.brake_ramp_ms * scale)))
    return out


def throttle_trace(settings: ThrottleSettings, forward: bool,
                   samples: int = 160) -> tuple[list[tuple[float, float]], float]:
    """One slammed-stick application: [(t_ms, output_us)], and its total time.

    The stick goes from neutral to its endpoint at t=0 and stays there, which
    is the worst case the ramp exists to smooth and the one worth drawing.

    Three parts, in the firmware's order:
      1. the free zone is handed to the ESC immediately -- a step, not a ramp
      2. the ramp runs from the free zone's edge to the target
      3. it holds there

    In calibration mode there is no step and no ramp: the stick reaches the
    ESC unaltered, which is drawn as the instant jump it is.
    """
    reach = settings.span_us * settings.speed_scale
    target = settings.neutral_us + (reach if forward else -reach)
    if not forward:
        target = apply_brake_limit(settings, target)

    if settings.calibration:
        return [(0.0, settings.neutral_us), (0.0, target)], 0.0

    free = free_zone_us(settings, forward)
    leg_ms = settings.ramp_ms if forward else settings.brake_ramp_ms
    mode = settings.ramp_mode if forward else settings.brake_ramp_mode

    # The step: whichever is nearer to neutral, the free-zone edge or the
    # target itself. A free zone wider than the throw means no ramp at all.
    reach = min(free, abs(target - settings.neutral_us))
    start = settings.neutral_us + (reach if forward else -reach)

    distance = target - start
    duration = ramp_duration_ms(settings, distance, leg_ms)

    points = [(0.0, settings.neutral_us), (0.0, start)]
    if duration <= 0.0 or abs(distance) < 1e-9:
        points.append((0.0, target))
        return points, 0.0

    for n in range(1, samples + 1):
        fraction = n / samples
        t = fraction * duration
        value = start + distance * shape_progress(fraction, mode)
        points.append((t, value))
    return points, duration


def reversal_trace(settings: ThrottleSettings,
                   samples: int = 120) -> tuple[list[tuple[float, float]], float]:
    """Full forward to full reverse: brake to neutral, dwell, then launch.

    Crossing neutral is a stop followed by a launch the other way, not one
    continuous sweep -- and the dwell in the middle is a flat section nobody
    predicts from the numbers. This is the trace that shows why the car takes
    as long as it does to change direction.
    """
    reach = settings.span_us * settings.speed_scale
    forward_end = settings.neutral_us + reach
    reverse_end = apply_brake_limit(settings, settings.neutral_us - reach)

    if settings.calibration:
        return [(0.0, forward_end), (0.0, reverse_end)], 0.0

    points: list[tuple[float, float]] = [(0.0, forward_end)]
    t = 0.0

    # Leg 1: brake down to neutral, on the brake ramp.
    brake_distance = settings.neutral_us - forward_end
    brake_ms = ramp_duration_ms(settings, brake_distance, settings.brake_ramp_ms)
    if brake_ms > 0:
        for n in range(1, samples + 1):
            fraction = n / samples
            points.append((fraction * brake_ms,
                           forward_end + brake_distance
                           * shape_progress(fraction, settings.brake_ramp_mode)))
        t = brake_ms
    else:
        points.append((0.0, settings.neutral_us))

    # Leg 2: the neutral dwell. Flat, and the ESC needs it to release its
    # reverse lockout.
    if settings.reverse_dwell_ms > 0:
        t += settings.reverse_dwell_ms
        points.append((t, settings.neutral_us))

    # Leg 3: out the other side on the power ramp, from the free-zone edge.
    free = free_zone_us(settings, forward=False)
    reach = min(free, abs(reverse_end - settings.neutral_us))
    start = settings.neutral_us - reach
    points.append((t, start))
    distance = reverse_end - start
    power_ms = ramp_duration_ms(settings, distance, settings.ramp_ms)
    if power_ms > 0:
        for n in range(1, samples + 1):
            fraction = n / samples
            points.append((t + fraction * power_ms,
                           start + distance
                           * shape_progress(fraction, settings.ramp_mode)))
        t += power_ms
    else:
        points.append((t, reverse_end))
    return points, t


@dataclass
class SteeringSettings:
    """The section 3 settings that decide where the wheels can point."""

    centre_us: int = 1500
    limit_left_us: int = 1000
    limit_right_us: int = 2000
    stick_centre_us: int = 1500
    full_lock_us: int = 500
    inverted: bool = False


def steering_output_us(settings: SteeringSettings, stick_us: float) -> float:
    """steeringApplyLimit(): scale the stick into the allowed travel, then bound it.

    Measured from the STICK centre and not from the trim: those are different
    numbers, and using the trim for both makes a centred stick read as an
    off-centre input, which then scales the trim itself away.
    """
    offset = stick_us - settings.stick_centre_us
    if settings.inverted:
        offset = -offset
    travel = (settings.limit_right_us - settings.centre_us) if offset >= 0 \
        else (settings.centre_us - settings.limit_left_us)
    if settings.full_lock_us <= 0 or travel >= settings.full_lock_us:
        out = settings.centre_us + offset
    else:
        out = settings.centre_us + offset * travel / float(settings.full_lock_us)
    # Then bound it, because the scaling above alone does not.
    return max(float(settings.limit_left_us),
               min(float(settings.limit_right_us), out))


def steering_trace(settings: SteeringSettings,
                   samples: int = 120) -> list[tuple[float, float]]:
    """Stick position in, servo pulse out, across the whole stick throw."""
    lo = settings.stick_centre_us - settings.full_lock_us
    hi = settings.stick_centre_us + settings.full_lock_us
    out = []
    for n in range(samples + 1):
        stick = lo + (hi - lo) * n / samples
        out.append((stick, steering_output_us(settings, stick)))
    return out


# ==========================================================================
# Widgets
# ==========================================================================


class Plot(QWidget):
    """Shared axes, grid and labelling for the two graphs below."""

    def __init__(self, parent=None):
        super().__init__(parent)
        # Deliberately small: the graph shares a splitter with the settings
        # table, and a tall minimum here is what squeezed the table down to a
        # single visible row on a small window.
        self.setMinimumHeight(90)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        self._margin_left = 52
        self._margin_bottom = 26
        self._margin_top = 20
        self._margin_right = 12

    # ---- geometry --------------------------------------------------------

    def _frame(self):
        return self.rect().adjusted(self._margin_left, self._margin_top,
                                    -self._margin_right, -self._margin_bottom)

    def _map(self, frame, x, y, xr, yr):
        x0, x1 = xr
        y0, y1 = yr
        fx = 0.0 if x1 == x0 else (x - x0) / (x1 - x0)
        fy = 0.0 if y1 == y0 else (y - y0) / (y1 - y0)
        return QPointF(frame.left() + fx * frame.width(),
                       frame.bottom() - fy * frame.height())

    def _small_font(self, p: QPainter) -> QFont:
        font = p.font()
        font.setPointSizeF(max(7.0, font.pointSizeF() - 1.0))
        return font

    def _draw_axes(self, p, frame, xr, yr, x_ticks, y_ticks,
                   x_label="", y_label=""):
        p.setFont(self._small_font(p))
        p.setPen(QPen(COL_BORDER))
        p.setBrush(COL_BG)
        p.drawRect(frame)

        for value, text in y_ticks:
            point = self._map(frame, xr[0], value, xr, yr)
            p.setPen(QPen(COL_BORDER, 1, Qt.DotLine))
            p.drawLine(int(frame.left()), int(point.y()),
                       int(frame.right()), int(point.y()))
            p.setPen(QPen(COL_DIM))
            p.drawText(0, int(point.y()) - 7, self._margin_left - 5, 14,
                       Qt.AlignRight | Qt.AlignVCenter, text)

        for value, text in x_ticks:
            point = self._map(frame, value, yr[0], xr, yr)
            p.setPen(QPen(COL_BORDER, 1, Qt.DotLine))
            p.drawLine(int(point.x()), int(frame.top()),
                       int(point.x()), int(frame.bottom()))
            p.setPen(QPen(COL_DIM))
            p.drawText(int(point.x()) - 30, frame.bottom() + 3, 60, 14,
                       Qt.AlignHCenter | Qt.AlignTop, text)

        # Both units go above the plot, on one line. They used to be drawn at
        # the ends of their own axes, where the x unit landed on top of the
        # last tick label.
        caption = " / ".join(t for t in (y_label, x_label) if t)
        if caption:
            p.setPen(QPen(COL_DIM))
            p.drawText(2, 2, max(60, frame.width()), 14,
                       Qt.AlignLeft | Qt.AlignTop, caption)

    def _draw_trace(self, p, frame, points, xr, yr, colour, width=2):
        if len(points) < 2:
            return
        path = QPainterPath()
        first = True
        for x, y in points:
            point = self._map(frame, x, y, xr, yr)
            if first:
                path.moveTo(point)
                first = False
            else:
                path.lineTo(point)
        p.setPen(QPen(colour, width))
        p.setBrush(Qt.NoBrush)
        p.drawPath(path)

    def _legend(self, p, frame, entries):
        p.setFont(self._small_font(p))
        x = frame.left() + 6
        y = frame.top() + 2
        for colour, text in entries:
            p.setPen(QPen(colour, 2))
            p.drawLine(x, y + 7, x + 14, y + 7)
            p.setPen(QPen(COL_TEXT))
            width = p.fontMetrics().horizontalAdvance(text)
            p.drawText(x + 18, y, width + 8, 14,
                       Qt.AlignLeft | Qt.AlignVCenter, text)
            x += 18 + width + 16


class ThrottleCurveGraph(Plot):
    """Output over time for a slammed stick, and for a full reversal.

    Time on the x axis rather than stick position, because the ramps are rate
    limits: the stick is already at the endpoint and the question is what the
    ESC receives on the way there. A stick-position chart would be a straight
    line and would say nothing.
    """

    def __init__(self, parent=None):
        super().__init__(parent)
        self.settings = ThrottleSettings()
        self.speed_modes: list[SpeedMode] = []
        self.show_reversal = True

    def set_settings(self, settings: ThrottleSettings,
                     speed_modes: list[SpeedMode] | None = None) -> None:
        self.settings = settings
        self.speed_modes = speed_modes or []
        self.update()

    def paintEvent(self, event):  # noqa: N802
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        s = self.settings
        frame = self._frame()

        forward, fwd_ms = throttle_trace(s, forward=True)
        brake, brk_ms = throttle_trace(s, forward=False)
        reversal, rev_ms = (reversal_trace(s) if self.show_reversal else ([], 0.0))

        # The other speed modes, drawn faintly behind the selected one, so
        # what the switch actually changes is visible rather than having to
        # be imagined from three numbers.
        mode_traces = []
        for mode in self.speed_modes:
            if abs(mode.scale - 1.0) < 1e-6:
                continue
            ms = scaled_for_mode(s, mode.scale)
            pts, _ = throttle_trace(ms, forward=True)
            mode_traces.append((mode, pts))

        span_ms = max(fwd_ms, brk_ms, rev_ms, 1.0)
        # A little headroom so the flat hold at the end is visible as a hold
        # rather than ending exactly on the frame edge.
        xr = (0.0, span_ms * 1.08)

        top = s.neutral_us + s.span_us
        bottom = apply_brake_limit(s, s.neutral_us - s.span_us)
        pad = max(20.0, (top - bottom) * 0.08)
        yr = (bottom - pad, top + pad)

        y_ticks = [(bottom, "%d" % round(bottom)),
                   (s.neutral_us, "%d" % s.neutral_us),
                   (top, "%d" % round(top))]
        x_ticks = [(0.0, "0")]
        for frac in (0.25, 0.5, 0.75, 1.0):
            x_ticks.append((span_ms * frac, "%d" % round(span_ms * frac)))

        self._draw_axes(p, frame, xr, yr, x_ticks, y_ticks,
                        x_label=tr("viz.ms"), y_label=tr("viz.output_us"))

        # The free zone: travel handed to the ESC with no ramp at all. Drawn
        # as a band because it is the part of the throw the ramp never sees.
        for forward_side in (True, False):
            reach = free_zone_us(s, forward_side)
            if reach <= 0:
                continue
            edge = s.neutral_us + (reach if forward_side else -reach)
            a = self._map(frame, xr[0], s.neutral_us, xr, yr)
            b = self._map(frame, xr[1], edge, xr, yr)
            # Faint, with its edge picked out. At 100% -- which is how a ramp
            # is switched off without zeroing its time -- this band covers a
            # whole half of the chart, and a solid fill that size reads as an
            # area plot rather than as the annotation it is.
            p.setPen(Qt.NoPen)
            p.setBrush(QColor(107, 142, 35, 20))
            p.drawRect(int(a.x()), int(min(a.y(), b.y())),
                       int(b.x() - a.x()), int(abs(b.y() - a.y())))
            p.setPen(QPen(QColor(107, 142, 35, 110), 1, Qt.DotLine))
            p.drawLine(int(a.x()), int(b.y()), int(b.x()), int(b.y()))

        neutral = self._map(frame, xr[0], s.neutral_us, xr, yr)
        p.setPen(QPen(COL_DIM, 1, Qt.DashLine))
        p.drawLine(int(frame.left()), int(neutral.y()),
                   int(frame.right()), int(neutral.y()))

        if self.show_reversal:
            self._draw_trace(p, frame, reversal, xr, yr, COL_DIM, 1)
        for mode, pts in mode_traces:
            self._draw_trace(p, frame, pts, xr, yr, COL_GREEN, 1)
            if pts:
                end = self._map(frame, pts[-1][0], pts[-1][1], xr, yr)
                p.setPen(QPen(COL_GREEN))
                p.drawText(int(end.x()) - 40, int(end.y()) - 14, 44, 13,
                           Qt.AlignRight | Qt.AlignVCenter, mode.name)
        self._draw_trace(p, frame, forward, xr, yr, COL_AMBER, 2)
        self._draw_trace(p, frame, brake, xr, yr, COL_RED, 2)

        entries = [(COL_AMBER, tr("viz.power")), (COL_RED, tr("viz.brake"))]
        if self.show_reversal:
            entries.append((COL_DIM, tr("viz.reversal")))
        self._legend(p, frame, entries)

        if s.calibration:
            p.setPen(QPen(COL_RED))
            p.drawText(frame, Qt.AlignCenter, tr("viz.calibration"))
        p.end()


class SteeringTravelGraph(Plot):
    """Stick position in, servo pulse out, with the limits drawn on.

    The useful thing to see is not the line itself but where it stops: the
    limits exist to keep the rack off its mechanical stop, and the flat
    sections at each end are the part of the stick throw that does nothing.
    """

    def __init__(self, parent=None):
        super().__init__(parent)
        self.settings = SteeringSettings()

    def set_settings(self, settings: SteeringSettings) -> None:
        self.settings = settings
        self.update()

    def paintEvent(self, event):  # noqa: N802
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        s = self.settings
        frame = self._frame()

        lo = s.stick_centre_us - s.full_lock_us
        hi = s.stick_centre_us + s.full_lock_us
        xr = (lo, hi)
        pad = max(20.0, (s.limit_right_us - s.limit_left_us) * 0.12)
        yr = (min(s.limit_left_us, s.centre_us) - pad,
              max(s.limit_right_us, s.centre_us) + pad)

        self._draw_axes(
            p, frame, xr, yr,
            [(lo, "%d" % lo), (s.stick_centre_us, "%d" % s.stick_centre_us),
             (hi, "%d" % hi)],
            [(s.limit_left_us, "%d" % s.limit_left_us),
             (s.centre_us, "%d" % s.centre_us),
             (s.limit_right_us, "%d" % s.limit_right_us)],
            x_label=tr("viz.stick_us"), y_label=tr("viz.servo_us"))

        # The allowed band. Anything outside it is what the limits refuse.
        a = self._map(frame, xr[0], s.limit_right_us, xr, yr)
        b = self._map(frame, xr[1], s.limit_left_us, xr, yr)
        p.setPen(Qt.NoPen)
        p.setBrush(QColor(107, 142, 35, 30))
        p.drawRect(int(a.x()), int(a.y()), int(b.x() - a.x()), int(b.y() - a.y()))

        for value, colour in ((s.limit_left_us, COL_RED),
                              (s.limit_right_us, COL_RED),
                              (s.centre_us, COL_DIM)):
            point = self._map(frame, xr[0], value, xr, yr)
            p.setPen(QPen(colour, 1, Qt.DashLine))
            p.drawLine(int(frame.left()), int(point.y()),
                       int(frame.right()), int(point.y()))

        centre = self._map(frame, s.stick_centre_us, yr[0], xr, yr)
        p.setPen(QPen(COL_DIM, 1, Qt.DashLine))
        p.drawLine(int(centre.x()), int(frame.top()),
                   int(centre.x()), int(frame.bottom()))

        self._draw_trace(p, frame, steering_trace(s), xr, yr, COL_AMBER, 2)

        label = tr("viz.inverted") if s.inverted else tr("viz.normal")
        self._legend(p, frame, [(COL_AMBER, label),
                                (COL_RED, tr("viz.limits"))])
        p.end()


class TravelBar(QWidget):
    """A one-line travel diagram: centre, both limits, and the full-lock span.

    Sits above the graph because it answers a different question -- not "what
    shape" but "how much of the servo's travel is actually being used", which
    is the thing you check against the linkage before driving the car.
    """

    def __init__(self, parent=None):
        super().__init__(parent)
        self.settings = SteeringSettings()
        self.setMinimumHeight(40)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)

    def set_settings(self, settings: SteeringSettings) -> None:
        self.settings = settings
        self.update()

    def paintEvent(self, event):  # noqa: N802
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, False)
        s = self.settings
        font = p.font()
        font.setPointSizeF(max(7.0, font.pointSizeF() - 1.0))
        p.setFont(font)

        lo = s.stick_centre_us - s.full_lock_us
        hi = s.stick_centre_us + s.full_lock_us
        if hi <= lo:
            p.end()
            return

        track = self.rect().adjusted(8, 14, -8, -14)

        def x_of(us):
            return track.left() + int(track.width() * (us - lo) / float(hi - lo))

        p.setPen(QPen(COL_BORDER))
        p.setBrush(COL_BG)
        p.drawRect(track)

        left_x, right_x = x_of(s.limit_left_us), x_of(s.limit_right_us)
        p.setPen(Qt.NoPen)
        p.setBrush(COL_AMBER)
        p.drawRect(left_x, track.top() + 1, max(1, right_x - left_x),
                   track.height() - 1)

        centre_x = x_of(s.centre_us)
        p.setPen(QPen(COL_BG, 2))
        p.drawLine(centre_x, track.top(), centre_x, track.bottom())

        p.setPen(QPen(COL_TEXT))
        p.drawText(track.left(), 0, 90, 13, Qt.AlignLeft | Qt.AlignVCenter,
                   "%d" % s.limit_left_us)
        p.drawText(track.right() - 90, 0, 90, 13,
                   Qt.AlignRight | Qt.AlignVCenter, "%d" % s.limit_right_us)
        used = ((s.limit_right_us - s.limit_left_us)
                / float(2 * s.full_lock_us) * 100.0) if s.full_lock_us else 0.0
        p.setPen(QPen(COL_DIM))
        p.drawText(track.left(), track.bottom() + 1, track.width(), 13,
                   Qt.AlignHCenter | Qt.AlignVCenter,
                   tr("viz.travel_used", pct="%.0f" % used))
        p.end()
