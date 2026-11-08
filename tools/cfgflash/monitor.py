"""Live board monitor: the console side of CFG-FLASH.

The settings table says what the firmware was built with. This says what it
is doing -- link counters, every decoded channel, the orientation sensor, the
commanded outputs and the knife/trigger state -- read off the debug console
while the car is running.

Why it belongs in this window rather than a terminal: every number here has a
setting next to it. A channel sitting at the wrong value is a CH_* line, a
throttle that will not reach full is a ramp or a limit, a trigger stuck at
SAFESTART is an interlock. Reading the board and editing what it was built
from in one place is the whole point of the tool.

WHAT THIS CANNOT DO, and why. The firmware's settings are `constexpr` -- they
are folded into the binary at compile time, so there is no runtime parameter
store to write to and nothing here can change a setting on a running board.
That is a deliberate property of the firmware, not a gap in the tool: a limit
set to "off" costs nothing at runtime and a feature switched off mostly
vanishes from the build. Changing a setting means edit, build, flash, which is
what the rest of the window does. What the console does accept is the display
commands in console_protocol.COMMANDS, which change what the board prints,
not how it behaves.

Parsing lives in console_protocol.py, with no Qt, so it can be tested against
recorded output. This file is only widgets and a serial port.
"""

from __future__ import annotations

import time

from PySide6.QtCore import Qt, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QPainter, QPen
from PySide6.QtSerialPort import QSerialPort, QSerialPortInfo
from PySide6.QtWidgets import (QComboBox, QFrame, QGridLayout, QHBoxLayout,
                               QLabel, QLineEdit, QPushButton, QSizePolicy,
                               QScrollArea, QSplitter, QTextEdit, QVBoxLayout,
                               QWidget)

import console_protocol as proto
import link_quality as lq
from i18n import tr

# The palette from style.qss, repeated here because painted widgets cannot
# read QSS colours. Keep these in step with the header comment of that file.
COL_BG = QColor("#1A1C17")
COL_PANEL = QColor("#23261F")
COL_BORDER = QColor("#3A3F33")
COL_TEXT = QColor("#C8CCB8")
COL_AMBER = QColor("#D4A017")
COL_GREEN = QColor("#6B8E23")
COL_RED = QColor("#B22222")
COL_DIM = QColor("#6A6F5C")

# Servo pulse range the bars are drawn against. 988-2011us is the nominal
# travel of a channel; the firmware clamps decoded values to 900-2100 (see
# CHANNEL_MIN_US in CrsfSerial.cpp), so the scale is the wider band and a
# reading at an endpoint still lands inside the bar.
BAR_MIN_US = 900
BAR_MAX_US = 2100
BAR_CENTRE_US = 1500

# How often the gauges are repainted, regardless of how fast lines arrive. The
# board prints its monitor line twice a second by default and the sensor
# readout four times; redrawing on every line would be wasted work, and
# redrawing on a timer keeps the window responsive if the board floods it.
REPAINT_MS = 100

# A channel span wider than this, on a channel nobody is touching, is worth
# pointing at: it is roughly where a servo starts visibly hunting. Not a
# threshold the firmware uses -- purely how wide the jitter readout has to get
# before it turns amber.
JITTER_NOTICE_US = 4

# The long name behind each short tag, for the tooltip on a channel row.
TAG_DETAIL = {
    "THR": "tag.throttle",
    "STR": "tag.steering",
    "KNIFE": "tag.knife",
    "ARM": "tag.trigger_arm",
    "FIRE": "tag.trigger_fire",
}


def _scrolled(inner: QWidget) -> QScrollArea:
    """Wrap a column so it is never compressed below its contents.

    These panels have a natural height -- a heading, a grid of readings, six
    bars -- and when the window is too short for all of them something has to
    give. Left to a layout, Qt gave way by drawing the readings on top of
    their own heading. Scrolling keeps every panel at the size it needs and
    moves the overflow somewhere the user can reach.
    """
    area = QScrollArea()
    area.setWidget(inner)
    area.setWidgetResizable(True)
    area.setFrameShape(QScrollArea.NoFrame)
    area.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
    return area


def _label(text: str, obj: str = "") -> QLabel:
    lab = QLabel(text)
    if obj:
        lab.setObjectName(obj)
    return lab


def _panel(title_key: str = "") -> tuple[QFrame, QVBoxLayout]:
    """A bordered panel with an optional section heading, as used elsewhere."""
    frame = QFrame()
    frame.setObjectName("Panel")
    box = QVBoxLayout(frame)
    box.setContentsMargins(10, 8, 10, 8)
    box.setSpacing(6)
    if title_key:
        box.addWidget(_label(tr(title_key), "SectionLabel"))
    return frame, box


class FieldGrid(QWidget):
    """A grid of label/value pairs, the same shape as the board status panel.

    Values are set by key rather than by position, so a field that is not
    being reported can be blanked without the rest shifting.
    """

    def __init__(self, keys: list[tuple[str, str]], columns: int = 4, parent=None):
        super().__init__(parent)
        grid = QGridLayout(self)
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setHorizontalSpacing(14)
        grid.setVerticalSpacing(3)
        self._values: dict[str, QLabel] = {}
        self._labels: dict[str, QLabel] = {}
        for n, (key, label_key) in enumerate(keys):
            row, col = divmod(n, columns)
            name = _label(tr(label_key), "FieldLabel")
            value = _label("--", "FieldValue")
            value.setFont(QFont(value.font().family(), value.font().pointSize(),
                                QFont.DemiBold))
            grid.addWidget(name, row * 2, col)
            grid.addWidget(value, row * 2 + 1, col)
            self._values[key] = value
            self._labels[key] = (name, label_key)
        for col in range(columns):
            grid.setColumnStretch(col, 1)

    def set(self, key: str, text: str, colour: QColor | None = None) -> None:
        label = self._values.get(key)
        if label is None:
            return
        label.setText(text if text not in ("", None) else "--")
        if colour is None:
            label.setStyleSheet("")
        else:
            label.setStyleSheet("color: %s;" % colour.name())

    def retranslate(self) -> None:
        for key, (widget, label_key) in self._labels.items():
            widget.setText(tr(label_key))


VERDICT_STYLE = {
    lq.GOOD:      (COL_GREEN, "lq.verdict_good"),
    lq.DEGRADED:  (COL_AMBER, "lq.verdict_degraded"),
    lq.POOR:      (COL_RED, "lq.verdict_poor"),
    lq.NO_DECODE: (COL_RED, "lq.verdict_no_decode"),
    lq.NO_DATA:   (COL_RED, "lq.verdict_no_data"),
    lq.UNKNOWN:   (COL_DIM, "lq.verdict_unknown"),
}

SEVERITY_COLOUR = {
    lq.SEVERITY_BAD: COL_RED,
    lq.SEVERITY_WARN: COL_AMBER,
    lq.SEVERITY_INFO: COL_DIM,
}


class EfficiencyBar(QWidget):
    """How many arriving bytes ended up inside a frame that decoded.

    Drawn rather than printed because the useful reading is positional: full
    is a healthy link, and anything visibly short of it is bytes going
    missing between the transmitter and the parser.
    """

    def __init__(self, parent=None):
        super().__init__(parent)
        self.value: float | None = None
        self.colour = COL_DIM
        self.setMinimumHeight(16)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)

    def set_value(self, value: float | None, colour: QColor) -> None:
        if value == self.value and colour == self.colour:
            return
        self.value, self.colour = value, colour
        self.update()

    def paintEvent(self, event):  # noqa: N802
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, False)
        font = p.font()
        font.setPointSizeF(max(7.0, font.pointSizeF() - 0.5))
        p.setFont(font)
        label_w = 54
        track = self.rect().adjusted(0, 3, -label_w, -3)
        p.setPen(QPen(COL_BORDER))
        p.setBrush(COL_BG)
        p.drawRect(track)
        if self.value is not None:
            fill = track.adjusted(1, 1, 0, -1)
            fill.setWidth(max(1, int((track.width() - 2) * max(0.0, min(1.0, self.value)))))
            p.setPen(Qt.NoPen)
            p.setBrush(self.colour)
            p.drawRect(fill)
        p.setPen(QPen(COL_TEXT))
        text = "--" if self.value is None else "%.0f%%" % (100 * self.value)
        p.drawText(self.width() - label_w, 0, label_w, self.height(),
                   Qt.AlignRight | Qt.AlignVCenter, text)
        p.end()


class ChannelBar(QWidget):
    """One channel: number, optional function tag, bar, value in microseconds.

    The bar carries a centre tick at 1500us because that is neutral for the
    proportional channels, and what a switch channel is measured against. A
    reading outside the firmware's valid band is drawn red rather than simply
    pinned at the end of the scale: "this channel is not telling us anything"
    and "this channel is at its endpoint" need to look different, since the
    firmware treats them differently.
    """

    def __init__(self, number: int, parent=None):
        super().__init__(parent)
        self.number = number
        self.value: int | None = None
        self.tag = ""
        self.lo: int | None = None
        self.hi: int | None = None
        self.setMinimumHeight(18)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)

    def set_value(self, value: int | None, tag: str = "",
                  lo: int | None = None, hi: int | None = None) -> None:
        if (value, tag, lo, hi) == (self.value, self.tag, self.lo, self.hi):
            return
        self.value = value
        self.tag = tag
        self.lo = lo
        self.hi = hi
        detail = TAG_DETAIL.get(tag)
        self.setToolTip(tr(detail) if detail else tr("tag.unassigned"))
        self.update()

    def span(self) -> int | None:
        if self.lo is None or self.hi is None:
            return None
        return self.hi - self.lo

    def paintEvent(self, event):  # noqa: N802  (Qt naming)
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, False)
        h = self.height()
        w = self.width()

        name_w = 34
        tag_w = 46
        value_w = 52
        span_w = 44

        font = p.font()
        font.setPointSizeF(max(7.0, font.pointSizeF() - 0.5))
        p.setFont(font)

        p.setPen(QPen(COL_TEXT))
        p.drawText(0, 0, name_w, h, Qt.AlignLeft | Qt.AlignVCenter,
                   "C%d" % self.number)

        if self.tag:
            p.setPen(QPen(COL_AMBER))
            p.drawText(name_w, 0, tag_w, h, Qt.AlignLeft | Qt.AlignVCenter, self.tag)

        bar_x = name_w + tag_w
        track = self.rect().adjusted(bar_x, 4, -(value_w + span_w + 6), -4)
        p.setPen(QPen(COL_BORDER))
        p.setBrush(COL_BG)
        p.drawRect(track)

        def x_of(us):
            clamped = min(max(us, BAR_MIN_US), BAR_MAX_US)
            return track.left() + int(
                track.width() * (clamped - BAR_MIN_US) / (BAR_MAX_US - BAR_MIN_US))

        # The band the channel has actually covered. Drawn under the fill so
        # a channel that is wandering shows a band wider than its bar -- that
        # width IS the noise, and seeing it is the point.
        if self.lo is not None and self.hi is not None and self.hi > self.lo:
            left, right = x_of(self.lo), x_of(self.hi)
            p.setPen(Qt.NoPen)
            p.setBrush(QColor(212, 160, 23, 60))
            p.drawRect(left, track.top() + 1, max(1, right - left),
                       track.height() - 1)

        valid = proto.channel_is_valid(self.value)
        if self.value is not None:
            span = BAR_MAX_US - BAR_MIN_US
            clamped = min(max(self.value, BAR_MIN_US), BAR_MAX_US)
            frac = (clamped - BAR_MIN_US) / span
            fill = track.adjusted(1, 1, 0, -1)
            fill.setWidth(max(1, int((track.width() - 2) * frac)))
            p.setPen(Qt.NoPen)
            p.setBrush(COL_AMBER if valid else COL_RED)
            p.drawRect(fill)

        # Centre tick, drawn over the fill so neutral stays readable.
        centre = track.left() + int(
            track.width() * (BAR_CENTRE_US - BAR_MIN_US) / (BAR_MAX_US - BAR_MIN_US))
        p.setPen(QPen(COL_BORDER))
        p.drawLine(centre, track.top(), centre, track.bottom())

        # Absent and out-of-band are different things: "--" means the board
        # has not reported this channel, which is not a fault.
        if self.value is None:
            p.setPen(QPen(COL_DIM))
        else:
            p.setPen(QPen(COL_TEXT if valid else COL_RED))
        text = "--" if self.value is None else str(self.value)
        p.drawText(w - value_w - span_w, 0, value_w, h,
                   Qt.AlignRight | Qt.AlignVCenter, text)

        span = self.span()
        if span is None:
            p.setPen(QPen(COL_DIM))
            span_text = "--"
        else:
            p.setPen(QPen(COL_AMBER if span > JITTER_NOTICE_US else COL_DIM))
            span_text = "\u00b1%d" % span
        p.drawText(w - span_w, 0, span_w, h,
                   Qt.AlignRight | Qt.AlignVCenter, span_text)
        p.end()


class BipolarBar(QWidget):
    """A signed reading drawn out from the centre -- accelerometer or gyro.

    Bipolar because the sign is the information: which way the car is leaning,
    which way it is turning. A 0..full bar would throw that away.
    """

    def __init__(self, axis: str, span: float, unit: str = "", parent=None):
        super().__init__(parent)
        self.axis = axis
        self.span = span
        self.unit = unit
        self.value: float | None = None
        self.setMinimumHeight(18)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)

    def set_value(self, value: float | None) -> None:
        if value == self.value:
            return
        self.value = value
        self.update()

    def paintEvent(self, event):  # noqa: N802
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, False)
        h, w = self.height(), self.width()
        axis_w = 18
        value_w = 62
        font = p.font()
        font.setPointSizeF(max(7.0, font.pointSizeF() - 0.5))
        p.setFont(font)

        p.setPen(QPen(COL_TEXT))
        p.drawText(0, 0, axis_w, h, Qt.AlignLeft | Qt.AlignVCenter, self.axis)

        track = self.rect().adjusted(axis_w, 4, -(value_w + 4), -4)
        p.setPen(QPen(COL_BORDER))
        p.setBrush(COL_BG)
        p.drawRect(track)

        centre = track.left() + track.width() // 2
        if self.value is not None and self.span > 0:
            frac = max(-1.0, min(1.0, self.value / self.span))
            extent = int((track.width() // 2 - 1) * abs(frac))
            p.setPen(Qt.NoPen)
            p.setBrush(COL_AMBER)
            if frac >= 0:
                p.drawRect(centre, track.top() + 1, max(1, extent), track.height() - 1)
            else:
                p.drawRect(centre - max(1, extent), track.top() + 1,
                           max(1, extent), track.height() - 1)

        p.setPen(QPen(COL_BORDER))
        p.drawLine(centre, track.top(), centre, track.bottom())

        p.setPen(QPen(COL_TEXT))
        text = "--" if self.value is None else ("%+.2f %s" % (self.value, self.unit)).strip()
        p.drawText(w - value_w, 0, value_w, h,
                   Qt.AlignRight | Qt.AlignVCenter, text)
        p.end()


class MonitorPanel(QWidget):
    """The whole live view: port control, gauges and a console."""

    log_message = Signal(str, str)      # text, kind -- forwarded to the app log

    def __init__(self, baud: int = 115200, parent=None):
        super().__init__(parent)
        self.parser = proto.ConsoleParser()
        self.rates = lq.RateWindow()
        self.assessment = lq.LinkAssessment()
        # Channel assignments read from config.h, used until the board itself
        # reports them. See BoardState.mapped_channels().
        self.assignments: dict[int, str] = {}
        self.port: QSerialPort | None = None
        self._default_baud = baud
        self._dirty = True
        self._last_line_at: float | None = None

        self._build_ui()

        self._repaint = QTimer(self)
        self._repaint.setInterval(REPAINT_MS)
        self._repaint.timeout.connect(self._refresh)
        self._repaint.start()

        self.refresh_ports()
        self._refresh()

    # ---- construction ----------------------------------------------------

    def _build_ui(self) -> None:
        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(6)

        outer.addWidget(self._build_port_bar())

        # A splitter rather than a fixed 3:2 layout. With plain stretch
        # factors the right column was squeezed below the height its panels
        # need, and Qt answered by drawing the orientation readout over its
        # own heading and collapsing the console to a single line.
        split = QSplitter(Qt.Horizontal)
        split.setChildrenCollapsible(False)
        split.addWidget(_scrolled(self._build_left_column()))
        split.addWidget(_scrolled(self._build_right_column()))
        split.setStretchFactor(0, 3)
        split.setStretchFactor(1, 2)
        split.setSizes([620, 420])
        outer.addWidget(split, 1)

    def _build_port_bar(self) -> QWidget:
        frame, box = _panel()
        row = QHBoxLayout()
        row.setContentsMargins(0, 0, 0, 0)
        row.setSpacing(8)

        self.port_label = _label(tr("mon.port"), "FieldLabel")
        self.port_combo = QComboBox()
        self.port_combo.setMinimumWidth(170)
        self.baud_label = _label(tr("mon.baud"), "FieldLabel")
        self.baud_combo = QComboBox()
        for rate in (9600, 19200, 38400, 57600, 115200, 230400, 420000):
            self.baud_combo.addItem(str(rate), rate)
        self.baud_combo.setCurrentIndex(
            max(0, self.baud_combo.findData(self._default_baud)))

        self.rescan_button = QPushButton(tr("mon.rescan"))
        self.rescan_button.clicked.connect(self.refresh_ports)
        self.connect_button = QPushButton(tr("mon.connect"))
        self.connect_button.setObjectName("PrimaryButton")
        self.connect_button.clicked.connect(self.toggle_connection)

        self.state_label = _label(tr("mon.disconnected"), "StateNoProbe")

        row.addWidget(self.port_label)
        row.addWidget(self.port_combo)
        row.addWidget(self.baud_label)
        row.addWidget(self.baud_combo)
        row.addWidget(self.rescan_button)
        row.addWidget(self.connect_button)
        row.addStretch(1)
        row.addWidget(self.state_label)
        box.addLayout(row)
        return frame

    def _build_left_column(self) -> QWidget:
        holder = QWidget()
        col = QVBoxLayout(holder)
        col.setContentsMargins(0, 0, 0, 0)
        col.setSpacing(6)

        quality_frame, quality_box = _panel("mon.quality")
        self.verdict_label = _label("", "Title")
        self.verdict_label.setWordWrap(True)
        quality_box.addWidget(self.verdict_label)
        self.efficiency_label = _label(tr("mon.decoded"), "FieldLabel")
        quality_box.addWidget(self.efficiency_label)
        self.efficiency_bar = EfficiencyBar()
        quality_box.addWidget(self.efficiency_bar)
        self.findings_label = _label("", "Subtitle")
        self.findings_label.setWordWrap(True)
        self.findings_label.setTextFormat(Qt.RichText)
        quality_box.addWidget(self.findings_label)
        col.addWidget(quality_frame)

        link_frame, link_box = _panel("mon.link")
        self.link_fields = FieldGrid([
            ("proto", "mon.protocol"), ("state", "mon.link_state"),
            ("rate", "mon.byte_rate"), ("lq", "mon.lq"),
            ("bytes", "mon.bytes"), ("frames", "mon.frames"),
            ("crc", "mon.crc_errors"), ("short", "mon.short_frames"),
            ("chan", "mon.channel_frames"), ("rssi", "mon.rssi"),
            ("glitch", "mon.glitch_frames"),
        ], columns=5)
        link_box.addWidget(self.link_fields)
        col.addWidget(link_frame)

        board_frame, board_box = _panel("mon.board")
        self.board_fields = FieldGrid([
            ("build", "mon.build"), ("proto", "mon.built_proto"),
            ("baud", "mon.built_baud"), ("telem", "mon.telemetry"),
            ("aux", "mon.aux_servo"), ("imu", "mon.imu"),
            ("cfg", "mon.cfg_pads"),
        ], columns=4)
        board_box.addWidget(self.board_fields)
        col.addWidget(board_frame)

        chan_frame, chan_box = _panel("mon.channels")

        legend = QHBoxLayout()
        legend.setContentsMargins(0, 0, 0, 0)
        legend.setSpacing(8)
        self.jitter_label = _label(tr("mon.jitter_hint"), "Subtitle")
        self.jitter_label.setWordWrap(True)
        self.jitter_label.setMinimumWidth(180)
        self.reset_stats_button = QPushButton(tr("mon.reset_stats"))
        self.reset_stats_button.clicked.connect(self.reset_channel_stats)
        legend.addWidget(self.jitter_label, 1)
        legend.addWidget(self.reset_stats_button)
        chan_box.addLayout(legend)

        grid = QGridLayout()
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setHorizontalSpacing(14)
        grid.setVerticalSpacing(1)
        self.channel_bars: list[ChannelBar] = []
        for n in range(proto.NUM_CHANNELS):
            bar = ChannelBar(n + 1)
            self.channel_bars.append(bar)
            grid.addWidget(bar, n % 8, n // 8)
        grid.setColumnStretch(0, 1)
        grid.setColumnStretch(1, 1)
        chan_box.addLayout(grid)
        col.addWidget(chan_frame, 1)
        return holder

    def _build_right_column(self) -> QWidget:
        holder = QWidget()
        col = QVBoxLayout(holder)
        col.setContentsMargins(0, 0, 0, 0)
        col.setSpacing(6)

        out_frame, out_box = _panel("mon.outputs")
        self.output_fields = FieldGrid([
            ("thr_tgt", "mon.thr_target"), ("thr_out", "mon.thr_output"),
            ("str_out", "mon.str_output"), ("knife", "mon.knife"),
            ("trig", "mon.trigger"), ("flip", "mon.flip"),
        ], columns=3)
        out_box.addWidget(self.output_fields)
        col.addWidget(out_frame)

        imu_frame, imu_box = _panel("mon.sensor")
        self.attitude_fields = FieldGrid([
            ("pitch", "mon.pitch"), ("roll", "mon.roll"),
            ("tilt", "mon.tilt"), ("peak", "mon.peak_g"),
        ], columns=4)
        imu_box.addWidget(self.attitude_fields)

        imu_box.addWidget(_label(tr("mon.accel"), "FieldLabel"))
        self.accel_bars = [BipolarBar(a, 4.0, tr("unit.g")) for a in ("X", "Y", "Z")]
        for bar in self.accel_bars:
            imu_box.addWidget(bar)

        imu_box.addWidget(_label(tr("mon.gyro"), "FieldLabel"))
        self.gyro_bars = [BipolarBar(a, 250.0, "") for a in ("X", "Y", "Z")]
        for bar in self.gyro_bars:
            imu_box.addWidget(bar)
        stack_min = imu_frame.sizeHint().height()
        imu_frame.setMinimumHeight(stack_min)
        col.addWidget(imu_frame)

        cli_frame, cli_box = _panel("mon.console")
        self.console = QTextEdit()
        self.console.setObjectName("LogConsole")
        self.console.setReadOnly(True)
        self.console.setLineWrapMode(QTextEdit.NoWrap)
        # Without a minimum the console was the panel that gave way, ending
        # up one line tall -- useless for the thing it exists to show.
        self.console.setMinimumHeight(90)
        cli_box.addWidget(self.console, 1)

        buttons = QHBoxLayout()
        buttons.setContentsMargins(0, 0, 0, 0)
        buttons.setSpacing(4)
        self.command_buttons: list[tuple[QPushButton, str]] = []
        for command, key in proto.COMMANDS:
            button = QPushButton(command.upper())
            button.setToolTip(tr(key))
            button.clicked.connect(lambda _=False, c=command: self.send(c))
            buttons.addWidget(button)
            self.command_buttons.append((button, key))
        buttons.addStretch(1)
        cli_box.addLayout(buttons)

        entry = QHBoxLayout()
        entry.setContentsMargins(0, 0, 0, 0)
        entry.setSpacing(4)
        self.command_entry = QLineEdit()
        self.command_entry.setPlaceholderText(tr("mon.command_hint"))
        self.command_entry.returnPressed.connect(self._send_typed)
        self.send_button = QPushButton(tr("mon.send"))
        self.send_button.clicked.connect(self._send_typed)
        entry.addWidget(self.command_entry, 1)
        entry.addWidget(self.send_button)
        cli_box.addLayout(entry)

        col.addWidget(cli_frame, 1)
        return holder

    # ---- serial ----------------------------------------------------------

    def set_assignments(self, assignments: dict[int, str]) -> None:
        """Channel labels from config.h, for before the board reports its own."""
        self.assignments = dict(assignments)
        self._dirty = True

    def reset_channel_stats(self) -> None:
        self.parser.reset_channel_stats()
        self.rates.reset()
        self._dirty = True
        self._refresh()

    def refresh_ports(self) -> None:
        """Re-enumerate serial ports, keeping the current selection if it survives."""
        current = self.port_combo.currentData()
        self.port_combo.clear()
        for info in QSerialPortInfo.availablePorts():
            description = info.description() or info.portName()
            self.port_combo.addItem("%s  %s" % (info.portName(), description),
                                    info.portName())
        if self.port_combo.count() == 0:
            self.port_combo.addItem(tr("mon.no_ports"), None)
        if current:
            index = self.port_combo.findData(current)
            if index >= 0:
                self.port_combo.setCurrentIndex(index)

    def set_default_baud(self, baud: int) -> None:
        """Preselect a baud rate, unless a port is already open at another.

        Called once config.h has been parsed, because CONSOLE_BAUD is a
        setting and the window is built before the file is read.
        """
        if self.is_connected():
            return
        self._default_baud = baud
        index = self.baud_combo.findData(baud)
        if index < 0:
            self.baud_combo.addItem(str(baud), baud)
            index = self.baud_combo.findData(baud)
        self.baud_combo.setCurrentIndex(index)

    def is_connected(self) -> bool:
        return self.port is not None and self.port.isOpen()

    def toggle_connection(self) -> None:
        if self.is_connected():
            self.disconnect_port()
        else:
            self.connect_port()

    def connect_port(self) -> None:
        name = self.port_combo.currentData()
        if not name:
            self.log_message.emit(tr("mon.no_ports"), "warn")
            return
        port = QSerialPort(self)
        port.setPortName(name)
        port.setBaudRate(int(self.baud_combo.currentData()))
        port.setDataBits(QSerialPort.Data8)
        port.setParity(QSerialPort.NoParity)
        port.setStopBits(QSerialPort.OneStop)
        # No handshaking: the console is three wires, and asserting flow
        # control on a board that does not implement it stalls the port.
        port.setFlowControl(QSerialPort.NoFlowControl)
        if not port.open(QSerialPort.ReadWrite):
            self.log_message.emit(
                tr("mon.open_failed", port=name, error=port.errorString()), "error")
            port.deleteLater()
            return
        port.readyRead.connect(self._on_ready_read)
        port.errorOccurred.connect(self._on_port_error)
        self.port = port
        self.connect_button.setText(tr("mon.disconnect"))
        # The counters have been climbing since the board booted; judging the
        # link on them would describe a session this one did not see.
        self.rates.reset()
        self.log_message.emit(tr("mon.opened", port=name), "ok")
        self._dirty = True

    def disconnect_port(self) -> None:
        if self.port is not None:
            name = self.port.portName()
            try:
                self.port.readyRead.disconnect(self._on_ready_read)
                self.port.errorOccurred.disconnect(self._on_port_error)
            except (RuntimeError, TypeError):
                pass
            if self.port.isOpen():
                self.port.close()
            self.port.deleteLater()
            self.port = None
            self.log_message.emit(tr("mon.closed", port=name), "")
        self.connect_button.setText(tr("mon.connect"))
        self._last_line_at = None
        self._dirty = True

    def send(self, command: str) -> None:
        """Write one console command, newline terminated.

        The firmware reads commands from the console UART and from USB, so a
        board whose console RX line is not wired will show the reply to
        nothing -- which is worth saying plainly rather than letting a dead
        button look like a dead board.
        """
        if not self.is_connected():
            self.log_message.emit(tr("mon.not_connected"), "warn")
            return
        self.port.write((command + "\r\n").encode("ascii", "ignore"))
        self._append_console("> " + command, COL_AMBER)

    def _send_typed(self) -> None:
        text = self.command_entry.text().strip()
        if text:
            self.send(text)
            self.command_entry.clear()

    def _on_ready_read(self) -> None:
        if self.port is None:
            return
        data = bytes(self.port.readAll())
        if not data:
            return
        text = data.decode("utf-8", "replace")
        now = time.monotonic()
        for kind in self.parser.feed_chunk(text, now):
            if kind in (proto.KIND_LOG, proto.KIND_BOOT):
                self._append_console(self.parser.log[-1], COL_TEXT)
            elif kind == proto.KIND_MONITOR:
                link = self.parser.state.link
                self.rates.add(now, {
                    "B": link.bytes_received, "F": link.good_frames,
                    "GLITCH": link.glitch_frames, "SHORT": link.short_frames,
                    "CRCERR": link.crc_errors})
        self._last_line_at = now
        self._dirty = True

    def _on_port_error(self, error) -> None:
        if error == QSerialPort.NoError:
            return
        # A device unplugged mid-session surfaces as ResourceError; there is
        # nothing to recover, so close rather than leave a dead handle open.
        name = self.port.portName() if self.port else "?"
        message = self.port.errorString() if self.port else str(error)
        self.log_message.emit(tr("mon.port_error", port=name, error=message), "error")
        if error in (QSerialPort.ResourceError, QSerialPort.DeviceNotFoundError,
                     QSerialPort.PermissionError):
            self.disconnect_port()

    # ---- rendering -------------------------------------------------------

    def _append_console(self, text: str, colour: QColor) -> None:
        self.console.setTextColor(colour)
        self.console.append(text)
        bar = self.console.verticalScrollBar()
        bar.setValue(bar.maximum())

    def _refresh(self) -> None:
        if not self._dirty:
            return
        self._dirty = False
        state = self.parser.state
        self.assessment = lq.assess(
            self.rates, state.link.protocol, state.link.up,
            state.link.rf_down, state.link.lq)
        self._refresh_quality()
        self._refresh_state_label()
        self._refresh_link(state)
        self._refresh_board(state)
        self._refresh_channels(state)
        self._refresh_outputs(state)
        self._refresh_sensors(state)

    def _refresh_state_label(self) -> None:
        if not self.is_connected():
            self.state_label.setText(tr("mon.disconnected"))
            self.state_label.setObjectName("StateNoProbe")
        elif self._last_line_at is None:
            self.state_label.setText(tr("mon.waiting"))
            self.state_label.setObjectName("StateBusy")
        elif time.monotonic() - self._last_line_at > 3.0:
            # Open, but the board has gone quiet. Distinct from disconnected:
            # the cable is fine and the firmware has stopped printing, which
            # is what a console with the monitor switched off looks like.
            self.state_label.setText(tr("mon.silent"))
            self.state_label.setObjectName("StateNoTarget")
        else:
            self.state_label.setText(tr("mon.streaming"))
            self.state_label.setObjectName("StateConnected")
        self.state_label.style().unpolish(self.state_label)
        self.state_label.style().polish(self.state_label)

    def _refresh_quality(self) -> None:
        a = self.assessment
        colour, key = VERDICT_STYLE.get(a.verdict, VERDICT_STYLE[lq.UNKNOWN])
        self.verdict_label.setText(tr(key))
        self.verdict_label.setStyleSheet("color: %s;" % colour.name())
        self.efficiency_bar.set_value(a.efficiency, colour)

        parts = []
        for finding in a.findings:
            text = tr(finding.key, **finding.values) if finding.values \
                else tr(finding.key)
            shade = SEVERITY_COLOUR.get(finding.severity, COL_DIM)
            parts.append('<span style="color:%s">%s</span>'
                         % (shade.name(), text))
        self.findings_label.setText("<br>".join(parts))

    def _refresh_link(self, state: proto.BoardState) -> None:
        link = state.link
        f = self.link_fields
        f.set("proto", link.protocol)
        if not link.protocol:
            f.set("state", "")
        elif link.rf_down:
            f.set("state", tr("mon.rf_down"), COL_RED)
        elif link.up:
            f.set("state", tr("mon.up"), COL_GREEN)
        else:
            f.set("state", tr("mon.down"), COL_RED)
        f.set("rate", "--" if link.byte_rate is None
              else "%d B/s" % round(link.byte_rate))
        f.set("lq", "--" if link.lq is None else str(link.lq))
        f.set("bytes", "--" if link.bytes_received is None
              else "%d" % link.bytes_received)
        f.set("frames", "--" if link.good_frames is None else str(link.good_frames))
        f.set("crc", "--" if link.crc_errors is None else str(link.crc_errors),
              COL_RED if (link.crc_errors or 0) > 0 else None)
        f.set("short", "--" if link.short_frames is None else str(link.short_frames),
              COL_AMBER if (link.short_frames or 0) > 0 else None)
        f.set("chan", "--" if link.channel_frames is None
              else str(link.channel_frames))
        f.set("rssi", "--" if link.rssi_dbm is None else "%d dBm" % link.rssi_dbm)
        f.set("glitch", "--" if link.glitch_frames is None
              else str(link.glitch_frames),
              COL_AMBER if (link.glitch_frames or 0) > 0 else None)

    def _refresh_board(self, state: proto.BoardState) -> None:
        info = state.info
        f = self.board_fields
        f.set("build", info.build)
        f.set("proto", info.proto)
        f.set("baud", info.baud)
        f.set("telem", info.telem)
        f.set("aux", info.aux)
        f.set("imu", info.imu)
        f.set("cfg", info.cfg)

    def _refresh_channels(self, state: proto.BoardState) -> None:
        mapped = state.mapped_channels(self.assignments)
        stats = state.stats
        for n, bar in enumerate(self.channel_bars):
            bar.set_value(state.channels[n], mapped.get(n + 1, ""),
                          stats.lo[n], stats.hi[n])

    def _refresh_outputs(self, state: proto.BoardState) -> None:
        out = state.outputs
        f = self.output_fields
        f.set("thr_tgt", "--" if out.thr_target is None else "%d us" % out.thr_target)
        f.set("thr_out", "--" if out.thr_output is None else "%d us" % out.thr_output)
        f.set("str_out", "--" if out.str_output is None else "%d us" % out.str_output)

        knife = out.knife_state
        if knife and out.knife_channel:
            knife = "%s  c%d=%d" % (knife, out.knife_channel, out.knife_us or 0)
        f.set("knife", knife, COL_RED if out.knife_state == "CUT" else None)

        trigger = out.trigger_state
        # LOCKOUT and FIRING are the two worth seeing from across the bench:
        # one means the output is dead for the session, the other that it is
        # live right now. Everything between is ordinary progress.
        colour = None
        if trigger in ("FIRING", "LOCKOUT"):
            colour = COL_RED
        elif trigger == "ARMED":
            colour = COL_AMBER
        f.set("trig", trigger, colour)

        flipped = state.imu.flipped
        f.set("flip", "--" if flipped is None else (tr("mon.yes") if flipped
                                                    else tr("mon.no")),
              COL_RED if flipped else None)

    def _refresh_sensors(self, state: proto.BoardState) -> None:
        imu = state.imu
        f = self.attitude_fields
        if imu.angles_valid:
            f.set("pitch", "%.1f" % imu.pitch_deg if imu.pitch_deg is not None else "--")
            f.set("roll", "%.1f" % imu.roll_deg if imu.roll_deg is not None else "--")
            f.set("tilt", "%.1f" % imu.tilt_deg if imu.tilt_deg is not None else "--")
        else:
            # NOIMU: say so rather than drawing the last known angle as if it
            # were current, or a zero as if the car were level.
            for key in ("pitch", "roll", "tilt"):
                f.set(key, tr("mon.noimu"), COL_RED)
        f.set("peak", "--" if imu.peak_g is None else "%.2f" % imu.peak_g)

        for n, bar in enumerate(self.accel_bars):
            bar.set_value(imu.accel_g[n] if imu.accel_g else None)
        for n, bar in enumerate(self.gyro_bars):
            bar.set_value(imu.gyro_dps[n] if imu.gyro_dps else None)

    # ---- housekeeping ----------------------------------------------------

    def retranslate(self) -> None:
        self.port_label.setText(tr("mon.port"))
        self.baud_label.setText(tr("mon.baud"))
        self.rescan_button.setText(tr("mon.rescan"))
        self.efficiency_label.setText(tr("mon.decoded"))
        self.reset_stats_button.setText(tr("mon.reset_stats"))
        self.jitter_label.setText(tr("mon.jitter_hint"))
        self.send_button.setText(tr("mon.send"))
        self.command_entry.setPlaceholderText(tr("mon.command_hint"))
        self.connect_button.setText(
            tr("mon.disconnect") if self.is_connected() else tr("mon.connect"))
        for widget in (self.link_fields, self.board_fields,
                       self.output_fields, self.attitude_fields):
            widget.retranslate()
        for button, key in self.command_buttons:
            button.setToolTip(tr(key))
        self._dirty = True
        self._refresh()

    def shutdown(self) -> None:
        self._repaint.stop()
        self.disconnect_port()
