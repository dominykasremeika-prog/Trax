"""First-run setup: find a usable Python, build a private venv, install deps.

The point of this module is that CFG-FLASH can be copied to a bare machine as a
folder and started by double-clicking a launcher, with no instructions about
interpreters or pip. It finds a Python new enough to run the tool, creates a
venv under .cfgflash/venv, installs the pinned requirements into it, and
re-executes the app with that interpreter. Second and later runs find the venv
already there and skip straight to launching.

This is the one part of CFG-FLASH that touches the network, and only on a first
run or when requirements change: it shells out to pip, which downloads from
PyPI. The application itself -- parser, programmer, builder, GUI -- opens no
sockets at all, which the locality test enforces by excluding this file and
nothing else.

Nothing here is implicit. The user is told what will be installed and where,
and asked, unless --yes is passed or a non-interactive launcher supplies it.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

# PySide6 6.7.2 is the pinned version, but it publishes cp39-cp312 wheels only.
# On a newer interpreter pip has to be allowed a newer PySide6, which is why
# requirements.txt carries environment markers rather than one flat pin.
MIN_PYTHON = (3, 11)
PREFERRED_PYTHON = (3, 12)

HERE = Path(__file__).resolve().parent
REQUIREMENTS = HERE / "requirements.txt"


def project_root() -> Path:
    """The firmware project directory, i.e. two levels above tools/cfgflash."""
    return HERE.parent.parent


def state_dir() -> Path:
    return project_root() / ".cfgflash"


def venv_dir() -> Path:
    return state_dir() / "venv"


def venv_python(venv: Path | None = None) -> Path:
    venv = venv or venv_dir()
    if os.name == "nt":
        return venv / "Scripts" / "python.exe"
    return venv / "bin" / "python"


# --------------------------------------------------------------------------
# Dependency check
# --------------------------------------------------------------------------


def dependencies_present() -> bool:
    try:
        import PySide6  # noqa: F401
        from PySide6 import QtWidgets  # noqa: F401
    except Exception:
        return False
    return True


def interpreter_ok(version: tuple[int, int] | None = None) -> bool:
    version = version or sys.version_info[:2]
    return version >= MIN_PYTHON


def has_pip(python: Path | str) -> bool:
    try:
        r = subprocess.run(
            [str(python), "-m", "pip", "--version"],
            capture_output=True, text=True, timeout=60,
        )
        return r.returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


# --------------------------------------------------------------------------
# Finding an interpreter
# --------------------------------------------------------------------------


def _probe(python: Path | str) -> tuple[int, int] | None:
    try:
        r = subprocess.run(
            [str(python), "-c",
             "import sys;print('%d.%d' % sys.version_info[:2])"],
            capture_output=True, text=True, timeout=60,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if r.returncode != 0:
        return None
    try:
        major, minor = r.stdout.strip().split(".")
        return (int(major), int(minor))
    except ValueError:
        return None


def candidate_interpreters() -> list[tuple[Path, tuple[int, int]]]:
    """Every Python on this machine that could host CFG-FLASH.

    Ordered best-first: closest to the preferred version wins, because that is
    the one whose PySide6 wheels are pinned rather than floated.
    """
    seen: set[str] = set()
    found: list[tuple[Path, tuple[int, int]]] = []

    def consider(path):
        if not path:
            return
        p = Path(path)
        key = str(p).lower()
        if key in seen:
            return
        seen.add(key)
        if not p.exists():
            return
        version = _probe(p)
        if version and interpreter_ok(version) and has_pip(p):
            found.append((p, version))

    consider(sys.executable)

    # The Windows py launcher knows about installs that are not on PATH.
    if os.name == "nt":
        try:
            r = subprocess.run(["py", "-0p"], capture_output=True, text=True, timeout=60)
            for line in r.stdout.splitlines():
                line = line.strip()
                if ":" in line and ".exe" in line.lower():
                    line = line.split(None, 1)[-1]
                token = line.strip().strip("*").strip()
                if token.lower().endswith("python.exe"):
                    consider(token)
        except (OSError, subprocess.SubprocessError):
            pass

    for name in ("python3.12", "python3.11", "python3.13", "python3", "python"):
        consider(shutil.which(name))

    if os.name == "nt":
        base = Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Python"
        if base.is_dir():
            for child in sorted(base.iterdir(), reverse=True):
                consider(child / "python.exe")
        base2 = Path(os.environ.get("LOCALAPPDATA", "")) / "Python"
        if base2.is_dir():
            for child in sorted(base2.iterdir(), reverse=True):
                consider(child / "python.exe")

    def rank(item):
        _, version = item
        return (abs(version[1] - PREFERRED_PYTHON[1]), -version[1])

    found.sort(key=rank)
    return found


def best_interpreter() -> Path | None:
    candidates = candidate_interpreters()
    return candidates[0][0] if candidates else None


# --------------------------------------------------------------------------
# Setup
# --------------------------------------------------------------------------


def _log(message: str) -> None:
    print(message, flush=True)


def _run_streaming(argv: list[str]) -> int:
    _log("    > " + " ".join(str(a) for a in argv))
    try:
        proc = subprocess.Popen(
            argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace",
        )
    except OSError as exc:
        _log("    ! %s" % exc)
        return 1
    assert proc.stdout is not None
    for line in proc.stdout:
        _log("    | " + line.rstrip())
    proc.wait()
    return proc.returncode


def create_environment(assume_yes: bool = False, python: Path | None = None) -> Path | None:
    """Build .cfgflash/venv and install requirements into it.

    Returns the venv's interpreter, or None if the user declined or it failed.
    """
    interpreter = python or best_interpreter()
    if interpreter is None:
        _log("")
        _log("  CFG-FLASH needs Python %d.%d or newer, with pip." % MIN_PYTHON)
        _log("  None of the Python installations on this machine qualify.")
        _log("")
        found = []
        for name in ("python", "python3", "py"):
            which = shutil.which(name)
            if which:
                version = _probe(which)
                found.append("    %s  %s" % (
                    which, "%d.%d" % version if version else "unknown"))
        if found:
            _log("  Found, but not usable:")
            for line in found:
                _log(line)
            _log("")
        _log("  Install Python 3.12 from https://www.python.org/downloads/")
        _log("  (tick 'Add python.exe to PATH'), then start CFG-FLASH again.")
        _log("")
        return None

    version = _probe(interpreter) or (0, 0)
    target = venv_dir()

    _log("")
    _log("  CFG-FLASH first-run setup")
    _log("  " + "-" * 52)
    _log("  Interpreter : %s (Python %d.%d)" % (interpreter, *version))
    _log("  Virtualenv  : %s" % target)
    _log("  Installing  : %s" % _requirements_summary())
    _log("")
    _log("  This downloads packages from PyPI. It happens once; after this")
    _log("  CFG-FLASH runs entirely offline.")
    _log("")

    if not assume_yes:
        if not sys.stdin or not sys.stdin.isatty():
            _log("  Non-interactive: re-run with --yes to allow setup.")
            return None
        try:
            answer = input("  Proceed? [Y/n] ").strip().lower()
        except (EOFError, KeyboardInterrupt):
            _log("")
            return None
        if answer not in ("", "y", "yes"):
            _log("  Cancelled.")
            return None
        _log("")

    if target.exists() and not venv_python(target).exists():
        shutil.rmtree(target, ignore_errors=True)

    if not venv_python(target).exists():
        _log("  [1/2] Creating virtual environment...")
        target.parent.mkdir(parents=True, exist_ok=True)
        if _run_streaming([str(interpreter), "-m", "venv", str(target)]) != 0:
            _log("  ! Could not create the virtual environment.")
            return None
    else:
        _log("  [1/2] Virtual environment already present.")

    py = venv_python(target)
    _log("  [2/2] Installing dependencies...")
    _run_streaming([str(py), "-m", "pip", "install", "--upgrade", "pip", "--quiet"])
    if _run_streaming([str(py), "-m", "pip", "install", "-r", str(REQUIREMENTS)]) != 0:
        _log("")
        _log("  ! Dependency installation failed.")
        _log("  ! Check the network connection, then start CFG-FLASH again.")
        return None

    _log("")
    _log("  Setup complete.")
    _log("")
    return py


def _requirements_summary() -> str:
    try:
        lines = [
            ln.strip() for ln in REQUIREMENTS.read_text(encoding="utf-8").splitlines()
            if ln.strip() and not ln.strip().startswith("#")
        ]
    except OSError:
        return "PySide6, pytest"
    names = []
    for line in lines:
        name = line.split(";")[0].strip()
        if name and name not in names:
            names.append(name)
    return ", ".join(names)


def ensure_ready(argv: list[str], assume_yes: bool = False) -> None:
    """Guarantee PySide6 is importable, re-executing under the venv if needed.

    Returns normally when the current interpreter can already run the app. If a
    venv had to be built, this never returns -- it replaces the process.
    """
    if dependencies_present() and interpreter_ok():
        return

    existing = venv_python()
    if existing.exists():
        _relaunch(existing, argv)

    py = create_environment(assume_yes=assume_yes)
    if py is None:
        sys.exit(1)
    _relaunch(py, argv)


def _relaunch(python: Path, argv: list[str]) -> None:
    """Hand over to the venv interpreter, guarding against a re-exec loop."""
    if os.environ.get("CFGFLASH_BOOTSTRAPPED") == "1":
        _log("  ! Dependencies are still missing after setup.")
        _log("  ! Delete %s and try again." % venv_dir())
        sys.exit(1)

    env = dict(os.environ, CFGFLASH_BOOTSTRAPPED="1")
    entry = str(HERE / "cfgflash.py")
    cmd = [str(python), entry] + list(argv)
    try:
        proc = subprocess.run(cmd, env=env)
    except OSError as exc:
        _log("  ! Could not start CFG-FLASH: %s" % exc)
        sys.exit(1)
    sys.exit(proc.returncode)
