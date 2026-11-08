"""The mouse wheel must not edit a control it is only passing over.

This is a regression test for a fault that reached hardware. Every value
editor in the parameter table answers the wheel by changing its value, and
the table they sit in scrolls with the same wheel. Scrolling the settings
list therefore edited whatever happened to be under the pointer, silently:
no click, no visible change if the row had already scrolled past, and the
next SAVE wrote it to config.h.

What it cost: NUM_OUTPUTS went from 3 to 2 that way. That still compiles far
enough to fail on OUTPUT_FAILSAFE's initialiser list, so a flash sequence ran
into a build error with an message pointing at a brace rather than at the
setting that had been changed.

These tests need Qt, unlike the rest of the suite, so they are skipped where
PySide6 is absent. The offscreen platform is selected before Qt is imported.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

import pytest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

pytest.importorskip("PySide6", reason="PySide6 not installed")

from PySide6.QtCore import QPoint, QPointF, Qt            # noqa: E402
from PySide6.QtGui import QWheelEvent                     # noqa: E402
from PySide6.QtWidgets import (QApplication, QLineEdit,    # noqa: E402
                               QVBoxLayout, QWidget)

import config_parser as cp                                 # noqa: E402

REAL_CONFIG = Path(__file__).resolve().parents[3] / "include" / "config.h"
CRSF_PROTOCOL = (Path(__file__).resolve().parents[3] / "lib" / "CrsfSerial"
                 / "crsf_protocol.h")


@pytest.fixture(scope="module")
def app():
    existing = QApplication.instance()
    yield existing or QApplication([])


@pytest.fixture(scope="module")
def config():
    if not REAL_CONFIG.exists():
        pytest.skip("firmware config.h not present")
    extra = cp.scan_defines(CRSF_PROTOCOL) if CRSF_PROTOCOL.exists() else {}
    return cp.ConfigFile.load(REAL_CONFIG, extra_defines=extra)


def _wheel(app, widget, delta=-120):
    app.sendEvent(widget, QWheelEvent(
        QPointF(5, 5), QPointF(5, 5), QPoint(0, delta), QPoint(0, delta),
        Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False))


def _inner(editor):
    """The control that would actually receive the wheel."""
    return getattr(editor, "spin", None) or getattr(editor, "combo", None) or editor


@pytest.mark.parametrize("name", [
    "NUM_OUTPUTS",            # int, no slider -- the one that broke the build
    "IMPACT_THRESHOLD_G",     # float, with a slider
    "AUX_SERVO_FUNCTION",     # enum -- knife vs flip, picked by accident
    "CH_THROTTLE",            # channel editor
    "RECEIVER_BAUD",          # symbol
])
def test_wheel_over_an_unfocused_editor_changes_nothing(app, config, name):
    import cfgflash as ui

    param = config.get(name)
    if param is None:
        pytest.skip("%s not in this config.h" % name)

    # A parked widget to hold focus: showing a window focuses its first child,
    # which would otherwise make the editor legitimately wheel-sensitive.
    host = QWidget()
    layout = QVBoxLayout(host)
    parking = QLineEdit()
    layout.addWidget(parking)
    row = ui.make_editor(param, lambda *_: None)
    layout.addWidget(row.editor)
    host.show()
    app.processEvents()
    parking.setFocus()
    app.processEvents()

    before = row.get()
    for _ in range(3):
        _wheel(app, _inner(row.editor))
    assert row.get() == before, "%s was edited by a wheel it never owned" % name
    host.close()


def test_wheel_still_works_once_the_control_is_focused(app, config):
    """The guard must not make the editors unusable, only unsurprising."""
    import cfgflash as ui

    param = config.get("AUX_SERVO_FUNCTION")
    if param is None:
        pytest.skip("AUX_SERVO_FUNCTION not in this config.h")

    host = QWidget()
    layout = QVBoxLayout(host)
    row = ui.make_editor(param, lambda *_: None)
    layout.addWidget(row.editor)
    host.show()
    app.processEvents()

    control = _inner(row.editor)
    control.setFocus(Qt.MouseFocusReason)
    app.processEvents()
    assert control.hasFocus()

    before = row.get()
    _wheel(app, control)
    assert row.get() != before
    host.close()
