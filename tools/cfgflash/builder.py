"""PlatformIO discovery, environment listing and firmware artifact locations.

This project builds with PlatformIO rather than make or CMake, and the pio
executable is not on PATH when PlatformIO was installed through the VS Code
extension -- it lives in a penv under ~/.platformio. Both facts are handled in
settings.find_pio; what remains here is reading platformio.ini for the build
environments, working out where the resulting firmware lands, and telling the
GUI which MCU the project expects so it can be compared against the chip that
is actually attached.

Process execution is not here. BUILD streams its output live, which the GUI
does with QProcess so the log fills as the compiler runs rather than arriving
in one lump at the end.
"""

from __future__ import annotations

import configparser
import json
import re
from dataclasses import dataclass
from pathlib import Path

# Flash base for every STM32. Only needed for a .bin; a .elf carries its own
# addresses, which is why the .elf is what CFG-FLASH flashes by default.
FLASH_BASE = "0x08000000"


@dataclass
class BuildTarget:
    env: str
    elf: Path
    bin: Path

    @property
    def artifact(self) -> Path:
        """The file to flash: the .elf, since it needs no address."""
        return self.elf

    def exists(self) -> bool:
        return self.elf.exists()

    def size(self) -> int:
        for candidate in (self.bin, self.elf):
            if candidate.exists():
                return candidate.stat().st_size
        return 0

    def mtime(self) -> float:
        return self.elf.stat().st_mtime if self.elf.exists() else 0.0


def read_environments(ini_path: Path) -> list[str]:
    """Build environment names from platformio.ini, in file order."""
    if not ini_path.exists():
        return []
    parser = configparser.ConfigParser(strict=False)
    try:
        parser.read(ini_path, encoding="utf-8")
    except (configparser.Error, OSError):
        # Fall back to a plain scan; a malformed ini should not stop the tool.
        try:
            text = ini_path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return []
        return re.findall(r"^\[env:([^\]]+)\]", text, re.MULTILINE)
    return [s.split(":", 1)[1] for s in parser.sections() if s.startswith("env:")]


def read_board(ini_path: Path, env: str = "") -> str:
    """The `board =` for an environment, following one level of `extends`."""
    if not ini_path.exists():
        return ""
    parser = configparser.ConfigParser(strict=False)
    try:
        parser.read(ini_path, encoding="utf-8")
    except (configparser.Error, OSError):
        return ""

    sections = ["env:%s" % env] if env else []
    sections += [s for s in parser.sections() if s.startswith("env:")]
    sections += [s for s in parser.sections() if not s.startswith("env:")]

    for section in sections:
        if not parser.has_section(section):
            continue
        if parser.has_option(section, "board"):
            return parser.get(section, "board").strip()
        if parser.has_option(section, "extends"):
            parent = parser.get(section, "extends").strip()
            if parser.has_section(parent) and parser.has_option(parent, "board"):
                return parser.get(parent, "board").strip()
    return ""


def board_mcu(board: str) -> tuple[str, int]:
    """(mcu, max_flash_bytes) for a PlatformIO board id.

    Read from the board JSON in the installed ststm32 platform when it is
    there; otherwise inferred from the board id, which for the generic boards
    embeds the part number (genericSTM32F103C8 -> STM32F103C8).
    """
    if not board:
        return "", 0

    for base in (Path.home() / ".platformio" / "platforms").glob("ststm32*"):
        candidate = base / "boards" / ("%s.json" % board)
        if candidate.exists():
            try:
                data = json.loads(candidate.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                break
            mcu = str(data.get("build", {}).get("mcu", "")).upper()
            max_size = int(data.get("upload", {}).get("maximum_size", 0) or 0)
            if mcu:
                return mcu, max_size
            break

    m = re.search(r"(STM32[A-Z]\d{3}[A-Z0-9]*)", board, re.IGNORECASE)
    return (m.group(1).upper() if m else ""), 0


def build_target(project_root: Path, env: str) -> BuildTarget:
    out = project_root / ".pio" / "build" / env
    return BuildTarget(env=env, elf=out / "firmware.elf", bin=out / "firmware.bin")


def upload_argv(pio_path: str, env: str) -> list[str]:
    """`pio run -e <env> -t upload`.

    PlatformIO picks the writer and its arguments from `upload_protocol` in
    platformio.ini -- stlink for this project, which means the openocd bundled
    with PlatformIO. That indirection is the point: the upload then happens
    exactly as it does from the editor, rather than by a second command line
    that has to be kept in step with the project's own.
    """
    if not pio_path:
        return []
    argv = normalise_argv(split_command(pio_path)) if " " in pio_path else [pio_path]
    argv = argv + ["run", "-t", "upload"]
    if env:
        argv += ["-e", env]
    return argv


def split_command(command: str) -> list[str]:
    """Split a saved build command into argv, honouring quoted paths."""
    import shlex

    if not command:
        return []
    try:
        return shlex.split(command, posix=False)
    except ValueError:
        return command.split()


def normalise_argv(argv: list[str]) -> list[str]:
    """Strip the surrounding quotes shlex leaves on Windows paths."""
    return [a[1:-1] if len(a) > 1 and a[0] == a[-1] == '"' else a for a in argv]


_ERROR_MARKERS = re.compile(
    r"(^|\s)(error|fatal error|undefined reference|multiple definition)\b",
    re.IGNORECASE,
)
_WARNING_MARKERS = re.compile(r"(^|\s)warning\b", re.IGNORECASE)

# openocd, which is what a PlatformIO upload actually runs, brackets its
# milestones in asterisks and says nothing a compiler would. Without these the
# whole upload logs in one colour and "** Verified OK **" reads no differently
# from a line of probe chatter.
_OPENOCD_OK = re.compile(
    r"\*\*\s*(Verified OK|Programming Finished|Resetting Target)\s*\*\*")
_OPENOCD_BAD = re.compile(
    r"\*\*\s*(Verify Failed|Programming Failed)\s*\*\*"
    r"|open failed|unable to connect|no device found|target not halted",
    re.IGNORECASE)


def classify_line(line: str) -> str:
    """'error' | 'warning' | 'success' | '' for colouring the log."""
    # openocd first: its failures are phrased in ways the generic markers
    # below do not catch, and "** Verified OK **" must not be read as prose
    # that merely happens to contain no error word.
    if _OPENOCD_BAD.search(line):
        return "error"
    if _OPENOCD_OK.search(line):
        return "success"
    if _ERROR_MARKERS.search(line):
        return "error"
    if _WARNING_MARKERS.search(line):
        return "warning"
    if re.search(r"\bSUCCESS\b|\[SUCCESS\]", line):
        return "success"
    if re.search(r"\bFAILED\b|\[FAILED\]", line):
        return "error"
    return ""
