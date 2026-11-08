#!/usr/bin/env python3
"""CFG-FLASH -- edit config.h, build the firmware, flash it over ST-LINK.

Entry point and GUI. Start it with:

    python cfgflash.py            (or double-click CFG-FLASH.bat on Windows)

On a machine that has never run CFG-FLASH this first builds a private
virtualenv and installs its dependencies; see bootstrap.py.

Flags:
    --simulate        start in SIMULATE mode (replays recorded CLI output)
    --lang uk|en      start in a given language
    --no-bootstrap    never create a venv; fail if dependencies are missing
    --yes             answer the bootstrap prompt automatically
"""

from __future__ import annotations

import os
import sys
import time
from pathlib import Path

APP_DIR = Path(__file__).resolve().parent
if str(APP_DIR) not in sys.path:
    sys.path.insert(0, str(APP_DIR))

# Dependencies have to exist before PySide6 is imported, so the bootstrap runs
# first and, if it had to build a venv, re-executes this file under it.
import bootstrap  # noqa: E402

_ARGV = sys.argv[1:]
if "--no-bootstrap" not in _ARGV:
    bootstrap.ensure_ready(
        [a for a in _ARGV if a != "--yes"], assume_yes="--yes" in _ARGV
    )

try:
    from PySide6.QtCore import (  # noqa: E402
        QEvent, QMutex, QMutexLocker, QProcess, Qt, QThread, Signal,
    )
    from PySide6.QtGui import QFont, QFontDatabase, QRegularExpressionValidator  # noqa: E402
    from PySide6.QtCore import QRegularExpression  # noqa: E402
    from PySide6.QtWidgets import (  # noqa: E402
        QAbstractItemView, QApplication, QCheckBox, QComboBox, QDialog,
        QDialogButtonBox, QDoubleSpinBox, QFileDialog, QFrame, QGridLayout,
        QHBoxLayout, QHeaderView, QInputDialog, QLabel, QLineEdit, QListWidget,
        QListWidgetItem, QMessageBox, QPlainTextEdit, QProgressBar,
        QPushButton, QSpinBox, QSplitter, QTableWidget, QTableWidgetItem,
        QVBoxLayout, QWidget,
    )
except ImportError as exc:  # pragma: no cover - only hit without PySide6
    sys.stderr.write(
        "\n  CFG-FLASH could not import PySide6 (%s).\n"
        "  Run without --no-bootstrap to install it automatically,\n"
        "  or: pip install -r %s\n\n" % (exc, APP_DIR / "requirements.txt")
    )
    raise SystemExit(1)

import builder  # noqa: E402
import config_parser as cp  # noqa: E402
import programmer as prog  # noqa: E402
import settings as cfg  # noqa: E402
from i18n import LANGUAGES, tr, translator  # noqa: E402

INT32_MIN, INT32_MAX = -2147483648, 2147483647


# ==========================================================================
# Detection thread
# ==========================================================================


class PollWorker(QThread):
    """Runs board detection off the UI thread.

    Detection shells out to STM32_Programmer_CLI, which takes a noticeable
    fraction of a second and would visibly stall the window if it ran inline.
    Polling is paused rather than stopped while building or flashing, because
    the CLI cannot talk to a probe that another invocation already holds.
    """

    status_ready = Signal(object)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._mutex = QMutex()
        self._stop = False
        self._paused = False
        self._interval = 2.0
        self._serial = ""
        self._mcu = ""
        self._programmer = prog.Programmer()

    # ---- configuration from the GUI thread ----

    def configure(self, exe: str = None, simulate: bool = None,
                  serial: str = None, mcu: str = None, interval: float = None):
        with QMutexLocker(self._mutex):
            if exe is not None:
                self._programmer.exe = exe
            if simulate is not None:
                self._programmer.simulate = simulate
            if serial is not None:
                self._serial = serial
            if mcu is not None:
                self._mcu = mcu
            if interval is not None:
                self._interval = max(0.5, float(interval))

    def pause(self):
        with QMutexLocker(self._mutex):
            self._paused = True

    def resume(self):
        with QMutexLocker(self._mutex):
            self._paused = False

    def stop(self):
        with QMutexLocker(self._mutex):
            self._stop = True

    def _snapshot(self):
        with QMutexLocker(self._mutex):
            return (self._stop, self._paused, self._interval,
                    self._serial, self._mcu, self._programmer.exe,
                    self._programmer.simulate)

    def run(self):
        while True:
            stop, paused, interval, serial, mcu, exe, simulate = self._snapshot()
            if stop:
                return

            if not paused and (exe or simulate):
                worker = prog.Programmer(exe=exe, simulate=simulate)
                try:
                    status = worker.poll(preferred_serial=serial, project_mcu=mcu)
                except prog.ProgrammerNotFound as exc:
                    status = prog.Status(state=prog.STATE_ERROR, message=str(exc))
                except Exception as exc:                     # never kill the thread
                    status = prog.Status(state=prog.STATE_ERROR, message=str(exc))
                self.status_ready.emit(status)
            elif not paused:
                self.status_ready.emit(
                    prog.Status(state=prog.STATE_NO_PROBE,
                                message=tr("err.cli_missing"))
                )

            # Sleep in slices so stop() and pause() take effect promptly.
            slept = 0.0
            while slept < interval:
                if self._snapshot()[0]:
                    return
                self.msleep(100)
                slept += 0.1


# ==========================================================================
# Editor widgets
# ==========================================================================


class ChannelEditor(QWidget):
    """Combobox of CH1..CH16 plus a reverse tick.

    config.h documents a leading minus on a channel assignment as reversing
    that channel, so the two halves of the value get one control each rather
    than the user typing "-CH4" into a text box.
    """

    changed = Signal()

    def __init__(self, options: list[str], parent=None):
        super().__init__(parent)
        layout = QHBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(4)
        self.combo = QComboBox()
        self.combo.addItems(options)
        self.reverse = QCheckBox("REV")
        self.reverse.setToolTip("Reverse this channel (leading minus)")
        layout.addWidget(self.combo, 1)
        layout.addWidget(self.reverse, 0)
        self.combo.currentIndexChanged.connect(self.changed)
        self.reverse.toggled.connect(self.changed)

    def value(self) -> str:
        text = self.combo.currentText()
        return ("-" + text) if self.reverse.isChecked() else text

    def set_value(self, raw: str) -> None:
        raw = str(raw).strip()
        reversed_ = raw.startswith("-")
        token = raw.lstrip("-")
        idx = self.combo.findText(token)
        if idx >= 0:
            self.combo.setCurrentIndex(idx)
        self.reverse.setChecked(reversed_)

    def set_state(self, state: str) -> None:
        for widget in (self.combo, self.reverse):
            widget.setProperty("cfgState", state)
            widget.style().unpolish(widget)
            widget.style().polish(widget)


class Row:
    """One parameter's presence in the table."""

    def __init__(self, param: cp.Parameter, editor: QWidget,
                 getter, setter, state_setter):
        self.param = param
        self.editor = editor
        self.get = getter
        self.set = setter
        self.set_state = state_setter
        self.table_row = -1


def _apply_state(widget: QWidget, state: str) -> None:
    widget.setProperty("cfgState", state)
    widget.style().unpolish(widget)
    widget.style().polish(widget)


def make_editor(param: cp.Parameter, on_change) -> Row:
    """Build the right control for a parameter's type."""

    if not param.editable:
        edit = QLineEdit(param.raw_value.strip())
        edit.setReadOnly(True)
        edit.setToolTip(tr("warn.readonly_row", reason=param.readonly_reason))
        return Row(param, edit, lambda: None, lambda v: None, lambda s: None)

    kind = param.kind

    if kind == cp.KIND_BOOL:
        box = QCheckBox()
        box.setChecked(bool(param.python_value()))
        box.toggled.connect(on_change)
        return Row(param, box, box.isChecked, box.setChecked,
                   lambda s: _apply_state(box, s))

    if kind == cp.KIND_ENUM:
        combo = QComboBox()
        combo.addItems(param.enum_options or [param.raw_value.strip()])
        idx = combo.findText(param.raw_value.strip())
        combo.setCurrentIndex(max(0, idx))
        combo.currentIndexChanged.connect(on_change)
        return Row(param, combo, combo.currentText,
                   lambda v: combo.setCurrentIndex(max(0, combo.findText(str(v)))),
                   lambda s: _apply_state(combo, s))

    if kind == cp.KIND_CHANNEL:
        editor = ChannelEditor(param.enum_options or ["CH_NONE"])
        editor.set_value(param.raw_value)
        editor.changed.connect(on_change)
        return Row(param, editor, editor.value, editor.set_value, editor.set_state)

    if kind == cp.KIND_FLOAT:
        spin = QDoubleSpinBox()
        spin.setDecimals(4)
        lo, hi = -1e9, 1e9
        rng = param.effective_range()
        if rng:
            lo, hi = rng
        spin.setRange(lo, hi)
        spin.setSingleStep(0.1)
        value = param.python_value()
        spin.setValue(float(value) if value is not None else 0.0)
        spin.valueChanged.connect(on_change)
        return Row(param, spin, spin.value, spin.setValue,
                   lambda s: _apply_state(spin, s))

    if kind in (cp.KIND_INT, cp.KIND_EXPR):
        spin = QSpinBox()
        lo, hi = INT32_MIN, INT32_MAX
        rng = param.effective_range()
        if rng:
            # QSpinBox is 32-bit signed; a uint32_t range has to be clipped to
            # what it can represent. Everything in this firmware fits.
            lo = max(int(rng[0]), INT32_MIN)
            hi = min(int(rng[1]), INT32_MAX)
        spin.setRange(lo, hi)
        value = param.python_value()
        spin.setValue(int(value) if value is not None else 0)
        if kind == cp.KIND_EXPR:
            spin.setToolTip(
                tr("warn.expr_rewrite", expr=param.raw_value.strip())
            )
        spin.valueChanged.connect(on_change)
        return Row(param, spin, spin.value, spin.setValue,
                   lambda s: _apply_state(spin, s))

    if kind == cp.KIND_HEX:
        edit = QLineEdit(param.raw_value.strip())
        edit.setValidator(QRegularExpressionValidator(
            QRegularExpression(r"0[xX][0-9a-fA-F]{1,8}[uUlL]*")))
        edit.textChanged.connect(on_change)
        return Row(param, edit,
                   lambda: int(edit.text(), 16) if _is_hex(edit.text()) else None,
                   lambda v: edit.setText(str(v)),
                   lambda s: _apply_state(edit, s))

    if kind == cp.KIND_SYMBOL:
        combo = QComboBox()
        combo.setEditable(True)
        options = param.enum_options or []
        if param.raw_value.strip() not in options:
            options = [param.raw_value.strip()] + options
        combo.addItems(options)
        combo.setCurrentText(param.raw_value.strip())
        if param.resolved:
            combo.setToolTip("= %s" % param.resolved)
        combo.currentTextChanged.connect(on_change)
        return Row(param, combo, combo.currentText, combo.setCurrentText,
                   lambda s: _apply_state(combo, s))

    edit = QLineEdit(str(param.python_value()))
    edit.textChanged.connect(on_change)
    return Row(param, edit, edit.text, edit.setText,
               lambda s: _apply_state(edit, s))


def _is_hex(text: str) -> bool:
    try:
        int(text, 16)
        return True
    except (TypeError, ValueError):
        return False


# ==========================================================================
# Dialogs
# ==========================================================================


class DiffDialog(QDialog):
    def __init__(self, diff_text: str, count: int, parent=None):
        super().__init__(parent)
        self.setWindowTitle(tr("dlg.diff.title"))
        self.resize(820, 560)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(10, 10, 10, 10)
        layout.setSpacing(8)

        header = QLabel(
            tr("dlg.diff.summary", count=count) if diff_text else tr("dlg.diff.empty")
        )
        header.setObjectName("SectionLabel")
        layout.addWidget(header)

        view = QPlainTextEdit()
        view.setObjectName("LogConsole")
        view.setReadOnly(True)
        view.setLineWrapMode(QPlainTextEdit.NoWrap)
        layout.addWidget(view, 1)

        if diff_text:
            html = []
            for line in diff_text.splitlines():
                escaped = (line.replace("&", "&amp;")
                               .replace("<", "&lt;").replace(">", "&gt;"))
                if line.startswith("+++") or line.startswith("---"):
                    colour = "#8A9078"
                elif line.startswith("@@"):
                    colour = "#D4A017"
                elif line.startswith("+"):
                    colour = "#6B8E23"
                elif line.startswith("-"):
                    colour = "#B22222"
                else:
                    colour = "#C8CCB8"
                html.append('<span style="color:%s;white-space:pre">%s</span>'
                            % (colour, escaped or "&nbsp;"))
            view.appendHtml("<br>".join(html))
            view.moveCursor(view.textCursor().Start)

        buttons = QDialogButtonBox(QDialogButtonBox.Close)
        buttons.button(QDialogButtonBox.Close).setText(tr("btn.close"))
        buttons.rejected.connect(self.reject)
        buttons.accepted.connect(self.accept)
        layout.addWidget(buttons)


class FlashConfirmDialog(QDialog):
    """Shows exactly what is about to be written, before anything is written."""

    def __init__(self, info: dict, full_erase: bool, parent=None):
        super().__init__(parent)
        self.setWindowTitle(tr("dlg.flash.title"))
        self.setMinimumWidth(520)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(12, 12, 12, 12)
        layout.setSpacing(10)

        panel = QFrame()
        panel.setObjectName("Panel")
        grid = QGridLayout(panel)
        grid.setContentsMargins(10, 10, 10, 10)
        grid.setHorizontalSpacing(14)
        grid.setVerticalSpacing(6)

        fields = [
            ("dlg.flash.mcu", info.get("mcu", "--")),
            ("dlg.flash.probe", info.get("serial", "--")),
            ("dlg.flash.file", info.get("file", "--")),
            ("dlg.flash.size", info.get("size", "--")),
            ("dlg.flash.timestamp", info.get("timestamp", "--")),
        ]
        for row, (key, value) in enumerate(fields):
            label = QLabel(tr(key))
            label.setObjectName("FieldLabel")
            value_label = QLabel(str(value))
            value_label.setObjectName("FieldValue")
            value_label.setTextInteractionFlags(Qt.TextSelectableByMouse)
            value_label.setWordWrap(True)
            grid.addWidget(label, row, 0, Qt.AlignTop)
            grid.addWidget(value_label, row, 1, Qt.AlignTop)
        grid.setColumnStretch(1, 1)
        layout.addWidget(panel)

        if full_erase:
            warning = QLabel(tr("dlg.flash.erase_warning"))
            warning.setObjectName("ErrorLabel")
            warning.setWordWrap(True)
            layout.addWidget(warning)

        question = QLabel(tr("dlg.flash.question"))
        question.setWordWrap(True)
        layout.addWidget(question)

        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        ok = buttons.button(QDialogButtonBox.Ok)
        ok.setText(tr("btn.proceed"))
        ok.setObjectName("DangerButton" if full_erase else "PrimaryButton")
        buttons.button(QDialogButtonBox.Cancel).setText(tr("btn.cancel"))
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        layout.addWidget(buttons)


class SettingsDialog(QDialog):
    def __init__(self, settings: cfg.Settings, parent=None):
        super().__init__(parent)
        self.settings = settings
        self.setWindowTitle(tr("dlg.settings.title"))
        self.setMinimumWidth(640)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(12, 12, 12, 12)
        layout.setSpacing(8)
        grid = QGridLayout()
        grid.setHorizontalSpacing(10)
        grid.setVerticalSpacing(8)

        self.programmer_edit = QLineEdit(settings["programmer_path"] or "")
        self.pio_edit = QLineEdit(settings["pio_path"] or "")
        self.build_edit = QLineEdit(settings["build_command"] or "")
        self.poll_spin = QDoubleSpinBox()
        self.poll_spin.setRange(0.5, 30.0)
        self.poll_spin.setSingleStep(0.5)
        self.poll_spin.setDecimals(1)
        self.poll_spin.setValue(float(settings["poll_interval_s"] or 2.0))
        self.language_combo = QComboBox()
        for code, name in LANGUAGES:
            self.language_combo.addItem(name, code)
        idx = self.language_combo.findData(settings["language"])
        self.language_combo.setCurrentIndex(max(0, idx))

        def browse_row(label_key, edit, caption):
            row = grid.rowCount()
            label = QLabel(tr(label_key))
            label.setObjectName("FieldLabel")
            button = QPushButton(tr("btn.browse"))
            button.clicked.connect(lambda: self._browse(edit, caption))
            grid.addWidget(label, row, 0)
            grid.addWidget(edit, row, 1)
            grid.addWidget(button, row, 2)

        browse_row("dlg.settings.programmer", self.programmer_edit,
                   tr("err.cli_locate"))
        browse_row("dlg.settings.pio", self.pio_edit, tr("dlg.settings.pio"))

        row = grid.rowCount()
        label = QLabel(tr("dlg.settings.build_cmd"))
        label.setObjectName("FieldLabel")
        grid.addWidget(label, row, 0)
        grid.addWidget(self.build_edit, row, 1, 1, 2)

        row = grid.rowCount()
        label = QLabel(tr("dlg.settings.poll"))
        label.setObjectName("FieldLabel")
        grid.addWidget(label, row, 0)
        grid.addWidget(self.poll_spin, row, 1)

        row = grid.rowCount()
        label = QLabel(tr("dlg.settings.language"))
        label.setObjectName("FieldLabel")
        grid.addWidget(label, row, 0)
        grid.addWidget(self.language_combo, row, 1)

        grid.setColumnStretch(1, 1)
        layout.addLayout(grid)
        layout.addStretch(1)

        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        buttons.button(QDialogButtonBox.Ok).setText(tr("btn.ok"))
        buttons.button(QDialogButtonBox.Cancel).setText(tr("btn.cancel"))
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        layout.addWidget(buttons)

    def _browse(self, edit: QLineEdit, caption: str):
        filter_ = "Executables (*.exe);;All files (*)" if os.name == "nt" else "All files (*)"
        path, _ = QFileDialog.getOpenFileName(self, caption, edit.text() or "", filter_)
        if path:
            edit.setText(path)

    def result_values(self) -> dict:
        return {
            "programmer_path": self.programmer_edit.text().strip(),
            "pio_path": self.pio_edit.text().strip(),
            "build_command": self.build_edit.text().strip(),
            "poll_interval_s": float(self.poll_spin.value()),
            "language": self.language_combo.currentData(),
        }


# ==========================================================================
# Main window
# ==========================================================================


class MainWindow(QWidget):
    def __init__(self, simulate: bool = False):
        super().__init__()
        self.settings = cfg.Settings.load()
        if simulate:
            self.settings["simulate"] = True

        self.config: cp.ConfigFile | None = None
        self.rows: list[Row] = []
        self.status = prog.Status()
        self.process: QProcess | None = None
        self.sequence: list[str] = []
        self.sequence_active = False
        self.build_started_at = 0.0
        self._reload_prompt_open = False
        self._suppress_change = False

        self._discover_tools()
        self._build_ui()
        self._start_polling()
        self.load_config(initial=True)

    # ---- setup -----------------------------------------------------------

    def _discover_tools(self):
        self.settings["programmer_path"] = cfg.find_programmer(
            self.settings["programmer_path"])
        self.settings["pio_path"] = cfg.find_pio(self.settings["pio_path"])

        envs = builder.read_environments(cfg.platformio_ini_path())
        env = self.settings["build_env"]
        if env not in envs:
            env = envs[0] if envs else ""
            # Prefer whichever environment was built most recently: that is
            # almost always the board actually on the bench.
            newest, newest_time = env, 0.0
            for candidate in envs:
                target = builder.build_target(cfg.project_root(), candidate)
                if target.exists() and target.mtime() > newest_time:
                    newest, newest_time = candidate, target.mtime()
            env = newest or env
        self.settings["build_env"] = env
        self.environments = envs

        if not self.settings["build_command"]:
            pio = self.settings["pio_path"] or cfg.python_fallback_pio()
            self.settings["build_command"] = cfg.default_build_command(pio, env)

        board = builder.read_board(cfg.platformio_ini_path(), env)
        self.project_mcu, self.board_max_flash = builder.board_mcu(board)

    def _build_ui(self):
        self.setWindowTitle("CFG-FLASH")
        self.resize(1000, 700)
        self.setMinimumSize(880, 560)

        outer = QVBoxLayout(self)
        outer.setContentsMargins(8, 8, 8, 8)
        outer.setSpacing(6)

        outer.addWidget(self._build_header())
        outer.addWidget(self._build_status_panel())

        splitter = QSplitter(Qt.Vertical)
        splitter.addWidget(self._build_middle())
        splitter.addWidget(self._build_log_panel())
        splitter.setStretchFactor(0, 3)
        splitter.setStretchFactor(1, 1)
        splitter.setSizes([420, 190])
        outer.addWidget(splitter, 1)

        outer.addWidget(self._build_actions())

        geometry = self.settings["window_geometry"]
        if geometry:
            try:
                self.restoreGeometry(bytes.fromhex(geometry))
            except (ValueError, TypeError):
                pass

    def _build_header(self) -> QWidget:
        frame = QFrame()
        frame.setObjectName("Panel")
        layout = QHBoxLayout(frame)
        layout.setContentsMargins(10, 6, 10, 6)
        layout.setSpacing(10)

        title = QLabel(tr("app.title"))
        title.setObjectName("Title")
        subtitle = QLabel(tr("app.subtitle"))
        subtitle.setObjectName("Subtitle")
        layout.addWidget(title)
        layout.addWidget(subtitle)
        layout.addStretch(1)

        env_label = QLabel(tr("label.environment"))
        env_label.setObjectName("FieldLabel")
        self.env_combo = QComboBox()
        self.env_combo.addItems(self.environments or ["(none)"])
        idx = self.env_combo.findText(self.settings["build_env"] or "")
        self.env_combo.setCurrentIndex(max(0, idx))
        self.env_combo.currentTextChanged.connect(self._on_env_changed)
        layout.addWidget(env_label)
        layout.addWidget(self.env_combo)

        lang_label = QLabel(tr("label.language"))
        lang_label.setObjectName("FieldLabel")
        self.lang_combo = QComboBox()
        for code, name in LANGUAGES:
            self.lang_combo.addItem(name, code)
        self.lang_combo.setCurrentIndex(
            max(0, self.lang_combo.findData(self.settings["language"])))
        self.lang_combo.currentIndexChanged.connect(self._on_language_changed)
        layout.addWidget(lang_label)
        layout.addWidget(self.lang_combo)

        self.settings_button = QPushButton(tr("btn.settings"))
        self.settings_button.clicked.connect(self._open_settings)
        layout.addWidget(self.settings_button)
        return frame

    def _build_status_panel(self) -> QWidget:
        frame = QFrame()
        frame.setObjectName("Panel")
        outer = QVBoxLayout(frame)
        outer.setContentsMargins(10, 8, 10, 8)
        outer.setSpacing(6)

        top = QHBoxLayout()
        top.setSpacing(16)

        self.status_title = QLabel(tr("status.title"))
        self.status_title.setObjectName("SectionLabel")
        top.addWidget(self.status_title)

        self.status_fields: dict[str, QLabel] = {}
        self.status_labels: dict[str, QLabel] = {}
        for key in ("probe", "fw", "mcu", "devid", "flash", "vtarget"):
            label = QLabel(tr("status.%s" % key))
            label.setObjectName("FieldLabel")
            value = QLabel(tr("status.none"))
            value.setObjectName("FieldValue")
            value.setTextInteractionFlags(Qt.TextSelectableByMouse)
            self.status_labels[key] = label
            self.status_fields[key] = value
            top.addWidget(label)
            top.addWidget(value)
        top.addStretch(1)

        self.state_label = QLabel(tr("state.no_probe"))
        self.state_label.setObjectName("StateNoProbe")
        top.addWidget(self.state_label)
        outer.addLayout(top)

        bottom = QHBoxLayout()
        bottom.setSpacing(10)
        self.probe_label = QLabel(tr("label.probe_select"))
        self.probe_label.setObjectName("FieldLabel")
        self.probe_combo = QComboBox()
        self.probe_combo.setMinimumWidth(240)
        self.probe_combo.currentIndexChanged.connect(self._on_probe_changed)
        bottom.addWidget(self.probe_label)
        bottom.addWidget(self.probe_combo)

        self.simulate_check = QCheckBox(tr("label.simulate"))
        self.simulate_check.setChecked(bool(self.settings["simulate"]))
        self.simulate_check.toggled.connect(self._on_simulate_toggled)
        bottom.addWidget(self.simulate_check)

        bottom.addStretch(1)
        self.warning_label = QLabel("")
        self.warning_label.setObjectName("WarningLabel")
        self.warning_label.hide()
        bottom.addWidget(self.warning_label)
        outer.addLayout(bottom)
        return frame

    def _build_middle(self) -> QWidget:
        splitter = QSplitter(Qt.Horizontal)

        left = QFrame()
        left.setObjectName("Panel")
        left_layout = QVBoxLayout(left)
        left_layout.setContentsMargins(8, 8, 8, 8)
        left_layout.setSpacing(6)
        self.groups_label = QLabel(tr("label.groups"))
        self.groups_label.setObjectName("SectionLabel")
        left_layout.addWidget(self.groups_label)
        self.group_list = QListWidget()
        self.group_list.currentItemChanged.connect(lambda *_: self._refresh_table())
        left_layout.addWidget(self.group_list, 1)
        splitter.addWidget(left)

        right = QFrame()
        right.setObjectName("Panel")
        right_layout = QVBoxLayout(right)
        right_layout.setContentsMargins(8, 8, 8, 8)
        right_layout.setSpacing(6)

        header = QHBoxLayout()
        self.params_label = QLabel(tr("label.parameters"))
        self.params_label.setObjectName("SectionLabel")
        header.addWidget(self.params_label)
        header.addStretch(1)
        self.filter_label = QLabel(tr("label.search"))
        self.filter_label.setObjectName("FieldLabel")
        self.filter_edit = QLineEdit()
        self.filter_edit.setMaximumWidth(220)
        self.filter_edit.textChanged.connect(lambda *_: self._refresh_table())
        header.addWidget(self.filter_label)
        header.addWidget(self.filter_edit)
        right_layout.addLayout(header)

        self.table = QTableWidget(0, 5)
        self.table.setHorizontalHeaderLabels([
            tr("col.name"), tr("col.value"), tr("col.unit"),
            tr("col.range"), tr("col.description"),
        ])
        self.table.verticalHeader().setVisible(False)
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.setAlternatingRowColors(False)
        self.table.setWordWrap(False)
        header_view = self.table.horizontalHeader()
        header_view.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        header_view.setSectionResizeMode(1, QHeaderView.Fixed)
        header_view.setSectionResizeMode(2, QHeaderView.ResizeToContents)
        header_view.setSectionResizeMode(3, QHeaderView.ResizeToContents)
        header_view.setSectionResizeMode(4, QHeaderView.Stretch)
        self.table.setColumnWidth(1, 190)
        right_layout.addWidget(self.table, 1)
        splitter.addWidget(right)

        splitter.setStretchFactor(0, 0)
        splitter.setStretchFactor(1, 1)
        splitter.setSizes([230, 770])
        return splitter

    def _build_log_panel(self) -> QWidget:
        frame = QFrame()
        frame.setObjectName("Panel")
        layout = QVBoxLayout(frame)
        layout.setContentsMargins(8, 8, 8, 8)
        layout.setSpacing(6)

        header = QHBoxLayout()
        self.log_label = QLabel(tr("label.log"))
        self.log_label.setObjectName("SectionLabel")
        header.addWidget(self.log_label)
        header.addStretch(1)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        self.progress.setValue(0)
        self.progress.setMaximumWidth(280)
        self.progress.setTextVisible(True)
        header.addWidget(self.progress)
        self.clear_log_button = QPushButton(tr("btn.clear_log"))
        self.clear_log_button.clicked.connect(lambda: self.log_view.clear())
        header.addWidget(self.clear_log_button)
        layout.addLayout(header)

        self.log_view = QPlainTextEdit()
        self.log_view.setObjectName("LogConsole")
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumBlockCount(6000)
        self.log_view.setLineWrapMode(QPlainTextEdit.NoWrap)
        layout.addWidget(self.log_view, 1)
        return frame

    def _build_actions(self) -> QWidget:
        frame = QFrame()
        frame.setObjectName("Panel")
        layout = QHBoxLayout(frame)
        layout.setContentsMargins(10, 8, 10, 8)
        layout.setSpacing(8)

        self.reload_button = QPushButton(tr("btn.reload"))
        self.save_button = QPushButton(tr("btn.save"))
        self.diff_button = QPushButton(tr("btn.diff"))
        self.build_button = QPushButton(tr("btn.build"))
        self.flash_button = QPushButton(tr("btn.flash"))
        self.flash_button.setObjectName("PrimaryButton")
        self.abort_button = QPushButton(tr("btn.abort"))
        self.abort_button.setObjectName("DangerButton")
        self.abort_button.setEnabled(False)

        self.reload_button.clicked.connect(lambda: self.load_config())
        self.save_button.clicked.connect(self.save_config)
        self.diff_button.clicked.connect(self.show_diff)
        self.build_button.clicked.connect(self.start_build)
        self.flash_button.clicked.connect(self.start_flash_sequence)
        self.abort_button.clicked.connect(self.abort_process)

        for button in (self.reload_button, self.save_button, self.diff_button,
                       self.build_button, self.flash_button, self.abort_button):
            layout.addWidget(button)

        layout.addSpacing(10)
        self.full_erase_check = QCheckBox(tr("label.full_erase"))
        self.full_erase_check.setObjectName("DangerCheck")
        self.full_erase_check.setChecked(False)
        layout.addWidget(self.full_erase_check)

        layout.addStretch(1)
        self.save_preset_button = QPushButton(tr("btn.save_preset"))
        self.load_preset_button = QPushButton(tr("btn.load_preset"))
        self.save_preset_button.clicked.connect(self.save_preset)
        self.load_preset_button.clicked.connect(self.load_preset)
        layout.addWidget(self.save_preset_button)
        layout.addWidget(self.load_preset_button)
        return frame

    # ---- logging ---------------------------------------------------------

    def log(self, text: str, kind: str = ""):
        colours = {
            "error": "#B22222",
            "warning": "#D4A017",
            "success": "#6B8E23",
            "info": "#8A9078",
        }
        colour = colours.get(kind, "#C8CCB8")
        for line in str(text).splitlines() or [""]:
            escaped = (line.replace("&", "&amp;")
                           .replace("<", "&lt;").replace(">", "&gt;"))
            self.log_view.appendHtml(
                '<span style="color:%s;white-space:pre">%s</span>'
                % (colour, escaped or "&nbsp;")
            )
        bar = self.log_view.verticalScrollBar()
        bar.setValue(bar.maximum())

    # ---- config ----------------------------------------------------------

    def load_config(self, initial: bool = False):
        path = cfg.config_header_path()
        if not path.exists():
            self.log("config.h not found at %s" % path, "error")
            return

        if not initial and self.config is not None and self.config.dirty:
            count = len(self.config.pending_names())
            answer = QMessageBox.question(
                self, tr("dlg.discard.title"),
                tr("dlg.discard.body", count=count),
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No,
            )
            if answer != QMessageBox.Yes:
                return

        extra = cp.scan_defines(
            cfg.project_root() / "lib" / "CrsfSerial" / "crsf_protocol.h")
        try:
            self.config = cp.ConfigFile.load(path, extra_defines=extra)
        except (OSError, UnicodeDecodeError) as exc:
            self.log("Could not read config.h: %s" % exc, "error")
            return

        self._rebuild_groups()
        self._refresh_table()
        self._update_buttons()
        self.log(tr("log.loaded", count=len(self.config.parameters),
                    groups=len(self.config.groups), path=path), "info")
        if initial:
            self.log(tr("log.ready"), "info")
            if not self.settings["programmer_path"] and not self.settings["simulate"]:
                self.log(tr("err.cli_missing"), "warning")
            if self.settings["simulate"]:
                self.log(tr("log.simulate_on"), "warning")

    def _rebuild_groups(self):
        self.group_list.blockSignals(True)
        self.group_list.clear()
        item = QListWidgetItem(tr("label.all_groups"))
        item.setData(Qt.UserRole, None)
        self.group_list.addItem(item)
        for group in self.config.groups:
            entry = QListWidgetItem(group)
            entry.setData(Qt.UserRole, group)
            self.group_list.addItem(entry)
        self.group_list.setCurrentRow(0)
        self.group_list.blockSignals(False)

    def _refresh_table(self):
        if self.config is None:
            return

        current = self.group_list.currentItem()
        group = current.data(Qt.UserRole) if current else None
        needle = self.filter_edit.text().strip().lower()

        visible = []
        for param in self.config.parameters:
            if group and param.group != group:
                continue
            if needle and needle not in param.name.lower() \
                    and needle not in param.description.lower():
                continue
            visible.append(param)

        self._suppress_change = True
        self.table.setRowCount(0)
        self.rows = []

        for param in visible:
            row_index = self.table.rowCount()
            self.table.insertRow(row_index)

            name_item = QTableWidgetItem(param.name)
            name_item.setToolTip(param.description or param.name)
            if not param.editable:
                name_item.setForeground(Qt.gray)
            self.table.setItem(row_index, 0, name_item)

            # Qt delivers the signal's own argument positionally, so the
            # bound parameter has to sit behind a *_ or it gets overwritten
            # by the new value.
            row = make_editor(
                param, lambda *_, p=param: self._on_value_changed(p.name))
            row.table_row = row_index
            self.rows.append(row)
            self.table.setCellWidget(row_index, 1, row.editor)

            unit = param.unit
            self.table.setItem(row_index, 2, QTableWidgetItem(unit))

            if param.kind == cp.KIND_EXPR:
                range_text = tr("tag.expr")
            elif not param.editable:
                range_text = tr("tag.readonly")
            else:
                rng = param.declared_range or param.soft_range
                range_text = ("%g..%g" % rng) if rng else ""
            self.table.setItem(row_index, 3, QTableWidgetItem(range_text))

            desc_item = QTableWidgetItem(param.description)
            desc_item.setToolTip(param.description)
            self.table.setItem(row_index, 4, desc_item)

        self._suppress_change = False
        self.table.resizeRowsToContents()
        self._repaint_states()

    def _on_value_changed(self, name: str):
        if self._suppress_change or self.config is None:
            return
        row = next((r for r in self.rows if r.param.name == name), None)
        if row is None:
            return

        value = row.get()
        ok, message = row.param.validate(value)
        if ok:
            try:
                self.config.set_value(name, value)
            except (KeyError, ValueError) as exc:
                self.log(str(exc), "error")
                return
        self._paint_row(row, ok, message)
        self._update_buttons()

    def _paint_row(self, row: Row, ok: bool, message: str = ""):
        if not ok:
            row.set_state("invalid")
            row.editor.setToolTip(message)
            return
        staged = row.param.name in (self.config.pending_names() if self.config else [])
        row.set_state("changed" if staged else "")
        tip = message
        if row.param.kind == cp.KIND_EXPR:
            tip = tip or tr("warn.expr_rewrite", expr=row.param.raw_value.strip())
        row.editor.setToolTip(tip)

    def _repaint_states(self):
        if self.config is None:
            return
        pending = set(self.config.pending_names())
        for row in self.rows:
            if not row.param.editable:
                continue
            value = row.get()
            ok, message = row.param.validate(value)
            if not ok:
                row.set_state("invalid")
            else:
                row.set_state("changed" if row.param.name in pending else "")

    def _invalid_count(self) -> int:
        count = 0
        for row in self.rows:
            if not row.param.editable:
                continue
            ok, _ = row.param.validate(row.get())
            if not ok:
                count += 1
        return count

    def _update_buttons(self):
        dirty = bool(self.config and self.config.dirty)
        invalid = self._invalid_count()
        busy = self.process is not None
        self.save_button.setEnabled(dirty and invalid == 0 and not busy)
        self.diff_button.setEnabled(not busy)
        self.reload_button.setEnabled(not busy)
        self.build_button.setEnabled(not busy)
        self.flash_button.setEnabled(not busy and invalid == 0)
        self.abort_button.setEnabled(busy)
        self.save_preset_button.setEnabled(not busy)
        self.load_preset_button.setEnabled(not busy)

    def save_config(self) -> bool:
        if self.config is None or not self.config.dirty:
            self.log(tr("log.no_changes"), "info")
            return True

        invalid = self._invalid_count()
        if invalid:
            self.log(tr("err.invalid_values", count=invalid), "error")
            return False

        if self.config.changed_on_disk() and not self._confirm_external_change():
            return False

        count = len(self.config.pending_names())
        try:
            backup = self.config.save(backup_dir=cfg.backups_dir(), keep=10)
        except OSError as exc:
            self.log(tr("err.save_failed", error=exc), "error")
            return False

        if backup:
            self.log(tr("log.backup", path=backup), "info")
        self.log(tr("log.saved", count=count), "success")
        self._refresh_table()
        self._update_buttons()
        return True

    def _confirm_external_change(self) -> bool:
        box = QMessageBox(self)
        box.setWindowTitle(tr("dlg.reload.title"))
        box.setText(tr("dlg.reload.body"))
        keep = box.addButton(tr("dlg.reload.keep"), QMessageBox.AcceptRole)
        reload_ = box.addButton(tr("dlg.reload.reload"), QMessageBox.DestructiveRole)
        box.setDefaultButton(reload_)
        box.exec()
        if box.clickedButton() is keep:
            return True
        self.load_config()
        return False

    def show_diff(self):
        if self.config is None:
            return
        diff = self.config.diff()
        DiffDialog(diff, len(self.config.pending_names()), self).exec()

    # ---- presets ---------------------------------------------------------

    def save_preset(self):
        if self.config is None:
            return
        name, ok = QInputDialog.getText(
            self, tr("dlg.preset.save.title"), tr("dlg.preset.save.prompt"))
        if not ok or not name.strip():
            return
        import json
        safe = "".join(c for c in name.strip() if c.isalnum() or c in "-_ ").strip()
        path = cfg.presets_dir() / ("%s.json" % (safe or "preset"))
        try:
            path.write_text(
                json.dumps(self.config.as_preset(), indent=2) + "\n", encoding="utf-8")
        except OSError as exc:
            self.log(tr("err.save_failed", error=exc), "error")
            return
        self.log("Preset saved: %s" % path, "success")

    def load_preset(self):
        if self.config is None:
            return
        path, _ = QFileDialog.getOpenFileName(
            self, tr("dlg.preset.load.title"), str(cfg.presets_dir()),
            "JSON (*.json)")
        if not path:
            return
        import json
        try:
            data = json.loads(Path(path).read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            self.log(tr("err.preset_failed", error=exc), "error")
            return
        applied, skipped = self.config.apply_preset(data)
        self._refresh_table()
        self._update_buttons()
        self.log(tr("dlg.preset.applied", count=len(applied)), "success")
        if skipped:
            self.log(tr("dlg.preset.skipped", count=len(skipped)), "warning")

    # ---- detection -------------------------------------------------------

    def _start_polling(self):
        self.poller = PollWorker(self)
        self.poller.configure(
            exe=self.settings["programmer_path"],
            simulate=bool(self.settings["simulate"]),
            serial=self.settings["probe_serial"],
            mcu=self.project_mcu,
            interval=float(self.settings["poll_interval_s"] or 2.0),
        )
        self.poller.status_ready.connect(self._on_status)
        self.poller.start()

    def _on_status(self, status: prog.Status):
        previous_serials = [p.serial for p in self.status.probes]
        self.status = status

        serials = [p.serial for p in status.probes]
        if serials != previous_serials:
            self.probe_combo.blockSignals(True)
            self.probe_combo.clear()
            for probe in status.probes:
                self.probe_combo.addItem(probe.label, probe.serial)
            if status.selected:
                idx = self.probe_combo.findData(status.selected.serial)
                self.probe_combo.setCurrentIndex(max(0, idx))
            self.probe_combo.blockSignals(False)
            if serials and not previous_serials:
                for probe in status.probes:
                    self.log(tr("log.probe_found", serial=probe.serial,
                                fw=probe.firmware or "--"), "info")
            elif previous_serials and not serials:
                self.log(tr("log.probe_lost"), "warning")

        target = status.target
        selected = status.selected
        self.status_fields["probe"].setText(
            selected.serial if selected else tr("status.none"))
        self.status_fields["fw"].setText(
            (selected.firmware if selected else "") or tr("status.none"))
        self.status_fields["mcu"].setText(target.device_name or tr("status.none"))
        self.status_fields["devid"].setText(target.device_id or tr("status.none"))
        self.status_fields["flash"].setText(target.flash_size or tr("status.none"))
        self.status_fields["vtarget"].setText(target.voltage or tr("status.none"))

        self._set_state(status.state)

        warning = status.mcu_warning
        if not warning and target.connected:
            env = self.settings["build_env"]
            bt = builder.build_target(cfg.project_root(), env)
            if bt.exists():
                warning = prog.check_flash_fits(bt.size(), target, self.board_max_flash)
                if warning:
                    warning = tr("err.flash_too_big", detail=warning)
        elif warning:
            warning = tr("err.mcu_mismatch", detail=warning)

        if warning:
            self.warning_label.setText(warning)
            self.warning_label.show()
        else:
            self.warning_label.hide()

    def _set_state(self, state: str):
        mapping = {
            prog.STATE_NO_PROBE: ("state.no_probe", "StateNoProbe"),
            prog.STATE_NO_TARGET: ("state.no_target", "StateNoTarget"),
            prog.STATE_CONNECTED: ("state.connected", "StateConnected"),
            prog.STATE_BUSY: ("state.busy", "StateBusy"),
            prog.STATE_ERROR: ("state.error", "StateError"),
        }
        key, style = mapping.get(state, ("state.error", "StateError"))
        self.state_label.setText(tr(key))
        self.state_label.setObjectName(style)
        self.state_label.style().unpolish(self.state_label)
        self.state_label.style().polish(self.state_label)

    def _on_probe_changed(self, *_):
        serial = self.probe_combo.currentData() or ""
        self.settings["probe_serial"] = serial
        self.poller.configure(serial=serial)
        self.settings.save()

    def _on_simulate_toggled(self, checked: bool):
        self.settings["simulate"] = bool(checked)
        self.poller.configure(simulate=bool(checked))
        self.settings.save()
        self.log(tr("log.simulate_on") if checked else tr("log.simulate_off"),
                 "warning" if checked else "info")

    def _on_env_changed(self, env: str):
        if not env or env == "(none)":
            return
        self.settings["build_env"] = env
        pio = self.settings["pio_path"] or cfg.python_fallback_pio()
        self.settings["build_command"] = cfg.default_build_command(pio, env)
        board = builder.read_board(cfg.platformio_ini_path(), env)
        self.project_mcu, self.board_max_flash = builder.board_mcu(board)
        self.poller.configure(mcu=self.project_mcu)
        self.settings.save()

    def _on_language_changed(self, *_):
        code = self.lang_combo.currentData()
        if not code or code == self.settings["language"]:
            return
        self.settings["language"] = code
        self.settings.save()
        translator().set_language(code)
        self.retranslate()
        name = dict(LANGUAGES).get(code, code)
        self.log(tr("log.language", name=name), "info")

    # ---- retranslation ---------------------------------------------------

    def retranslate(self):
        self.settings_button.setText(tr("btn.settings"))
        self.status_title.setText(tr("status.title"))
        for key, label in self.status_labels.items():
            label.setText(tr("status.%s" % key))
        self.probe_label.setText(tr("label.probe_select"))
        self.simulate_check.setText(tr("label.simulate"))
        self.groups_label.setText(tr("label.groups"))
        self.params_label.setText(tr("label.parameters"))
        self.filter_label.setText(tr("label.search"))
        self.log_label.setText(tr("label.log"))
        self.clear_log_button.setText(tr("btn.clear_log"))
        self.reload_button.setText(tr("btn.reload"))
        self.save_button.setText(tr("btn.save"))
        self.diff_button.setText(tr("btn.diff"))
        self.build_button.setText(tr("btn.build"))
        self.flash_button.setText(tr("btn.flash"))
        self.abort_button.setText(tr("btn.abort"))
        self.full_erase_check.setText(tr("label.full_erase"))
        self.save_preset_button.setText(tr("btn.save_preset"))
        self.load_preset_button.setText(tr("btn.load_preset"))
        self.table.setHorizontalHeaderLabels([
            tr("col.name"), tr("col.value"), tr("col.unit"),
            tr("col.range"), tr("col.description"),
        ])
        self._set_state(self.status.state)
        if self.group_list.count():
            row = self.group_list.currentRow()
            self.group_list.item(0).setText(tr("label.all_groups"))
            self.group_list.setCurrentRow(row)
        self._refresh_table()
        self._relayout_after_retranslate()

    def _relayout_after_retranslate(self):
        """Let every widget resize to its new text.

        Ukrainian labels are markedly longer than the English ones -- RELOAD
        against ПЕРЕЧИТАТИ, SETTINGS against НАЛАШТУВАННЯ -- and setText alone
        does not make a laid-out widget renegotiate its width, so the new text
        gets clipped inside the old English-sized button. Invalidating the
        cached size hints and re-activating the layouts fixes it for any
        language, not just this pair.

        Walking findChildren rather than descending the layout tree is
        deliberate: a QSplitter has no layout of its own, so a tree walk stops
        at it and leaves the log panel inside still holding English widths.
        """
        for widget in self.findChildren(QWidget):
            widget.updateGeometry()
            layout = widget.layout()
            if layout is not None:
                layout.invalidate()
                layout.activate()
        if self.layout() is not None:
            self.layout().invalidate()
            self.layout().activate()

    # ---- external process ------------------------------------------------

    def _pause_polling(self):
        self.poller.pause()
        self._set_state(prog.STATE_BUSY)

    def _resume_polling(self):
        self.poller.resume()

    def _start_process(self, argv: list[str], on_finished, label: str = ""):
        if self.process is not None:
            return False
        if not argv:
            self.log("Nothing to run.", "error")
            return False

        self._pause_polling()
        self.progress.setValue(0)
        self.progress.setProperty("cfgState", "")
        self.progress.style().unpolish(self.progress)
        self.progress.style().polish(self.progress)

        self.process = QProcess(self)
        self.process.setProcessChannelMode(QProcess.MergedChannels)
        self.process.setWorkingDirectory(str(cfg.project_root()))
        self.process.readyReadStandardOutput.connect(self._read_process_output)
        self.process.finished.connect(
            lambda code, status: self._process_finished(code, status, on_finished))
        self.process.errorOccurred.connect(self._process_error)

        if label:
            self.log(label, "info")
        self._update_buttons()
        self.process.start(argv[0], argv[1:])
        return True

    def _read_process_output(self):
        if self.process is None:
            return
        data = bytes(self.process.readAllStandardOutput())
        text = data.decode("utf-8", errors="replace")
        self._process_buffer = getattr(self, "_process_buffer", "") + text

        percent = prog.parse_progress(text)
        if percent is not None:
            self.progress.setValue(percent)

        while "\n" in self._process_buffer:
            line, self._process_buffer = self._process_buffer.split("\n", 1)
            line = line.rstrip("\r")
            if line.strip():
                self.log(line, builder.classify_line(line))

    def _process_error(self, error):
        names = {
            QProcess.FailedToStart: "failed to start",
            QProcess.Crashed: "crashed",
            QProcess.Timedout: "timed out",
            QProcess.WriteError: "write error",
            QProcess.ReadError: "read error",
        }
        self.log("Process %s" % names.get(error, "error"), "error")

    def _process_finished(self, code, _status, on_finished):
        leftover = getattr(self, "_process_buffer", "")
        if leftover.strip():
            self.log(leftover.rstrip(), builder.classify_line(leftover))
        self._process_buffer = ""

        self.process = None
        self._resume_polling()
        self._update_buttons()
        if on_finished:
            on_finished(int(code))

    def abort_process(self):
        if self.process is None:
            return
        self.sequence = []
        self.sequence_active = False
        self.process.kill()
        self.log(tr("log.sequence_abort"), "warning")

    # ---- build -----------------------------------------------------------

    def start_build(self, then=None):
        command = self.settings["build_command"]
        if not command:
            self.log(tr("err.pio_missing"), "error")
            return False
        argv = builder.normalise_argv(builder.split_command(command))
        self.build_started_at = time.time()
        return self._start_process(
            argv,
            lambda code: self._build_finished(code, then),
            tr("log.build_start", command=command),
        )

    def _build_finished(self, code: int, then):
        seconds = "%.1f" % (time.time() - self.build_started_at)
        if code == 0:
            self.log(tr("log.build_ok", seconds=seconds), "success")
            self.progress.setValue(100)
            if then:
                then()
        else:
            self.log(tr("log.build_fail", code=code), "error")
            self._fail_progress()
            if self.sequence_active:
                self.sequence_active = False
                self.log(tr("log.sequence_abort"), "warning")

    def _fail_progress(self):
        self.progress.setProperty("cfgState", "error")
        self.progress.style().unpolish(self.progress)
        self.progress.style().polish(self.progress)

    # ---- flash -----------------------------------------------------------

    def start_flash_sequence(self):
        """Save if dirty, build, then flash -- stopping at the first failure."""
        if self.config is not None and self.config.dirty:
            if not self.save_config():
                return
        self.sequence_active = True
        self.start_build(then=self._flash_after_build)

    def _flash_after_build(self):
        if not self.sequence_active:
            return
        self.do_flash()

    def do_flash(self):
        exe = self.settings["programmer_path"]
        if not exe:
            self.log(tr("err.cli_missing"), "error")
            if not self._locate_programmer():
                self.sequence_active = False
                return
            exe = self.settings["programmer_path"]

        if self.settings["simulate"]:
            self.log(tr("log.simulate_on"), "warning")
            self.log("SIMULATE: flash sequence not executed.", "warning")
            self.sequence_active = False
            return

        env = self.settings["build_env"]
        target = builder.build_target(cfg.project_root(), env)
        if not target.exists():
            self.log(tr("err.build_missing", path=target.elf), "error")
            self.sequence_active = False
            return

        if self.status.state != prog.STATE_CONNECTED:
            self.log(tr("err.no_target"), "error")
            self.sequence_active = False
            return

        serial = self.status.selected.serial if self.status.selected else ""
        full_erase = self.full_erase_check.isChecked()
        info = {
            "mcu": self.status.target.device_name or self.project_mcu or "--",
            "serial": serial or "--",
            "file": str(target.artifact),
            "size": "%d bytes" % target.size(),
            "timestamp": time.strftime(
                "%Y-%m-%d %H:%M:%S", time.localtime(target.mtime())),
        }
        if FlashConfirmDialog(info, full_erase, self).exec() != QDialog.Accepted:
            self.log(tr("log.sequence_abort"), "warning")
            self.sequence_active = False
            return

        try:
            argv = prog.flash_argv(
                exe, str(target.artifact), serial=serial,
                full_erase=full_erase, verify=True, reset=True,
                address=builder.FLASH_BASE,
            )
        except (prog.OptionByteError, prog.ProgrammerNotFound) as exc:
            self.log(str(exc), "error")
            self.sequence_active = False
            return

        self._flash_output = ""
        self._start_process(
            argv, self._flash_finished,
            tr("log.flash_start", file=target.artifact.name),
        )

    def _flash_finished(self, code: int):
        self.sequence_active = False
        if code == 0:
            self.progress.setValue(100)
            self.log(tr("log.flash_ok"), "success")
        else:
            self._fail_progress()
            self.log(tr("log.flash_fail", code=code), "error")
            recent = self.log_view.toPlainText()[-4000:]
            if prog.is_stlink_lost(recent):
                self.log(tr("err.stlink_lost"), "error")

    def _locate_programmer(self) -> bool:
        filter_ = "STM32_Programmer_CLI.exe" if os.name == "nt" else "All files (*)"
        path, _ = QFileDialog.getOpenFileName(self, tr("err.cli_locate"), "", filter_)
        if not path:
            return False
        self.settings["programmer_path"] = path
        self.settings.save()
        self.poller.configure(exe=path)
        self.log("STM32_Programmer_CLI: %s" % path, "success")
        return True

    # ---- settings --------------------------------------------------------

    def _open_settings(self):
        dialog = SettingsDialog(self.settings, self)
        if dialog.exec() != QDialog.Accepted:
            return
        values = dialog.result_values()
        language_changed = values["language"] != self.settings["language"]
        for key, value in values.items():
            self.settings[key] = value
        self.settings.save()
        self.poller.configure(
            exe=self.settings["programmer_path"],
            interval=float(self.settings["poll_interval_s"]),
        )
        if language_changed:
            translator().set_language(values["language"])
            self.lang_combo.blockSignals(True)
            self.lang_combo.setCurrentIndex(
                max(0, self.lang_combo.findData(values["language"])))
            self.lang_combo.blockSignals(False)
            self.retranslate()

    # ---- window ----------------------------------------------------------

    def changeEvent(self, event):
        # config.h may have been edited in the editor the user just came from.
        if event.type() == QEvent.ActivationChange and self.isActiveWindow():
            self._check_external_change()
        super().changeEvent(event)

    def _check_external_change(self):
        if self.config is None or self._reload_prompt_open:
            return
        if not self.config.changed_on_disk():
            return
        self._reload_prompt_open = True
        try:
            self.log(tr("err.external_change"), "warning")
            if not self.config.dirty:
                self.load_config()
                self.log(tr("log.reloaded"), "info")
            else:
                self._confirm_external_change()
        finally:
            self._reload_prompt_open = False

    def closeEvent(self, event):
        if self.config is not None and self.config.dirty:
            count = len(self.config.pending_names())
            answer = QMessageBox.question(
                self, tr("dlg.discard.title"),
                tr("dlg.discard.body", count=count),
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No,
            )
            if answer != QMessageBox.Yes:
                event.ignore()
                return

        self.settings["window_geometry"] = bytes(self.saveGeometry()).hex()
        self.settings.save()

        if self.process is not None:
            self.process.kill()
            self.process.waitForFinished(2000)
        self.poller.stop()
        self.poller.wait(3000)
        super().closeEvent(event)


# ==========================================================================
# Application
# ==========================================================================


def load_stylesheet() -> str:
    try:
        return (APP_DIR / "style.qss").read_text(encoding="utf-8")
    except OSError:
        return ""


def pick_monospace_font() -> QFont:
    """First available of the preferred monospace faces."""
    families = set(QFontDatabase.families())
    for name in ("JetBrains Mono", "Consolas", "DejaVu Sans Mono",
                 "Liberation Mono", "Courier New"):
        if name in families:
            font = QFont(name, 9)
            font.setStyleHint(QFont.Monospace)
            return font
    font = QFont()
    font.setStyleHint(QFont.Monospace)
    font.setFamily(font.defaultFamily())
    return font


def main(argv: list[str] | None = None) -> int:
    argv = list(sys.argv if argv is None else argv)
    args = argv[1:]

    simulate = "--simulate" in args
    language = ""
    if "--lang" in args:
        idx = args.index("--lang")
        if idx + 1 < len(args):
            language = args[idx + 1]

    app = QApplication([argv[0]])
    app.setApplicationName("CFG-FLASH")
    app.setOrganizationName("CFG-FLASH")

    settings_data = cfg.Settings.load()
    translator().set_language(language or settings_data["language"] or "en")

    app.setFont(pick_monospace_font())
    app.setStyleSheet(load_stylesheet())

    window = MainWindow(simulate=simulate)
    if language:
        window.settings["language"] = language
    window.show()
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
