"""Tests for STM32_Programmer_CLI output parsing and command construction.

These run against recorded CLI output, so they work with no probe attached --
which is also how SIMULATE mode feeds the GUI.

The two safety tests at the end are the important ones. Option bytes must be
unreachable from any code path, and a mass erase must never appear in an argv
that did not explicitly ask for one.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

APP_DIR = Path(__file__).resolve().parent.parent
if str(APP_DIR) not in sys.path:
    sys.path.insert(0, str(APP_DIR))

import programmer as prog  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"


def fixture(name: str) -> str:
    return (FIXTURES / name).read_text(encoding="utf-8")


# --------------------------------------------------------------------------
# Probe listing
# --------------------------------------------------------------------------


def test_no_probes():
    assert prog.parse_probe_list(fixture("list_no_probe.txt")) == []


def test_one_probe():
    probes = prog.parse_probe_list(fixture("list_one_probe.txt"))
    assert len(probes) == 1
    assert probes[0].serial == "066BFF485550755187121723"
    assert probes[0].firmware == "V2J37S7"
    assert probes[0].index == 0


def test_two_probes_are_distinguished_by_serial():
    probes = prog.parse_probe_list(fixture("list_two_probes.txt"))
    assert len(probes) == 2
    assert [p.serial for p in probes] == [
        "066BFF485550755187121723", "0670FF383333434B43215437"]
    assert [p.firmware for p in probes] == ["V2J37S7", "V2J39S7"]
    assert probes[1].label.startswith("0670FF")


def test_probe_list_survives_empty_output():
    assert prog.parse_probe_list("") == []


# --------------------------------------------------------------------------
# Connect
# --------------------------------------------------------------------------


def test_connect_f103_parses_every_field():
    target = prog.parse_target(fixture("connect_f103.txt"))
    assert target.connected
    assert target.device_name == "STM32F101/F102/F103 Medium-density"
    assert target.device_id == "0x410"
    assert target.flash_size == "64 KBytes"
    assert target.voltage == "3.25V"
    assert target.cpu == "Cortex-M3"
    assert target.revision == "Rev X"
    assert target.flash_bytes() == 65536


def test_connect_ignores_placeholder_board():
    """Board reads '--' on a bare Blue Pill; that is not a board name."""
    target = prog.parse_target(fixture("connect_f103.txt"))
    assert target.board == ""


def test_connect_reads_real_board_name():
    target = prog.parse_target(fixture("connect_f407.txt"))
    assert target.board == "NUCLEO-F407ZG"
    assert target.flash_bytes() == 1024 * 1024


def test_connect_failure_is_not_connected():
    target = prog.parse_target(fixture("connect_no_target.txt"))
    assert not target.connected
    assert "No STM32 target found" in target.error


# --------------------------------------------------------------------------
# Progress and errors
# --------------------------------------------------------------------------


def test_progress_takes_the_latest_percentage():
    assert prog.parse_progress(fixture("flash_progress.txt")) == 100
    assert prog.parse_progress("[====      ]  25%") == 25
    assert prog.parse_progress("nothing here") is None


def test_progress_is_clamped():
    assert prog.parse_progress("[x] 250%") == 100


def test_stlink_loss_is_recognised():
    assert prog.is_stlink_lost(fixture("flash_stlink_lost.txt"))
    assert not prog.is_stlink_lost(fixture("flash_progress.txt"))


# --------------------------------------------------------------------------
# MCU cross-check
# --------------------------------------------------------------------------


def test_matching_f103_does_not_warn():
    """The chip reports a density class, never its part number."""
    target = prog.parse_target(fixture("connect_f103.txt"))
    assert prog.check_mcu_match("STM32F103C8T6", target) == ""
    assert prog.check_mcu_match("stm32f103c8t6", target) == ""


def test_mismatched_family_warns():
    target = prog.parse_target(fixture("connect_f407.txt"))
    warning = prog.check_mcu_match("STM32F103C8T6", target)
    assert warning
    assert "F407" in warning or "F405" in warning


def test_no_warning_without_a_connection():
    target = prog.parse_target(fixture("connect_no_target.txt"))
    assert prog.check_mcu_match("STM32F103C8T6", target) == ""


def test_family_token():
    assert prog.family_token("STM32F103C8T6") == "F103"
    assert prog.family_token("stm32f407zg") == "F407"
    assert prog.family_token("nonsense") == ""


def test_flash_fits_check():
    target = prog.parse_target(fixture("connect_f103.txt"))
    assert prog.check_flash_fits(54528, target) == ""
    warning = prog.check_flash_fits(70000, target)
    assert "70000" in warning


# --------------------------------------------------------------------------
# Safety: option bytes
# --------------------------------------------------------------------------


@pytest.mark.parametrize("bad", ["-ob", "-OB", "--optionbytes", "-ob rdp=0xBB"])
def test_option_byte_arguments_are_refused(bad):
    """RDP level 2 is irreversible, so this is a hard error, not a warning."""
    with pytest.raises(prog.OptionByteError):
        prog.build_argv("STM32_Programmer_CLI.exe", bad)


def test_option_bytes_refused_even_among_valid_args():
    with pytest.raises(prog.OptionByteError):
        prog.build_argv("cli.exe", "-c", "port=SWD", "-ob", "displ")


def test_ordinary_arguments_pass_through():
    argv = prog.build_argv("cli.exe", "-c", "port=SWD", "-w", "fw.elf", "-v")
    assert argv == ["cli.exe", "-c", "port=SWD", "-w", "fw.elf", "-v"]


def test_missing_executable_raises():
    with pytest.raises(prog.ProgrammerNotFound):
        prog.build_argv("", "-l", "st-link")


# --------------------------------------------------------------------------
# Safety: mass erase
# --------------------------------------------------------------------------


def test_flash_argv_has_no_mass_erase_by_default():
    argv = prog.flash_argv("cli.exe", "fw.elf", serial="ABC")
    assert "-e" not in argv
    assert "all" not in argv


def test_flash_argv_adds_mass_erase_only_when_requested():
    argv = prog.flash_argv("cli.exe", "fw.elf", serial="ABC", full_erase=True)
    assert argv.index("-e") + 1 == argv.index("all")
    assert argv.index("-e") < argv.index("-w")


def test_flash_argv_shape():
    argv = prog.flash_argv("cli.exe", "fw.elf", serial="ABC")
    assert argv[:2] == ["cli.exe", "-c"]
    assert "port=SWD" in argv
    assert "sn=ABC" in argv
    assert argv[argv.index("-w") + 1] == "fw.elf"
    assert "-v" in argv and "-rst" in argv


def test_elf_gets_no_address_but_bin_does():
    """A .elf carries its own addresses; giving it one would be wrong."""
    elf = prog.flash_argv("cli.exe", "fw.elf", address="0x08000000")
    assert "0x08000000" not in elf

    binary = prog.flash_argv("cli.exe", "fw.bin", address="0x08000000")
    assert binary[binary.index("-w") + 2] == "0x08000000"


def test_connect_args_omit_serial_when_absent():
    assert prog.connect_args() == ["port=SWD", "mode=UR"]
    assert prog.connect_args("ABC") == ["port=SWD", "sn=ABC", "mode=UR"]
    assert prog.connect_args("ABC", "HOTPLUG") == [
        "port=SWD", "sn=ABC", "mode=HOTPLUG"]


# --------------------------------------------------------------------------
# Simulate mode
# --------------------------------------------------------------------------


def test_simulate_returns_probes_without_an_executable():
    sim = prog.Programmer(exe="", simulate=True)
    probes, message = sim.list_probes()
    assert len(probes) == 2 and message == ""


def test_simulate_poll_reaches_connected():
    sim = prog.Programmer(exe="", simulate=True)
    status = sim.poll(project_mcu="STM32F103C8T6")
    assert status.state == prog.STATE_CONNECTED
    assert status.target.device_id == "0x410"
    assert status.mcu_warning == ""


def test_real_mode_without_executable_raises():
    with pytest.raises(prog.ProgrammerNotFound):
        prog.Programmer(exe="", simulate=False).list_probes()


# --------------------------------------------------------------------------
# Flash backend selection
#
# STM32CubeProgrammer is a separate download from ST. PlatformIO is already
# present for anyone who can build the project, and uploads using the
# upload_protocol in platformio.ini, so it is the fallback rather than a
# dead FLASH button.
# --------------------------------------------------------------------------

import builder as _builder          # noqa: E402
import settings as _settings        # noqa: E402


def test_backend_defaults_to_cubeprogrammer_when_its_cli_is_present():
    assert _settings.resolve_flash_backend("", r"C:\ST\bin\STM32_Programmer_CLI.exe") \
        == _settings.BACKEND_CUBE


def test_backend_falls_back_to_platformio_when_it_is_not():
    assert _settings.resolve_flash_backend("", "") == _settings.BACKEND_PIO


def test_an_explicit_choice_is_honoured_even_if_that_tool_is_missing():
    """A wrong setting must report itself, not silently flash another way."""
    assert _settings.resolve_flash_backend(_settings.BACKEND_CUBE, "") \
        == _settings.BACKEND_CUBE
    assert _settings.resolve_flash_backend(
        _settings.BACKEND_PIO, r"C:\ST\bin\STM32_Programmer_CLI.exe") \
        == _settings.BACKEND_PIO


def test_an_unrecognised_saved_value_resolves_rather_than_breaking():
    assert _settings.resolve_flash_backend("nonsense", "") == _settings.BACKEND_PIO


def test_upload_argv_targets_the_selected_environment():
    argv = _builder.upload_argv(r"C:\pio\pio.exe", "F103_serial")
    assert argv == [r"C:\pio\pio.exe", "run", "-t", "upload", "-e", "F103_serial"]


def test_upload_argv_omits_the_environment_when_none_is_chosen():
    assert _builder.upload_argv("pio", "") == ["pio", "run", "-t", "upload"]


def test_upload_argv_is_empty_without_a_pio_executable():
    """Empty argv rather than a command that would run the wrong thing."""
    assert _builder.upload_argv("", "F103_serial") == []


def test_upload_argv_splits_a_python_module_invocation():
    """settings.python_fallback_pio() yields `"<python>" -m platformio`."""
    argv = _builder.upload_argv(r'"C:\Py\python.exe" -m platformio', "CC3D")
    assert argv == [r"C:\Py\python.exe", "-m", "platformio",
                    "run", "-t", "upload", "-e", "CC3D"]


def test_openocd_milestones_are_coloured():
    """A PlatformIO upload runs openocd, which a compiler-shaped classifier
    reads as unremarkable prose."""
    assert _builder.classify_line("** Verified OK **") == "success"
    assert _builder.classify_line("** Programming Finished **") == "success"
    assert _builder.classify_line("** Resetting Target **") == "success"
    assert _builder.classify_line("** Verify Failed **") == "error"
    assert _builder.classify_line("Error: open failed") == "error"
    assert _builder.classify_line("Error: unable to connect to the target") == "error"
    assert _builder.classify_line("Info : clock speed 1000 kHz") == ""
