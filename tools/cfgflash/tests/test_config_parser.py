"""Tests for the config.h parser and writer.

The headline test is round_trip_of_real_config_is_byte_identical: it takes the
firmware's actual 981-line config.h, parses it, writes it back with nothing
changed, and demands the bytes match. Everything else in CFG-FLASH rests on
that property, because a tool that quietly reformats the file it edits would be
worse than editing by hand.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

APP_DIR = Path(__file__).resolve().parent.parent
if str(APP_DIR) not in sys.path:
    sys.path.insert(0, str(APP_DIR))

import config_parser as cp  # noqa: E402

REAL_CONFIG = APP_DIR.parent.parent / "include" / "config.h"


# --------------------------------------------------------------------------
# Helpers
# --------------------------------------------------------------------------


def write(tmp_path: Path, text: str, name: str = "config.h") -> Path:
    path = tmp_path / name
    path.write_bytes(text.encode("utf-8"))
    return path


SAMPLE = """\
#pragma once

#include <stdint.h>

enum eMode { mIdle, mManual, mAuto };

// =====================================================================
// 1. FIRST SECTION
// =====================================================================

// How fast the motor turns.
constexpr uint32_t MOTOR_PWM_FREQ = 20000;
constexpr uint8_t SMALL_COUNT = 40;
constexpr int NEGATIVE_TRIM = -25;
constexpr uint8_t I2C_ADDR = 0x68;
constexpr float ALPHA = 0.98f;
constexpr float SIGN = +1.0f;
constexpr float WHOLE = 100.0f;
constexpr bool DEBUG_UART = true;
constexpr bool LEGACY_FLAG = 0;
constexpr eMode MODE = mAuto;
constexpr uint32_t TIMEOUT_MS = 30UL * 1000UL; // 30 seconds

// =====================================================================
// 2. SECOND SECTION
// =====================================================================

constexpr int CH1  = 1,  CH2  = 2,  CH3  = 3,  CH4  = 4;
constexpr int CH_NONE = 0;
constexpr int CH_THROTTLE = CH2;
constexpr uint32_t LINK_BAUD = CRSF_BAUDRATE_ELRS;
constexpr int OUTPUT_FAILSAFE[3] = {
    1500, 1500, 1500
    };

#if 0
constexpr int NEVER_SEEN = 99;
#endif

#define FUNCTION_LIKE(x) ((x) + 1)
#define PLAIN_MACRO 7
"""


# --------------------------------------------------------------------------
# Round trip
# --------------------------------------------------------------------------


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_round_trip_of_real_config_is_byte_identical(tmp_path):
    """The whole design rests on this: no change in, no change out."""
    original = REAL_CONFIG.read_bytes()
    target = tmp_path / "config.h"
    target.write_bytes(original)

    cfgfile = cp.ConfigFile.load(target)
    assert cfgfile.render().encode("utf-8") == original

    cfgfile.save(backup_dir=tmp_path / "backups")
    assert target.read_bytes() == original


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_real_config_line_endings_are_preserved(tmp_path):
    """config.h is LF; Windows must not rewrite it to CRLF on save."""
    original = REAL_CONFIG.read_bytes()
    assert b"\r\n" not in original, "fixture assumption: config.h is LF"

    target = tmp_path / "config.h"
    target.write_bytes(original)
    cfgfile = cp.ConfigFile.load(target)
    cfgfile.set_value("STEERING_CENTRE_US", 1540)
    cfgfile.save(backup_dir=tmp_path / "backups")

    assert b"\r\n" not in target.read_bytes()


def test_crlf_file_stays_crlf(tmp_path):
    """This repo has core.autocrlf=true, so config.h can arrive CRLF.

    Whatever the file uses, an edit must not convert the other 980 lines to
    the opposite convention and turn a one-value change into a whole-file
    diff.
    """
    crlf = SAMPLE.replace("\n", "\r\n").encode("utf-8")
    path = tmp_path / "config.h"
    path.write_bytes(crlf)

    cfgfile = cp.ConfigFile.load(path)
    assert cfgfile.render().encode("utf-8") == crlf     # untouched round trip

    cfgfile.set_value("MOTOR_PWM_FREQ", 25000)
    cfgfile.save(backup_dir=tmp_path / "backups")

    written = path.read_bytes()
    assert b"\r\n" in written
    assert written.count(b"\r\n") == crlf.count(b"\r\n")
    assert written.replace(b"\r\n", b"\n").count(b"\n") == \
        crlf.replace(b"\r\n", b"\n").count(b"\n")
    assert b"MOTOR_PWM_FREQ = 25000;" in written


def test_crlf_trailing_comment_has_no_carriage_return(tmp_path):
    """A CR left on the end of a description would show as a stray glyph."""
    text = "constexpr int GAIN = 5; // loop gain\n".replace("\n", "\r\n")
    path = tmp_path / "config.h"
    path.write_bytes(text.encode("utf-8"))

    cfgfile = cp.ConfigFile.load(path)
    param = cfgfile.get("GAIN")
    assert param.description == "loop gain"
    assert "\r" not in param.description
    assert "\r" not in param.raw_value


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_real_config_single_edit_changes_exactly_one_line(tmp_path):
    original = REAL_CONFIG.read_bytes()
    target = tmp_path / "config.h"
    target.write_bytes(original)

    cfgfile = cp.ConfigFile.load(target)
    cfgfile.set_value("STEERING_CENTRE_US", 1540)
    cfgfile.save(backup_dir=tmp_path / "backups")

    before = original.decode("utf-8").split("\n")
    after = target.read_bytes().decode("utf-8").split("\n")
    assert len(before) == len(after)
    differing = [i for i, (a, b) in enumerate(zip(before, after)) if a != b]
    assert len(differing) == 1
    assert "1540" in after[differing[0]]
    assert "STEERING_CENTRE_US" in after[differing[0]]


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_real_config_finds_expected_parameters(tmp_path):
    cfgfile = cp.ConfigFile.load(REAL_CONFIG)
    names = {p.name for p in cfgfile.parameters}

    # One per section, so a section that stops being parsed is caught rather
    # than silently dropping its settings out of the window. IMU_ADDR_MPU6050
    # was MPU6050_ADDR before the firmware gained a second supported sensor;
    # CONSOLE_IMU_VALUES, IMPACT_ENABLED and CFG_PADS_ENABLED came with the
    # impact trigger and the selector pads.
    for expected in ("RECEIVER_PROTOCOL", "STEERING_CENTRE_US", "THROTTLE_RAMP_MS",
                     "AUX_SERVO_FUNCTION", "IMU_ADDR_MPU6050", "ALARM_BOOT_DELAY_MS",
                     "CH_THROTTLE", "KNIFE_CUT_POS", "TELEMETRY_SLOT_LEN",
                     "CONSOLE_CHANNEL_VALUES", "CONSOLE_IMU_VALUES",
                     "IMPACT_ENABLED", "IMPACT_THRESHOLD_G", "CFG_PADS_ENABLED"):
        assert expected in names, expected

    assert len(cfgfile.parameters) >= 100
    assert len(cfgfile.groups) >= 10

    # Every enum type in the file must have been picked up, since the
    # comboboxes come from them. eConsoleChannels and eConsoleImuValues are
    # the console output selectors; eImuType selects the orientation sensor.
    assert "eAuxServoFunction" in cfgfile.enums
    assert cfgfile.enums["eAuxServoFunction"] == ["asfKnife", "asfFlip", "asfNone"]
    # rpAuto is the probe-at-boot option, not a wire format; it has to reach
    # the combo box or the selector cannot offer it.
    assert cfgfile.enums["eReceiverProtocol"] == [
        "rpCrsf", "rpSbus", "rpElrs", "rpAuto"]
    assert cfgfile.enums["eConsoleChannels"] == ["ccNone", "ccMapped", "ccAll"]
    assert cfgfile.enums["eConsoleImuValues"] == [
        "ivAngles", "ivAccel", "ivGyro", "ivAccelGyro", "ivAll"]
    assert cfgfile.enums["eImuType"] == ["imuMpu6050", "imuLsm6dsl"]


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_real_config_titled_dividers_become_subgroups(tmp_path):
    """"// --- Impact firing ---" names its settings; it is not their text.

    Before this, a titled rule did not end the comment block -- only a rule
    of bare dashes did -- so the heading was pulled into the description of
    the first setting under it, and the prose above the rule described the
    wrong setting entirely.
    """
    cfgfile = cp.ConfigFile.load(REAL_CONFIG)

    impact = cfgfile.get("IMPACT_ENABLED")
    assert impact.subgroup == "Impact firing"
    assert "---" not in impact.description
    assert not impact.description.startswith("Impact firing")

    arm = cfgfile.get("ARM_TIMER_MINUTES")
    assert arm.subgroup == "Boot lockout"
    # The unit comes from the name, which is the whole point of that name:
    # this setting used to be milliseconds with nothing saying so.
    assert arm.unit == "min"

    # A setting that sits under no rule has no subgroup, and keeps its own
    # opening sentence rather than borrowing the previous setting's.
    imu_values = cfgfile.get("CONSOLE_IMU_VALUES")
    assert imu_values.subgroup == ""
    assert imu_values.description.startswith("What the sensor readout consists of")


@pytest.mark.skipif(not REAL_CONFIG.exists(), reason="firmware config.h not present")
def test_real_config_groups_come_from_section_banners(tmp_path):
    cfgfile = cp.ConfigFile.load(REAL_CONFIG)
    groups = cfgfile.groups
    assert any("RECEIVER" in g for g in groups)
    assert any("THROTTLE" in g for g in groups)
    assert any("KNIFE" in g for g in groups)

    steering = cfgfile.get("STEERING_CENTRE_US")
    assert "STEERING" in steering.group


# --------------------------------------------------------------------------
# Types
# --------------------------------------------------------------------------


def test_int_round_trip(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("MOTOR_PWM_FREQ")
    assert param.kind == cp.KIND_INT
    assert param.python_value() == 20000
    cfgfile.set_value("MOTOR_PWM_FREQ", 25000)
    assert "constexpr uint32_t MOTOR_PWM_FREQ = 25000;" in cfgfile.render()


def test_negative_int(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert cfgfile.get("NEGATIVE_TRIM").python_value() == -25
    cfgfile.set_value("NEGATIVE_TRIM", -30)
    assert "NEGATIVE_TRIM = -30;" in cfgfile.render()


def test_hex_round_trip_keeps_prefix_and_width(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("I2C_ADDR")
    assert param.kind == cp.KIND_HEX
    assert param.python_value() == 0x68
    cfgfile.set_value("I2C_ADDR", 0x69)
    assert "I2C_ADDR = 0x69;" in cfgfile.render()


def test_float_keeps_f_suffix(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("ALPHA")
    assert param.kind == cp.KIND_FLOAT
    assert param.python_value() == pytest.approx(0.98)
    cfgfile.set_value("ALPHA", 0.95)
    assert "ALPHA = 0.95f;" in cfgfile.render()


def test_float_keeps_leading_plus(tmp_path):
    """FLIP_UP_AXIS_SIGN is written +1.0f; the sign is meaningful to a reader."""
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert cfgfile.get("SIGN").python_value() == pytest.approx(1.0)
    cfgfile.set_value("SIGN", 1.0)
    assert cfgfile.render() == cfgfile.text          # unchanged value stages nothing
    cfgfile.set_value("SIGN", 2.0)
    assert "SIGN = +2.0f;" in cfgfile.render()


def test_float_whole_number_keeps_decimal_point(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    cfgfile.set_value("WHOLE", 75)
    assert "WHOLE = 75.0f;" in cfgfile.render()


def test_bool_true_false_spelling(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("DEBUG_UART")
    assert param.kind == cp.KIND_BOOL
    assert param.python_value() is True
    cfgfile.set_value("DEBUG_UART", False)
    assert "DEBUG_UART = false;" in cfgfile.render()


def test_bool_numeric_spelling_is_kept(tmp_path):
    """A bool written as 0/1 stays 0/1 rather than becoming true/false."""
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("LEGACY_FLAG")
    assert param.kind == cp.KIND_BOOL
    assert param.python_value() is False
    cfgfile.set_value("LEGACY_FLAG", True)
    assert "LEGACY_FLAG = 1;" in cfgfile.render()


def test_enum_options_come_from_declaration(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("MODE")
    assert param.kind == cp.KIND_ENUM
    assert param.enum_options == ["mIdle", "mManual", "mAuto"]
    cfgfile.set_value("MODE", "mIdle")
    assert "MODE = mIdle;" in cfgfile.render()


def test_enum_rejects_non_member(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    ok, message = cfgfile.get("MODE").validate("mNope")
    assert not ok and "eMode" in message


def test_expression_is_evaluated_and_collapsed(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("TIMEOUT_MS")
    assert param.kind == cp.KIND_EXPR
    assert param.python_value() == 30000
    assert param.resolved == "30000"
    cfgfile.set_value("TIMEOUT_MS", 45000)
    rendered = cfgfile.render()
    assert "TIMEOUT_MS = 45000UL; // 30 seconds" in rendered


def test_expression_evaluator_rejects_calls():
    assert cp.evaluate_expr("10UL * 60UL * 1000UL") == 600000
    assert cp.evaluate_expr("2 + 3 * 4") == 14
    assert cp.evaluate_expr("__import__('os').system('echo hi')") is None
    assert cp.evaluate_expr("open('x')") is None
    assert cp.evaluate_expr("1/0") is None


def test_channel_reference(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("CH_THROTTLE")
    assert param.kind == cp.KIND_CHANNEL
    assert "CH2" in param.enum_options
    assert "CH_NONE" in param.enum_options
    cfgfile.set_value("CH_THROTTLE", "-CH4")
    assert "CH_THROTTLE = -CH4;" in cfgfile.render()


def test_symbol_reference_resolves_from_extra_defines(tmp_path):
    cfgfile = cp.ConfigFile.load(
        write(tmp_path, SAMPLE),
        extra_defines={"CRSF_BAUDRATE_ELRS": 420000,
                       "CRSF_BAUDRATE_CROSSFIRE": 416666},
    )
    param = cfgfile.get("LINK_BAUD")
    assert param.kind == cp.KIND_SYMBOL
    assert param.resolved == "420000"
    assert "CRSF_BAUDRATE_CROSSFIRE" in param.enum_options
    cfgfile.set_value("LINK_BAUD", "CRSF_BAUDRATE_CROSSFIRE")
    assert "LINK_BAUD = CRSF_BAUDRATE_CROSSFIRE;" in cfgfile.render()


def test_string_value(tmp_path):
    text = SAMPLE + '\nconstexpr char NAME[] = "hello";\n'
    cfgfile = cp.ConfigFile.load(write(tmp_path, text))
    param = cfgfile.get("NAME")
    assert param.kind == cp.KIND_STRING
    assert param.python_value() == "hello"


def test_plain_define_is_parsed(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("PLAIN_MACRO")
    assert param is not None
    assert param.python_value() == 7
    cfgfile.set_value("PLAIN_MACRO", 9)
    assert "#define PLAIN_MACRO 9" in cfgfile.render()


# --------------------------------------------------------------------------
# Skipping
# --------------------------------------------------------------------------


def test_if_zero_block_is_ignored(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert cfgfile.get("NEVER_SEEN") is None


def test_function_like_macro_is_ignored(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert cfgfile.get("FUNCTION_LIKE") is None


def test_array_is_read_only(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("OUTPUT_FAILSAFE")
    assert param is not None
    assert not param.editable
    with pytest.raises(ValueError):
        cfgfile.set_value("OUTPUT_FAILSAFE", 1500)


def test_multi_declarator_line_is_read_only_but_visible(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    for name in ("CH1", "CH2", "CH3", "CH4"):
        param = cfgfile.get(name)
        assert param is not None, name
        assert not param.editable
    with pytest.raises(ValueError):
        cfgfile.set_value("CH2", 5)


def test_channel_constants_are_read_only(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert not cfgfile.get("CH_NONE").editable


# --------------------------------------------------------------------------
# Metadata
# --------------------------------------------------------------------------


def test_metadata_tags_are_honoured(tmp_path):
    text = (
        "// ==============\n"
        "// 1. TEST\n"
        "// ==============\n"
        "constexpr int SPEED = 20000;  // @range 1000 50000 @unit Hz @desc PWM frequency\n"
        "constexpr int FLAGS = 1;      // @type bool @group Debug\n"
        "constexpr int PICK = 2;       // @enum 0:IDLE 1:MANUAL 2:AUTO\n"
    )
    cfgfile = cp.ConfigFile.load(write(tmp_path, text))

    speed = cfgfile.get("SPEED")
    assert speed.declared_range == (1000.0, 50000.0)
    assert speed.unit == "Hz"
    assert speed.description == "PWM frequency"
    ok, _ = speed.validate(999)
    assert not ok
    ok, _ = speed.validate(20000)
    assert ok

    flags = cfgfile.get("FLAGS")
    assert flags.kind == cp.KIND_BOOL
    assert flags.group == "DEBUG"

    pick = cfgfile.get("PICK")
    assert pick.kind == cp.KIND_ENUM
    assert pick.enum_options == ["IDLE", "MANUAL", "AUTO"]


def test_unit_is_derived_from_name_suffix(tmp_path):
    text = (
        "constexpr uint32_t DELAY_MS = 100;\n"
        "constexpr int WIDTH_US = 1500;\n"
        "constexpr float ANGLE_DEG = 75.0f;\n"
        "constexpr float LIMIT_PCT = 100.0f;\n"
        "constexpr uint32_t RATE_HZ = 50;\n"
    )
    cfgfile = cp.ConfigFile.load(write(tmp_path, text))
    assert cfgfile.get("DELAY_MS").unit == "ms"
    assert cfgfile.get("WIDTH_US").unit == "us"
    assert cfgfile.get("ANGLE_DEG").unit == "deg"
    assert cfgfile.get("LIMIT_PCT").unit == "%"
    assert cfgfile.get("RATE_HZ").unit == "Hz"


def test_description_falls_back_to_comment_block(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    assert cfgfile.get("MOTOR_PWM_FREQ").description == "How fast the motor turns"


def test_trailing_comment_becomes_description(tmp_path):
    text = "constexpr int GAIN = 5; // loop gain\n"
    cfgfile = cp.ConfigFile.load(write(tmp_path, text))
    assert cfgfile.get("GAIN").description == "loop gain"


# --------------------------------------------------------------------------
# Validation
# --------------------------------------------------------------------------


def test_type_range_blocks_out_of_range(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    param = cfgfile.get("SMALL_COUNT")           # uint8_t
    assert param.hard_range == (0, 255)
    ok, _ = param.validate(300)
    assert not ok
    ok, _ = param.validate(200)
    assert ok


def test_soft_range_warns_but_does_not_block(tmp_path):
    """A percentage over 100 is suspicious, not forbidden."""
    text = "constexpr float LIMIT_PCT = 100.0f;\n"
    cfgfile = cp.ConfigFile.load(write(tmp_path, text))
    param = cfgfile.get("LIMIT_PCT")
    ok, message = param.validate(150.0)
    assert ok
    assert message


def test_non_numeric_input_is_rejected(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    ok, _ = cfgfile.get("MOTOR_PWM_FREQ").validate("banana")
    assert not ok


# --------------------------------------------------------------------------
# Saving, backups, presets
# --------------------------------------------------------------------------


def test_setting_same_value_stages_nothing(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    cfgfile.set_value("MOTOR_PWM_FREQ", 20000)
    assert not cfgfile.dirty


def test_backup_is_written_and_rotated(tmp_path):
    path = write(tmp_path, SAMPLE)
    backups = tmp_path / "backups"

    for i in range(14):
        cfgfile = cp.ConfigFile.load(path)
        cfgfile.set_value("MOTOR_PWM_FREQ", 20000 + i + 1)
        cfgfile.save(backup_dir=backups, keep=10)

    files = list(backups.glob("config.h.*.bak"))
    assert len(files) == 10


def test_save_updates_baseline_so_second_edit_works(tmp_path):
    path = write(tmp_path, SAMPLE)
    cfgfile = cp.ConfigFile.load(path)
    cfgfile.set_value("MOTOR_PWM_FREQ", 25000)
    cfgfile.save(backup_dir=tmp_path / "b")
    assert not cfgfile.dirty

    cfgfile.set_value("MOTOR_PWM_FREQ", 30000)
    cfgfile.save(backup_dir=tmp_path / "b")
    assert "MOTOR_PWM_FREQ = 30000;" in path.read_text(encoding="utf-8")


def test_value_built_from_another_setting_resolves_read_only(tmp_path):
    """A derived constant shows its number and names where it came from.

    Editing one would only break the derivation, so the point is that it is
    offered read-only rather than either hidden or presented as a setting.
    """
    src = SAMPLE + """
constexpr uint32_t DWELL_MINUTES = 3;
constexpr uint32_t DWELL_MS = DWELL_MINUTES * 60UL * 1000UL;
"""
    cfgfile = cp.ConfigFile.load(write(tmp_path, src))

    minutes = cfgfile.get("DWELL_MINUTES")
    assert minutes.editable
    assert minutes.unit == "min"

    derived = cfgfile.get("DWELL_MS")
    assert derived.resolved == "180000"
    assert not derived.editable
    assert derived.readonly_reason == "derived from DWELL_MINUTES"


def test_value_referring_to_an_unknown_name_stays_unresolved(tmp_path):
    """Only names the file actually defines are substituted."""
    src = SAMPLE + """
constexpr uint32_t ODD = SOMETHING_ELSE * 2;
"""
    cfgfile = cp.ConfigFile.load(write(tmp_path, src))

    odd = cfgfile.get("ODD")
    assert odd.resolved == ""
    assert not odd.editable
    assert odd.readonly_reason == "unrecognised value form"


def test_external_change_is_detected(tmp_path):
    path = write(tmp_path, SAMPLE)
    cfgfile = cp.ConfigFile.load(path)
    assert not cfgfile.changed_on_disk()

    path.write_bytes(SAMPLE.replace("20000", "21000").encode("utf-8"))
    assert cfgfile.changed_on_disk()


def test_diff_shows_only_the_changed_line(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    cfgfile.set_value("MOTOR_PWM_FREQ", 25000)
    diff = cfgfile.diff()
    added = [l for l in diff.splitlines() if l.startswith("+") and not l.startswith("+++")]
    removed = [l for l in diff.splitlines() if l.startswith("-") and not l.startswith("---")]
    assert len(added) == 1 and len(removed) == 1
    assert "25000" in added[0]


def test_preset_round_trip(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    preset = cfgfile.as_preset()
    assert "MOTOR_PWM_FREQ" in preset
    assert "OUTPUT_FAILSAFE" not in preset       # read-only stays out

    cfgfile.set_value("MOTOR_PWM_FREQ", 30000)
    cfgfile.save(backup_dir=tmp_path / "b")

    applied, skipped = cfgfile.apply_preset(preset)
    assert "MOTOR_PWM_FREQ" in applied
    assert cfgfile.render().count("MOTOR_PWM_FREQ = 20000;") == 1


def test_preset_skips_unknown_names(tmp_path):
    cfgfile = cp.ConfigFile.load(write(tmp_path, SAMPLE))
    applied, skipped = cfgfile.apply_preset({"NOT_A_PARAM": "1"})
    assert applied == [] and skipped == ["NOT_A_PARAM"]


def test_scan_defines(tmp_path):
    header = tmp_path / "crsf_protocol.h"
    header.write_text(
        "#define CRSF_BAUDRATE           420000\n"
        "#define CRSF_BAUDRATE_ELRS      420000\n"
        "#define CRSF_BAUDRATE_CROSSFIRE 416666\n"
        "#define MACRO_FN(x) ((x)+1)\n",
        encoding="utf-8",
    )
    defines = cp.scan_defines(header)
    assert defines["CRSF_BAUDRATE_ELRS"] == 420000
    assert defines["CRSF_BAUDRATE_CROSSFIRE"] == 416666
    assert "MACRO_FN" not in defines
