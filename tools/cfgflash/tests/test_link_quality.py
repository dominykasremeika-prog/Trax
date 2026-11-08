"""Tests for the link assessment.

The two headline cases are real measurements taken off the car, before and
after a dirty fibre connector was cleaned. They are the reason this module
exists, so they are the first thing it is held to:

    dirty    2421 B/s,   0.5 frames/s
    clean    2778 B/s, 111.1 frames/s

Every other test here guards a threshold against saying the wrong thing about
one of those two.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import link_quality as lq  # noqa: E402


def window(byte_rate, frame_rate, seconds=10.0, samples=11,
           glitch_rate=0.0, short_rate=0.0, crc_rate=0.0):
    """A RateWindow filled so the counters produce the given rates."""
    w = lq.RateWindow(seconds=seconds + 1)
    step = seconds / (samples - 1)
    for n in range(samples):
        t = n * step
        w.add(t, dict(B=int(byte_rate * t), F=int(frame_rate * t),
                      GLITCH=int(glitch_rate * t), SHORT=int(short_rate * t),
                      CRCERR=int(crc_rate * t)))
    return w


def keys(assessment):
    return [f.key for f in assessment.findings]


# --------------------------------------------------------------------------
# The two real captures
# --------------------------------------------------------------------------


def test_the_dirty_connector_capture_reads_as_broken():
    """2421 B/s arriving, 0.5 frames/s decoding. Nothing is getting through."""
    a = lq.assess(window(2421.5, 0.5), "SBUS", link_up=False)
    assert a.verdict == lq.NO_DECODE
    assert a.score == 0
    assert "lq.no_decode" in keys(a)
    # and it must say the bytes ARE arriving, or this reads as a dead receiver
    detail = next(f for f in a.findings if f.key == "lq.no_decode")
    # The byte rate has to be in the message: without it this reads as a dead
    # receiver, when in fact the wire is busy and the data is corrupt.
    assert abs(int(detail.values["bytes"]) - 2421) <= 2


def test_the_cleaned_connector_capture_reads_as_healthy():
    """2778 B/s, 111 frames/s -- 25 bytes per frame, nothing lost."""
    a = lq.assess(window(2778.1, 111.1), "SBUS", link_up=True)
    assert a.verdict == lq.GOOD
    assert a.score >= 99
    assert "lq.healthy" in keys(a)
    assert "lq.byte_loss" not in keys(a)


def test_the_two_captures_are_not_a_matter_of_degree():
    dirty = lq.assess(window(2421.5, 0.5), "SBUS", link_up=False)
    clean = lq.assess(window(2778.1, 111.1), "SBUS", link_up=True)
    assert dirty.verdict != clean.verdict
    assert clean.score - dirty.score > 90


# --------------------------------------------------------------------------
# Decode efficiency -- the ratio the whole thing turns on
# --------------------------------------------------------------------------


def test_efficiency_is_frames_times_25_over_bytes():
    a = lq.assess(window(2500.0, 100.0), "SBUS", link_up=True)
    assert abs(a.efficiency - 1.0) < 0.01       # 100*25 == 2500


def test_partial_byte_loss_is_degraded_not_broken():
    """The state the car was in earlier: frames decode, but not all of them."""
    # 20% of bytes lost: 80 frames/s against bytes enough for 100
    a = lq.assess(window(2500.0, 80.0), "SBUS", link_up=True)
    assert a.verdict == lq.DEGRADED
    assert "lq.byte_loss" in keys(a)
    loss = next(f for f in a.findings if f.key == "lq.byte_loss")
    assert loss.values["pct"] == "20"


def test_heavy_loss_is_poor():
    a = lq.assess(window(2500.0, 50.0), "SBUS", link_up=True)   # 50%
    assert a.verdict == lq.POOR


def test_efficiency_never_exceeds_one():
    """A window boundary mid-frame must not report 103% and a silly score."""
    a = lq.assess(window(2400.0, 110.0), "SBUS", link_up=True)
    assert a.efficiency <= 1.0
    assert a.score <= 100


# --------------------------------------------------------------------------
# No data at all
# --------------------------------------------------------------------------


def test_silent_wire_is_distinguished_from_corruption():
    a = lq.assess(window(0.0, 0.0), "SBUS", link_up=False)
    assert a.verdict == lq.NO_DATA
    assert "lq.no_bytes" in keys(a)
    assert "lq.no_decode" not in keys(a)


# --------------------------------------------------------------------------
# Frame rate sanity
# --------------------------------------------------------------------------


def test_a_slow_but_clean_link_is_flagged_without_being_condemned():
    """25 frames/s with every byte accounted for: odd, but not corruption."""
    a = lq.assess(window(25 * 25.0, 25.0), "SBUS", link_up=True)
    assert a.verdict == lq.GOOD
    assert "lq.slow_frames" in keys(a)


def test_a_normal_analogue_mode_rate_is_not_flagged():
    """14ms frames -- 71/s -- is a documented SBUS mode, not a fault."""
    a = lq.assess(window(71 * 25.0, 71.0), "SBUS", link_up=True)
    assert "lq.slow_frames" not in keys(a)


# --------------------------------------------------------------------------
# Supporting signals
# --------------------------------------------------------------------------


def test_glitch_rate_is_reported_when_the_filter_is_firing():
    a = lq.assess(window(2778.0, 111.0, glitch_rate=0.4), "SBUS", link_up=True)
    assert "lq.glitches" in keys(a)


def test_a_quiet_glitch_counter_says_nothing():
    a = lq.assess(window(2778.0, 111.0, glitch_rate=0.0), "SBUS", link_up=True)
    assert "lq.glitches" not in keys(a)


def test_resync_churn_is_reported():
    a = lq.assess(window(2778.0, 111.0, short_rate=400.0), "SBUS", link_up=True)
    assert "lq.resync" in keys(a)


def test_rf_down_and_low_lq_are_surfaced():
    a = lq.assess(window(2778.0, 111.0), "SBUS", link_up=True,
                  rf_down=True, lq=20)
    assert "lq.rf_down" in keys(a)
    assert "lq.low_lq" in keys(a)


def test_full_lq_is_not_called_low():
    a = lq.assess(window(2778.0, 111.0), "SBUS", link_up=True, lq=100)
    assert "lq.low_lq" not in keys(a)


# --------------------------------------------------------------------------
# CRSF is judged on its CRC, which SBUS has not got
# --------------------------------------------------------------------------


def test_crsf_uses_crc_errors_rather_than_byte_arithmetic():
    """CRSF frames vary in length, so bytes-per-frame means nothing."""
    a = lq.assess(window(42000.0, 250.0, crc_rate=0.0), "CRSF", link_up=True)
    assert a.verdict == lq.GOOD
    assert "lq.byte_loss" not in keys(a)


def test_crsf_crc_errors_degrade_the_verdict():
    a = lq.assess(window(42000.0, 250.0, crc_rate=10.0), "CRSF", link_up=True)
    assert a.verdict in (lq.DEGRADED, lq.POOR)
    assert "lq.crc_errors" in keys(a)


def test_crsf_bytes_without_frames_is_still_no_decode():
    """Wrong baud or wrong protocol on the wire looks like this."""
    a = lq.assess(window(5000.0, 0.0), "ELRS", link_up=False)
    assert a.verdict == lq.NO_DECODE


# --------------------------------------------------------------------------
# The window itself
# --------------------------------------------------------------------------


def test_a_verdict_is_withheld_until_there_is_enough_to_judge():
    w = lq.RateWindow()
    w.add(0.0, dict(B=0, F=0))
    w.add(0.3, dict(B=800, F=30))
    a = lq.assess(w, "SBUS", link_up=True)
    assert a.verdict == lq.UNKNOWN
    assert "lq.collecting" in keys(a)


def test_a_board_reboot_inside_the_window_does_not_produce_a_negative_rate():
    w = lq.RateWindow()
    for n in range(5):
        w.add(n * 1.0, dict(B=10000 + n * 2500, F=100 + n * 111))
    w.add(5.0, dict(B=120, F=3))        # counters restarted
    assert w.rate("B") is None


def test_the_window_drops_samples_older_than_its_span():
    w = lq.RateWindow(seconds=5.0)
    for n in range(40):
        w.add(n * 0.5, dict(B=n * 100, F=n * 4))
    assert w.span <= 5.5
    assert w.samples < 40
