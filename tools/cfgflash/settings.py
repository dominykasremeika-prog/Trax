"""Persistent settings and tool discovery.

Everything CFG-FLASH remembers between runs lives in one JSON file under
.cfgflash/. Two things are deliberately absent from it: the FULL ERASE flag,
which resets to off on every launch so a mass erase is always a fresh decision,
and anything that could be rediscovered cheaply.

Tool discovery is here rather than in the modules that call the tools, because
both STM32_Programmer_CLI and the PlatformIO executable are found the same way
-- look on PATH, then in the handful of places their installers actually use,
then fall back to asking -- and the answer for both is cached in the same file.
"""

from __future__ import annotations

import json
import os
import shutil
import sys
from pathlib import Path

APP_DIR = Path(__file__).resolve().parent

DEFAULTS = {
    "language": "en",
    "programmer_path": "",
    "pio_path": "",
    # Which tool writes the firmware. "" means decide at run time: use
    # STM32CubeProgrammer if its CLI can be found, otherwise PlatformIO. See
    # BACKEND_* below and resolve_flash_backend().
    "flash_backend": "",
    "build_env": "",
    "build_command": "",
    "probe_serial": "",
    "poll_interval_s": 2.0,
    "show_graphs": True,
    "simulate": False,
    "window_geometry": "",
}

# The two ways this project can be written to silicon.
#
#   BACKEND_CUBE  STM32CubeProgrammer's CLI. Reports the probe, the target's
#                 device ID and its flash size, which is what the board status
#                 panel shows and what the MCU-match and size checks need. It
#                 is a separate download from ST.
#   BACKEND_PIO   `pio run -t upload`, which drives the openocd that ships
#                 with PlatformIO using the upload_protocol already set in
#                 platformio.ini. Nothing extra to install -- if the project
#                 builds, this can flash it -- but openocd does not report the
#                 target the way CubeProgrammer does, so the status panel
#                 stays blank and the pre-flash checks are openocd's own.
BACKEND_CUBE = "cubeprogrammer"
BACKEND_PIO = "platformio"
FLASH_BACKENDS = [BACKEND_CUBE, BACKEND_PIO]


def resolve_flash_backend(saved: str, programmer_path: str) -> str:
    """Which backend to actually use.

    An explicit choice is honoured even when the tool behind it is missing, so
    that a wrong setting reports itself rather than silently flashing by some
    other route than the one that was asked for.
    """
    if saved in FLASH_BACKENDS:
        return saved
    return BACKEND_CUBE if programmer_path else BACKEND_PIO


# STM32CubeProgrammer's own installers put the CLI in exactly these places.
_WINDOWS_PROGRAMMER_DIRS = [
    r"C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin",
    r"C:\Program Files (x86)\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin",
    r"C:\ST\STM32CubeProgrammer\bin",
    r"C:\Program Files\STMicroelectronics\STM32CubeProgrammer\bin",
]

_LINUX_PROGRAMMER_DIRS = [
    "/opt/stm32cubeprog/bin",
    "/opt/STMicroelectronics/STM32CubeProgrammer/bin",
    "/usr/local/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin",
    "/usr/local/stm32cubeprog/bin",
]


def project_root() -> Path:
    """The firmware project directory: two levels above tools/cfgflash."""
    return APP_DIR.parent.parent


def state_dir() -> Path:
    d = project_root() / ".cfgflash"
    d.mkdir(parents=True, exist_ok=True)
    return d


def backups_dir() -> Path:
    d = state_dir() / "backups"
    d.mkdir(parents=True, exist_ok=True)
    return d


def presets_dir() -> Path:
    d = state_dir() / "presets"
    d.mkdir(parents=True, exist_ok=True)
    return d


def settings_path() -> Path:
    return state_dir() / "settings.json"


def config_header_path() -> Path:
    return project_root() / "include" / "config.h"


def platformio_ini_path() -> Path:
    return project_root() / "platformio.ini"


# --------------------------------------------------------------------------


class Settings:
    def __init__(self, data: dict | None = None):
        self.data = dict(DEFAULTS)
        if data:
            self.data.update({k: v for k, v in data.items() if k in DEFAULTS})
        # Never persisted: a mass erase must be re-armed every session.
        self.full_erase = False

    @classmethod
    def load(cls) -> "Settings":
        path = settings_path()
        if path.exists():
            try:
                return cls(json.loads(path.read_text(encoding="utf-8")))
            except (OSError, ValueError):
                pass
        return cls()

    def save(self) -> None:
        try:
            settings_path().write_text(
                json.dumps(self.data, indent=2) + "\n", encoding="utf-8"
            )
        except OSError:
            pass

    def __getitem__(self, key):
        return self.data.get(key, DEFAULTS.get(key))

    def __setitem__(self, key, value):
        self.data[key] = value

    def get(self, key, default=None):
        return self.data.get(key, default)


# --------------------------------------------------------------------------
# Discovery
# --------------------------------------------------------------------------


def _executable_names(base: str) -> list[str]:
    return [base + ".exe", base] if os.name == "nt" else [base]


def find_programmer(saved: str = "") -> str:
    """Locate STM32_Programmer_CLI, or return '' so the GUI can ask.

    Not installed on every machine, and its installer does not put it on PATH,
    so the search covers the real install locations before giving up.
    """
    if saved and Path(saved).exists():
        return saved

    for name in _executable_names("STM32_Programmer_CLI"):
        found = shutil.which(name)
        if found:
            return found

    dirs = _WINDOWS_PROGRAMMER_DIRS if os.name == "nt" else _LINUX_PROGRAMMER_DIRS
    for d in dirs:
        for name in _executable_names("STM32_Programmer_CLI"):
            candidate = Path(d) / name
            if candidate.exists():
                return str(candidate)

    if os.name != "nt":
        home = Path.home()
        for pattern in ("STM32CubeProgrammer/bin", "st/stm32cubeprog*/bin"):
            for candidate in home.glob(pattern + "/STM32_Programmer_CLI"):
                if candidate.exists():
                    return str(candidate)
    return ""


def find_pio(saved: str = "") -> str:
    """Locate the PlatformIO executable.

    PlatformIO installed through the VS Code extension -- which is how this
    project is built -- lives in a penv under ~/.platformio and is not on PATH,
    so that is checked explicitly.
    """
    if saved and Path(saved).exists():
        return saved

    for name in ("pio", "platformio"):
        for candidate in _executable_names(name):
            found = shutil.which(candidate)
            if found:
                return found

    penv = Path.home() / ".platformio" / "penv"
    for rel in ("Scripts/pio.exe", "Scripts/platformio.exe", "bin/pio", "bin/platformio"):
        candidate = penv / rel
        if candidate.exists():
            return str(candidate)
    return ""


def default_build_command(pio_path: str, env: str) -> str:
    """The build command shown in settings and used by BUILD."""
    if not pio_path:
        return ""
    quoted = '"%s"' % pio_path if " " in pio_path else pio_path
    return "%s run -e %s" % (quoted, env) if env else "%s run" % quoted


def python_fallback_pio() -> str:
    """`python -m platformio`, for when no pio executable can be found."""
    return '"%s" -m platformio' % sys.executable
