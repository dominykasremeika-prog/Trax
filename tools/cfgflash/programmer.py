"""Every STM32_Programmer_CLI invocation, and the parsing of its output.

Keeping all of it behind one module is what makes the two safety rules
enforceable rather than merely documented:

  * Option bytes are never touched. An -ob argument cannot leave this module,
    because build_argv rejects it before a process is ever spawned. Setting RDP
    to level 2 is irreversible in silicon -- the chip can never be reprogrammed
    or debugged again -- so this is a hard error, not a warning.
  * Mass erase happens only when explicitly asked for. `-e all` is emitted only
    when the caller passes full_erase=True, which the GUI wires to a checkbox
    that resets to off on every launch.

The parsers are separated from the process calls so they can be tested against
recorded output without a probe attached, which is also what SIMULATE mode
replays.
"""

from __future__ import annotations

import os
import re
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

FIXTURES = Path(__file__).resolve().parent / "tests" / "fixtures"

# STATE values shown in the status panel.
STATE_NO_PROBE = "NO PROBE"
STATE_NO_TARGET = "NO TARGET"
STATE_CONNECTED = "CONNECTED"
STATE_BUSY = "BUSY"
STATE_ERROR = "ERROR"


class OptionByteError(RuntimeError):
    """Raised if anything ever tries to read or write option bytes."""


class ProgrammerNotFound(RuntimeError):
    """Raised when STM32_Programmer_CLI has not been located."""


_FORBIDDEN = re.compile(r"^-{1,2}(ob|optionbytes)\b", re.IGNORECASE)


# --------------------------------------------------------------------------
# Data
# --------------------------------------------------------------------------


@dataclass
class Probe:
    index: int = 0
    serial: str = ""
    firmware: str = ""

    @property
    def label(self) -> str:
        return "%s  %s" % (self.serial, self.firmware) if self.firmware else self.serial


@dataclass
class Target:
    device_name: str = ""
    device_id: str = ""
    flash_size: str = ""
    board: str = ""
    voltage: str = ""
    cpu: str = ""
    revision: str = ""
    connected: bool = False
    error: str = ""

    def flash_bytes(self) -> int | None:
        m = re.match(r"\s*(\d+)\s*([KMk]?)B", self.flash_size or "")
        if not m:
            return None
        n = int(m.group(1))
        unit = m.group(2).upper()
        return n * (1024 if unit == "K" else 1024 * 1024 if unit == "M" else 1)


@dataclass
class Status:
    state: str = STATE_NO_PROBE
    probes: list[Probe] = field(default_factory=list)
    selected: Probe | None = None
    target: Target = field(default_factory=Target)
    message: str = ""
    mcu_warning: str = ""


# --------------------------------------------------------------------------
# Parsing
# --------------------------------------------------------------------------


def parse_probe_list(text: str) -> list[Probe]:
    """Probes out of `STM32_Programmer_CLI -l st-link`.

    The listing repeats `ST-Link Probe N:` then indented SN/FW lines. A probe
    with no serial number is dropped: it cannot be addressed with sn=.
    """
    probes: list[Probe] = []
    current: Probe | None = None

    for line in text.splitlines():
        stripped = line.strip()

        m = re.match(r"ST-Link\s+Probe\s+(\d+)\s*:?", stripped, re.IGNORECASE)
        if m:
            if current and current.serial:
                probes.append(current)
            current = Probe(index=int(m.group(1)))
            continue

        m = re.match(r"ST-LINK\s+SN\s*:\s*(\S+)", stripped, re.IGNORECASE)
        if m:
            if current is None:
                current = Probe(index=len(probes))
            current.serial = m.group(1)
            continue

        m = re.match(r"ST-LINK\s+FW\s*:\s*(\S+)", stripped, re.IGNORECASE)
        if m:
            if current is None:
                current = Probe(index=len(probes))
            current.firmware = m.group(1)
            continue

    if current and current.serial:
        probes.append(current)

    for i, probe in enumerate(probes):
        probe.index = i
    return probes


_TARGET_FIELDS = {
    "device_name": r"Device\s+name\s*:\s*(.+?)\s*$",
    "device_id": r"Device\s+ID\s*:\s*(\S+)",
    "flash_size": r"Flash\s+size\s*:\s*(.+?)\s*$",
    "board": r"Board\s*:\s*(.+?)\s*$",
    "voltage": r"Voltage\s*:\s*(\S+)",
    "cpu": r"Device\s+CPU\s*:\s*(.+?)\s*$",
    "revision": r"Revision\s+ID\s*:\s*(.+?)\s*$",
}


def parse_target(text: str) -> Target:
    """Device details out of a `-c port=SWD` connect."""
    target = Target()
    for attr, pattern in _TARGET_FIELDS.items():
        m = re.search(pattern, text, re.IGNORECASE | re.MULTILINE)
        if m:
            value = m.group(1).strip()
            if value and value not in ("--", "---"):
                setattr(target, attr, value)

    lowered = text.lower()
    failed = (
        "no stm32 target found" in lowered
        or "not connected" in lowered
        or "cannot connect" in lowered
        or "error: no debug probe detected" in lowered
    )
    target.connected = bool(target.device_id) and not failed

    if not target.connected:
        for line in text.splitlines():
            if line.strip().lower().startswith("error"):
                target.error = line.strip()
                break
        if not target.error and failed:
            target.error = "no target found"
    return target


def parse_progress(chunk: str) -> int | None:
    """The most recent percentage in a block of CLI output.

    The download bar redraws in place, so a chunk can hold several updates;
    the last one is the current state.
    """
    matches = re.findall(r"(\d{1,3})\s*%", chunk)
    if not matches:
        return None
    value = int(matches[-1])
    return max(0, min(100, value))


def is_stlink_lost(text: str) -> bool:
    """Whether output indicates the probe vanished, e.g. unplugged mid-flash."""
    lowered = text.lower()
    return any(
        marker in lowered
        for marker in (
            "st-link error",
            "stlink: error",
            "no debug probe detected",
            "st-link device is not connected",
            "unable to connect to device",
            "communication with st-link failed",
            "device not connected",
            "usb error",
        )
    )


# --------------------------------------------------------------------------
# MCU cross-check
# --------------------------------------------------------------------------

# An F103C8 does not report its part number: CubeProgrammer says
# "STM32F101/F102/F103 Medium-density", ID 0x410. So the check is by family
# token and device ID, never by string equality with the project's MCU.
_KNOWN_IDS = {
    "0x410": ["F101", "F102", "F103", "F105", "F107"],
    "0x412": ["F101", "F102", "F103"],
    "0x414": ["F101", "F103"],
    "0x418": ["F105", "F107"],
    "0x420": ["F100"],
    "0x428": ["F100"],
    "0x430": ["F101", "F103"],
}


def family_token(text: str) -> str:
    """The F103-style family token in an MCU string, if there is one.

    Three digits where they exist -- STM32F103C8T6 is an F103, not an F10 --
    falling back to two for the older two-digit part names.
    """
    m = re.search(r"STM32([A-Z]\d{2,3})", (text or "").upper())
    return m.group(1) if m else ""


def check_mcu_match(project_mcu: str, target: Target) -> str:
    """Warn if the attached chip is not the one the project targets.

    Returns an empty string when consistent, or a message for the amber
    warning line. Deliberately lenient: it only speaks up when the family
    genuinely disagrees, because a false alarm on every connect would train
    the user to ignore it.
    """
    if not project_mcu or not target.connected:
        return ""

    want = family_token(project_mcu)
    if not want:
        return ""

    reported = (target.device_name or "").upper()
    got_tokens = re.findall(r"F\d{2,3}", reported)

    if got_tokens and want not in got_tokens:
        dev_id = (target.device_id or "").lower()
        if dev_id in _KNOWN_IDS and want in _KNOWN_IDS[dev_id]:
            return ""
        return "target reports %s, project targets %s" % (
            target.device_name or target.device_id, project_mcu)

    if not got_tokens:
        dev_id = (target.device_id or "").lower()
        if dev_id in _KNOWN_IDS and want not in _KNOWN_IDS[dev_id]:
            return "device ID %s is not a %s" % (target.device_id, want)
    return ""


def check_flash_fits(firmware_bytes: int, target: Target, board_max: int = 0) -> str:
    """Warn if the firmware is larger than the flash it is going into."""
    size = target.flash_bytes() or board_max
    if not size or not firmware_bytes:
        return ""
    if firmware_bytes > size:
        return "firmware is %d bytes, flash is %d bytes" % (firmware_bytes, size)
    return ""


# --------------------------------------------------------------------------
# Command construction
# --------------------------------------------------------------------------


def build_argv(exe: str, *args: str) -> list[str]:
    """Assemble an argv, refusing anything that touches option bytes.

    Every call in this module goes through here. That is the whole point: the
    -ob guard cannot be bypassed by adding a new code path later, because
    there is no other way to spawn the CLI.
    """
    if not exe:
        raise ProgrammerNotFound("STM32_Programmer_CLI has not been located")
    argv = [exe]
    for arg in args:
        text = str(arg)
        if _FORBIDDEN.match(text.strip()):
            raise OptionByteError(
                "refusing to run '%s': CFG-FLASH never reads or writes option "
                "bytes, because setting RDP level 2 permanently bricks the chip"
                % text
            )
        argv.append(text)
    return argv


def connect_args(serial: str = "", mode: str = "UR") -> list[str]:
    args = ["port=SWD"]
    if serial:
        args.append("sn=%s" % serial)
    if mode:
        args.append("mode=%s" % mode)
    return args


def flash_argv(
    exe: str,
    firmware: str,
    serial: str = "",
    full_erase: bool = False,
    verify: bool = True,
    reset: bool = True,
    address: str = "",
) -> list[str]:
    """The write command.

    `-e all` appears only when full_erase is True. A .bin needs the flash base
    address; a .elf carries its own addresses and must not be given one.
    """
    args = ["-c"] + connect_args(serial)
    if full_erase:
        args += ["-e", "all"]
    args.append("-w")
    args.append(firmware)
    if address and Path(firmware).suffix.lower() == ".bin":
        args.append(address)
    if verify:
        args.append("-v")
    if reset:
        args.append("-rst")
    return build_argv(exe, *args)


# --------------------------------------------------------------------------
# Running
# --------------------------------------------------------------------------


def _no_window_kwargs() -> dict:
    """Keep console windows from flashing up on Windows."""
    if os.name != "nt":
        return {}
    startupinfo = subprocess.STARTUPINFO()
    startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    return {
        "startupinfo": startupinfo,
        "creationflags": getattr(subprocess, "CREATE_NO_WINDOW", 0),
    }


def run_cli(exe: str, *args: str, timeout: float = 30.0) -> tuple[int, str]:
    """Run a short CLI command and return (returncode, merged output)."""
    argv = build_argv(exe, *args)
    try:
        result = subprocess.run(
            argv,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            **_no_window_kwargs(),
        )
    except subprocess.TimeoutExpired:
        return 1, "timed out after %.0fs" % timeout
    except FileNotFoundError:
        raise ProgrammerNotFound("cannot execute %s" % exe)
    except OSError as exc:
        return 1, str(exc)
    return result.returncode, (result.stdout or "") + (result.stderr or "")


class Programmer:
    """Stateless-ish facade over the CLI, plus a fixture-replay mode."""

    def __init__(self, exe: str = "", simulate: bool = False):
        self.exe = exe
        self.simulate = simulate

    # ---- simulate ----

    def _fixture(self, name: str) -> str:
        path = FIXTURES / name
        try:
            return path.read_text(encoding="utf-8")
        except OSError:
            return ""

    # ---- queries ----

    def list_probes(self) -> tuple[list[Probe], str]:
        if self.simulate:
            return parse_probe_list(self._fixture("list_two_probes.txt")), ""
        if not self.exe:
            raise ProgrammerNotFound("STM32_Programmer_CLI has not been located")
        code, output = run_cli(self.exe, "-l", "st-link", timeout=25.0)
        probes = parse_probe_list(output)
        if not probes and code != 0 and "timed out" in output:
            return [], output.strip()
        return probes, ""

    def connect(self, serial: str = "") -> Target:
        """Connect and read the device out.

        mode=UR (connect under reset) is tried first because it works on a
        target whose firmware disables SWD pins or sleeps immediately;
        HOTPLUG is the fallback for wiring with no NRST connection.
        """
        if self.simulate:
            return parse_target(self._fixture("connect_f103.txt"))
        if not self.exe:
            raise ProgrammerNotFound("STM32_Programmer_CLI has not been located")

        code, output = run_cli(self.exe, "-c", *connect_args(serial, "UR"), timeout=25.0)
        target = parse_target(output)
        if target.connected:
            return target

        code, output = run_cli(
            self.exe, "-c", *connect_args(serial, "HOTPLUG"), timeout=25.0
        )
        fallback = parse_target(output)
        if fallback.connected:
            return fallback

        fallback.error = fallback.error or target.error or "could not connect"
        return fallback

    def poll(self, preferred_serial: str = "", project_mcu: str = "") -> Status:
        """One detection cycle: probes, then the target behind the chosen one."""
        status = Status()
        try:
            probes, message = self.list_probes()
        except ProgrammerNotFound as exc:
            status.state = STATE_ERROR
            status.message = str(exc)
            return status

        status.probes = probes
        if message:
            status.state = STATE_ERROR
            status.message = message
            return status
        if not probes:
            status.state = STATE_NO_PROBE
            return status

        chosen = next((p for p in probes if p.serial == preferred_serial), probes[0])
        status.selected = chosen

        target = self.connect(chosen.serial)
        status.target = target
        if target.connected:
            status.state = STATE_CONNECTED
            status.mcu_warning = check_mcu_match(project_mcu, target)
        else:
            status.state = STATE_NO_TARGET
            status.message = target.error
        return status
