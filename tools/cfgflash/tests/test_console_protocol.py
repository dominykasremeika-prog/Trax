"""Tests for the console parser.

The sample lines are real output captured off a board, not invented: the
console format is defined by src/console.cpp and these are what it actually
produced, including the awkward cases -- a build stamp with spaces in it, a
sensor readout on its own line, and a monitor line whose channel list has
been switched off.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import console_protocol as proto  # noqa: E402


BOOT = ("BOOT build=Nov  8 2026 19:38:45 proto=ELRS baud=420000 telem=off "
        "thr_ch=2 str_ch=4 aux=flip imu=MPU6050 cfg=--")

MONITOR = ("CRSF UP  B=124839 F=6021 CRCERR=0 CH=5988 SHORT=0 LQ=100 RSSI=-42 "
           "THR_TGT=1500 THR_OUT=1512 STR_OUT=1465 KNIFE=ARMED(c7=1498) "
           "TRIG=DISARMED(arm c5 fire c6) "
           + " ".join("C%d=%d" % (n, 1500 + n) for n in range(1, 17)))

# From the SBUS session: link down, nothing decoding, channels all zero.
MONITOR_DOWN = ("SBUS DOWN B=2634 F=0 CRCERR=0 CH=0 SHORT=238 LQ=0 RSSI=-0 "
                "THR_TGT=1500 THR_OUT=1500 STR_OUT=1500 KNIFE=OFF(c0=0) "
                "TRIG=NOLINK(arm c5 fire c6) "
                + " ".join("C%d=0" % n for n in range(1, 17)))

SENSOR = "ACCEL_G=X0.98/Y0.06/Z0.27 PEAK_G=1.03 GYRO_DPS=X-1.8/Y1.5/Z1.1"


# --------------------------------------------------------------------------
# Boot banner
# --------------------------------------------------------------------------


def test_boot_banner_keeps_spaces_inside_the_build_stamp():
    """__DATE__ is "Nov  8 2026" -- splitting on whitespace truncates it."""
    p = proto.ConsoleParser()
    assert p.feed(BOOT) == proto.KIND_BOOT
    info = p.state.info
    assert info.build == "Nov  8 2026 19:38:45"
    assert info.proto == "ELRS"
    assert info.baud == "420000"
    assert info.telem == "off"
    assert info.aux == "flip"
    assert info.imu == "MPU6050"
    assert info.cfg == "--"
    assert info.seen is True


def test_boot_banner_resets_the_byte_rate_baseline():
    """A reboot zeroes the counters; the rate must not go hugely negative."""
    p = proto.ConsoleParser()
    p.feed(MONITOR, now=0.0)
    p.feed(MONITOR, now=1.0)
    p.feed(BOOT)
    p.feed("CRSF UP  B=10", now=2.0)
    assert p.state.link.byte_rate is None


# --------------------------------------------------------------------------
# Monitor line
# --------------------------------------------------------------------------


def test_monitor_line_fills_link_outputs_and_channels():
    p = proto.ConsoleParser()
    assert p.feed(MONITOR) == proto.KIND_MONITOR

    link = p.state.link
    assert link.protocol == "CRSF"
    assert link.up is True
    assert link.rf_down is False
    assert link.bytes_received == 124839
    assert link.good_frames == 6021
    assert link.crc_errors == 0
    assert link.channel_frames == 5988
    assert link.short_frames == 0
    assert link.lq == 100
    assert link.rssi_dbm == -42

    out = p.state.outputs
    assert (out.thr_target, out.thr_output, out.str_output) == (1500, 1512, 1465)
    assert out.knife_state == "ARMED"
    assert (out.knife_channel, out.knife_us) == (7, 1498)
    assert out.trigger_state == "DISARMED"
    assert (out.trigger_arm_channel, out.trigger_fire_channel) == (5, 6)

    assert p.state.channels[0] == 1501
    assert p.state.channels[15] == 1516


def test_link_down_and_rfdown_are_distinct():
    p = proto.ConsoleParser()
    p.feed(MONITOR_DOWN)
    assert p.state.link.up is False
    assert p.state.link.rf_down is False

    p.feed(MONITOR.replace("CRSF UP ", "CRSF UP  RFDOWN", 1))
    assert p.state.link.up is True
    assert p.state.link.rf_down is True


def test_rssi_minus_is_part_of_the_format():
    """The firmware writes "RSSI=-" then an unsigned value."""
    p = proto.ConsoleParser()
    p.feed(MONITOR_DOWN)
    assert p.state.link.rssi_dbm == 0
    p.feed(MONITOR)
    assert p.state.link.rssi_dbm == -42


def test_absent_fields_keep_their_previous_value():
    """A field the firmware stopped printing is unreported, not zero.

    CONSOLE_CHANNEL_VALUES = ccNone drops the whole C1..C16 list, and ccMapped
    drops all but a handful. Treating that as zero would paint every unlisted
    channel as a dead one.
    """
    p = proto.ConsoleParser()
    p.feed(MONITOR)
    assert p.state.channels[11] == 1512

    no_channels = MONITOR.split(" C1=")[0]
    p.feed(no_channels)
    assert p.state.channels[11] == 1512          # kept, not cleared
    assert p.state.link.bytes_received == 124839


def test_byte_rate_is_derived_from_consecutive_lines():
    p = proto.ConsoleParser()
    p.feed("CRSF UP  B=1000", now=10.0)
    assert p.state.link.byte_rate is None        # nothing to compare against
    p.feed("CRSF UP  B=2000", now=10.5)
    assert p.state.link.byte_rate == 2000.0


def test_monitor_lines_are_counted():
    p = proto.ConsoleParser()
    for _ in range(3):
        p.feed(MONITOR)
    assert p.state.monitor_lines == 3


# --------------------------------------------------------------------------
# Sensors
# --------------------------------------------------------------------------


def test_sensor_line_on_its_own():
    p = proto.ConsoleParser()
    assert p.feed(SENSOR) == proto.KIND_SENSOR
    imu = p.state.imu
    assert imu.accel_g == (0.98, 0.06, 0.27)
    assert imu.gyro_dps == (-1.8, 1.5, 1.1)
    assert imu.peak_g == 1.03
    assert imu.raw_valid is True


def test_sensor_groups_ride_on_the_monitor_line_in_inline_mode():
    p = proto.ConsoleParser()
    inline = MONITOR.replace(
        " C1=", " ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE C1=", 1)
    assert p.feed(inline) == proto.KIND_MONITOR
    imu = p.state.imu
    assert imu.angles_valid is True
    assert (imu.pitch_deg, imu.roll_deg, imu.tilt_deg) == (-66.4, -166.3, 113.2)
    assert imu.flipped is True
    assert p.state.channels[0] == 1501           # still parsed as a monitor line


def test_noimu_angles_are_not_an_angle_of_zero():
    """ACC=NOIMU means orientation unknown, which is not "level"."""
    p = proto.ConsoleParser()
    p.feed("ACC=X10.0/Y20.0/Z30.0 FLIP=FALSE")
    assert p.state.imu.angles_valid is True
    p.feed("ACC=NOIMU")
    assert p.state.imu.angles_valid is False
    # The last good numbers are kept for display, but flagged invalid.
    assert p.state.imu.tilt_deg == 30.0


def test_raw_groups_survive_an_unhealthy_sensor():
    """The raw sample is what shows WHY the gravity check is failing."""
    p = proto.ConsoleParser()
    p.feed("ACC=NOIMU ACCEL_G=X0.01/Y0.02/Z0.03 GYRO_DPS=X0.0/Y0.0/Z0.0")
    assert p.state.imu.angles_valid is False
    assert p.state.imu.accel_g == (0.01, 0.02, 0.03)
    assert p.state.imu.raw_valid is True


def test_noimu_on_a_raw_group_means_the_bus_read_failed():
    p = proto.ConsoleParser()
    p.feed("ACCEL_G=NOIMU GYRO_DPS=NOIMU")
    assert p.state.imu.accel_g is None
    assert p.state.imu.raw_valid is False


# --------------------------------------------------------------------------
# Raw wire capture
# --------------------------------------------------------------------------


def test_raw_capture_collects_bytes_and_gaps():
    p = proto.ConsoleParser()
    assert p.feed("RAW SBUS baud=420000 (byte:gap_us, oldest first)") == proto.KIND_RAW
    p.feed("F8:0 16:5 5E:5 A0:5")
    p.feed("C9:5 94:5 0C:5 7C:11")
    p.feed("RAW end")

    cap = p.state.raw
    assert cap.complete is True
    assert cap.protocol == "SBUS"
    assert cap.baud == 420000
    assert cap.bytes[:4] == [0xF8, 0x16, 0x5E, 0xA0]
    assert cap.gaps_us[:4] == [0, 5, 5, 5]
    assert len(cap.bytes) == 8


def test_raw_capture_body_is_not_mistaken_for_a_log_line():
    p = proto.ConsoleParser()
    p.feed("RAW SBUS baud=100000 (byte:gap_us, oldest first)")
    assert p.feed("0F:4000 E0:120") == proto.KIND_RAW
    assert len(p.log) == 0


# --------------------------------------------------------------------------
# Log lines and chunking
# --------------------------------------------------------------------------


def test_events_go_to_the_log():
    p = proto.ConsoleParser()
    assert p.feed("Trigger: impact 3.0g - firing") == proto.KIND_LOG
    assert p.feed("IMU data OK - orientation armed") == proto.KIND_LOG
    assert list(p.log) == ["Trigger: impact 3.0g - firing",
                           "IMU data OK - orientation armed"]


def test_blank_lines_are_ignored():
    p = proto.ConsoleParser()
    assert p.feed("   ") == proto.KIND_EMPTY
    assert len(p.log) == 0


def test_a_line_split_across_two_reads_is_parsed_once():
    """Serial arrives in arbitrary chunks, not in lines."""
    p = proto.ConsoleParser()
    head, tail = MONITOR[:40], MONITOR[40:]
    assert p.feed_chunk(head) == []               # nothing complete yet
    kinds = p.feed_chunk(tail + "\r\n")
    assert kinds == [proto.KIND_MONITOR]
    assert p.state.channels[0] == 1501
    assert p.state.monitor_lines == 1


def test_crlf_and_lf_both_split_lines():
    p = proto.ConsoleParser()
    kinds = p.feed_chunk("one\r\ntwo\nthree\n")
    assert kinds == [proto.KIND_LOG] * 3
    assert list(p.log) == ["one", "two", "three"]


def test_log_is_bounded():
    p = proto.ConsoleParser(log_lines=5)
    for n in range(20):
        p.feed("line %d" % n)
    assert len(p.log) == 5
    assert list(p.log)[-1] == "line 19"


# --------------------------------------------------------------------------
# Derived views
# --------------------------------------------------------------------------


def test_mapped_channels_come_from_what_the_board_reports():
    p = proto.ConsoleParser()
    p.feed(BOOT)
    p.feed(MONITOR)
    assert p.state.mapped_channels() == {
        2: "THR", 4: "STR", 7: "KNIFE", 5: "ARM", 6: "FIRE"}


def test_a_compiled_out_feature_reports_channel_zero_and_is_left_out():
    """KNIFE=OFF(c0=0) is CH_NONE -- not a channel to draw a tag on."""
    p = proto.ConsoleParser()
    p.feed(BOOT)
    p.feed(MONITOR_DOWN)
    mapped = p.state.mapped_channels()
    assert "KNIFE" not in mapped.values()
    assert mapped[2] == "THR"


def test_channel_validity_matches_the_firmware_band():
    assert proto.channel_is_valid(1500) is True
    assert proto.channel_is_valid(900) is True
    assert proto.channel_is_valid(2100) is True
    assert proto.channel_is_valid(0) is False
    assert proto.channel_is_valid(2500) is False
    assert proto.channel_is_valid(None) is False


# --------------------------------------------------------------------------
# Channel span -- "the wheels twitch" as a measurement
# --------------------------------------------------------------------------


def test_span_records_how_far_each_channel_wandered():
    p = proto.ConsoleParser()
    for value in (1500, 1503, 1498, 1501):
        p.feed("CRSF UP  B=1 C1=%d C2=1500" % value)
    assert p.state.stats.lo[0] == 1498
    assert p.state.stats.hi[0] == 1503
    assert p.state.stats.span(0) == 5
    assert p.state.stats.span(1) == 0          # a steady channel


def test_span_is_none_for_a_channel_never_reported():
    p = proto.ConsoleParser()
    p.feed("CRSF UP  B=1 C1=1500")
    assert p.state.stats.span(0) == 0
    assert p.state.stats.span(5) is None


def test_resetting_the_span_starts_the_window_again():
    p = proto.ConsoleParser()
    p.feed("CRSF UP  B=1 C1=1000")
    p.feed("CRSF UP  B=2 C1=2000")
    assert p.state.stats.span(0) == 1000
    p.reset_channel_stats()
    assert p.state.stats.span(0) is None
    p.feed("CRSF UP  B=3 C1=1500")
    assert p.state.stats.span(0) == 0


def test_span_counts_samples_so_a_quiet_link_is_distinguishable():
    p = proto.ConsoleParser()
    assert p.state.stats.samples == 0
    for _ in range(4):
        p.feed(MONITOR)
    assert p.state.stats.samples == 4


# --------------------------------------------------------------------------
# Assignments
# --------------------------------------------------------------------------


def test_config_fallback_labels_channels_before_the_board_speaks():
    """A console attached after boot never sees the banner."""
    p = proto.ConsoleParser()
    fallback = {2: "THR", 4: "STR", 7: "KNIFE"}
    assert p.state.mapped_channels(fallback) == fallback


def test_the_board_overrides_the_config_fallback():
    """What is running wins over what config.h says today."""
    p = proto.ConsoleParser()
    p.feed(BOOT)                                  # thr_ch=2 str_ch=4
    p.feed(MONITOR)                               # knife c7, arm c5, fire c6
    # config.h has since been edited to move throttle to C3.
    mapped = p.state.mapped_channels({3: "THR", 4: "STR"})
    assert mapped[2] == "THR"
    assert 3 not in mapped or mapped[3] != "THR"


def test_fallback_entries_survive_for_channels_the_board_has_not_mentioned():
    p = proto.ConsoleParser()
    p.feed(BOOT)
    mapped = p.state.mapped_channels({9: "SPARE"})
    assert mapped[2] == "THR"
    assert mapped[9] == "SPARE"


def test_glitch_counter_is_read_from_the_monitor_line():
    """SBUS frames the firmware refused. 0 on CRSF, which has a CRC."""
    p = proto.ConsoleParser()
    p.feed(MONITOR_DOWN.replace("SHORT=238", "SHORT=238 GLITCH=7"))
    assert p.state.link.glitch_frames == 7


def test_glitch_counter_is_absent_rather_than_zero_when_not_reported():
    """Older firmware does not print it; that is not the same as none."""
    p = proto.ConsoleParser()
    p.feed(MONITOR)
    assert p.state.link.glitch_frames is None
