"""Tests for the graph model.

The point of these is that a drawn curve is believed. If the model drifts from
src/outputs.cpp, the graph quietly lies about what the ESC will receive --
which is worse than the numbers it replaced. So each test pins one property
the firmware has, phrased the way the firmware phrases it.

Pure arithmetic, no Qt: the widgets import PySide6, the model does not.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import visualizers as viz  # noqa: E402


def defaults(**kw) -> viz.ThrottleSettings:
    """The firmware's shipped section 4 values, overridable per test."""
    base = dict(neutral_us=1500, span_us=500, ramp_ms=1000,
                ramp_mode=viz.RAMP_EXPONENTIAL, brake_ramp_ms=1000,
                brake_ramp_mode=viz.RAMP_EXPONENTIAL, ramp_start_pct=10.0,
                brake_ramp_start_pct=100.0, brake_limit_pct=100.0,
                reverse_dwell_ms=100, calibration=False)
    base.update(kw)
    return viz.ThrottleSettings(**base)


# --------------------------------------------------------------------------
# Shape
# --------------------------------------------------------------------------


def test_linear_progress_passes_through():
    for f in (0.0, 0.25, 0.5, 1.0):
        assert viz.shape_progress(f, viz.RAMP_LINEAR) == f


def test_exponential_progress_is_squared_and_accelerates():
    """p*p/SCALE in the firmware -- it must start slow, not fast."""
    assert viz.shape_progress(0.5, viz.RAMP_EXPONENTIAL) == 0.25
    assert viz.shape_progress(1.0, viz.RAMP_EXPONENTIAL) == 1.0
    first = viz.shape_progress(0.1, viz.RAMP_EXPONENTIAL)
    last = (viz.shape_progress(1.0, viz.RAMP_EXPONENTIAL)
            - viz.shape_progress(0.9, viz.RAMP_EXPONENTIAL))
    assert first < last


def test_progress_is_clamped_to_the_leg():
    assert viz.shape_progress(-1.0, viz.RAMP_EXPONENTIAL) == 0.0
    assert viz.shape_progress(2.0, viz.RAMP_LINEAR) == 1.0


# --------------------------------------------------------------------------
# Duration -- a rate, not a fixed time
# --------------------------------------------------------------------------


def test_duration_scales_with_distance_so_the_rate_is_constant():
    """A half-throw application takes half as long, not the same time."""
    s = defaults()
    full = viz.ramp_duration_ms(s, 500, s.ramp_ms)
    half = viz.ramp_duration_ms(s, 250, s.ramp_ms)
    assert full == 1000.0
    assert half == 500.0


def test_zero_ramp_time_means_no_ramp():
    s = defaults(ramp_ms=0)
    assert viz.ramp_duration_ms(s, 500, s.ramp_ms) == 0.0


def test_a_wider_span_slows_the_rate_for_the_same_quoted_time():
    """RAMP_SPAN_US is the distance a ramp time refers to."""
    narrow = viz.ramp_duration_ms(defaults(span_us=250), 250, 1000)
    wide = viz.ramp_duration_ms(defaults(span_us=500), 250, 1000)
    assert narrow == 1000.0
    assert wide == 500.0


# --------------------------------------------------------------------------
# Free zone
# --------------------------------------------------------------------------


def test_free_zone_is_a_percentage_of_the_span_per_side():
    s = defaults(ramp_start_pct=10.0, brake_ramp_start_pct=100.0)
    assert viz.free_zone_us(s, forward=True) == 50.0
    assert viz.free_zone_us(s, forward=False) == 500.0


def test_a_full_free_zone_removes_the_ramp_without_zeroing_its_time():
    """brake_ramp_start_pct is 100 as shipped, so the brake ramp is bypassed."""
    s = defaults(brake_ramp_start_pct=100.0)
    points, duration = viz.throttle_trace(s, forward=False)
    assert duration == 0.0
    assert points[-1][1] == 1000.0           # straight to full brake


def test_the_free_zone_is_a_step_not_a_ramp():
    """The firmware hands that first slice to the ESC immediately."""
    s = defaults(ramp_start_pct=10.0)
    points, _ = viz.throttle_trace(s, forward=True)
    assert points[0] == (0.0, 1500.0)
    assert points[1] == (0.0, 1550.0)        # neutral + 10% of 500, at t=0


def test_the_ramp_covers_only_the_travel_beyond_the_free_zone():
    s = defaults(ramp_start_pct=10.0, ramp_ms=1000, span_us=500)
    _, duration = viz.throttle_trace(s, forward=True)
    # 500us throw, 50us free, so 450us is ramped: 450/500 * 1000ms.
    assert duration == 900.0


# --------------------------------------------------------------------------
# Brake limit
# --------------------------------------------------------------------------


def test_brake_limit_scales_rather_than_clips():
    """Clipping would leave the far half of the stick doing nothing."""
    s = defaults(brake_limit_pct=50.0)
    assert viz.apply_brake_limit(s, 1000) == 1250.0      # half of 500us travel
    assert viz.apply_brake_limit(s, 1250) == 1375.0      # and proportional


def test_brake_limit_leaves_the_forward_side_alone():
    s = defaults(brake_limit_pct=50.0)
    assert viz.apply_brake_limit(s, 2000) == 2000


def test_full_brake_limit_is_a_no_op():
    s = defaults(brake_limit_pct=100.0)
    assert viz.apply_brake_limit(s, 1000) == 1000


def test_brake_trace_ends_at_the_limited_value():
    s = defaults(brake_limit_pct=60.0, brake_ramp_start_pct=0.0)
    points, _ = viz.throttle_trace(s, forward=False)
    assert abs(points[-1][1] - 1200.0) < 1e-6           # 1500 - 500*0.6


# --------------------------------------------------------------------------
# Calibration mode
# --------------------------------------------------------------------------


def test_calibration_bypasses_every_ramp_and_the_brake_limit():
    """tmCalibration hands the stick straight to the ESC, full range."""
    s = defaults(calibration=True, brake_limit_pct=50.0)
    fwd, fwd_ms = viz.throttle_trace(s, forward=True)
    brk, brk_ms = viz.throttle_trace(s, forward=False)
    assert fwd_ms == 0.0 and brk_ms == 0.0
    assert fwd[-1][1] == 2000
    assert brk[-1][1] == 1000                            # unlimited


# --------------------------------------------------------------------------
# Reversal
# --------------------------------------------------------------------------


def test_reversal_brakes_to_neutral_dwells_then_launches():
    """Crossing neutral is a stop and a launch, with a flat hold between."""
    s = defaults(ramp_start_pct=10.0, brake_ramp_start_pct=0.0,
                 reverse_dwell_ms=100)
    points, total = viz.reversal_trace(s)

    assert points[0][1] == 2000                          # full forward
    assert abs(points[-1][1] - 1000.0) < 1e-6            # full reverse

    # Somewhere in the middle it sits exactly at neutral for the dwell.
    at_neutral = [t for t, us in points if abs(us - 1500) < 1e-6]
    assert len(at_neutral) >= 2
    assert max(at_neutral) - min(at_neutral) >= 100.0

    # Brake leg + dwell + power leg, all accounted for.
    assert total > 100.0


def test_reversal_dwell_of_zero_has_no_flat_section():
    s = defaults(brake_ramp_start_pct=0.0, reverse_dwell_ms=0)
    _, with_dwell = viz.reversal_trace(defaults(brake_ramp_start_pct=0.0,
                                                reverse_dwell_ms=250))
    _, without = viz.reversal_trace(s)
    assert abs((with_dwell - without) - 250.0) < 1e-6


# --------------------------------------------------------------------------
# Trace wellformedness -- what the painter relies on
# --------------------------------------------------------------------------


def test_traces_are_monotonic_in_time():
    """The painter draws them as a path; time going backwards would zigzag."""
    for s in (defaults(), defaults(ramp_mode=viz.RAMP_LINEAR),
              defaults(brake_ramp_start_pct=0.0)):
        for points, _ in (viz.throttle_trace(s, True),
                          viz.throttle_trace(s, False),
                          viz.reversal_trace(s)):
            times = [t for t, _ in points]
            assert times == sorted(times)


def test_forward_trace_never_exceeds_its_target():
    s = defaults()
    points, _ = viz.throttle_trace(s, forward=True)
    assert max(us for _, us in points) <= 2000 + 1e-6


# --------------------------------------------------------------------------
# Steering
# --------------------------------------------------------------------------


def steering(**kw) -> viz.SteeringSettings:
    base = dict(centre_us=1500, limit_left_us=1000, limit_right_us=2000,
                stick_centre_us=1500, full_lock_us=500, inverted=False)
    base.update(kw)
    return viz.SteeringSettings(**base)


def test_centred_stick_gives_the_trim_position():
    """Offset is measured from the STICK centre, not from the trim."""
    s = steering(centre_us=1480, stick_centre_us=1500)
    assert viz.steering_output_us(s, 1500) == 1480


def test_limits_scale_the_throw_rather_than_clipping_it():
    """Half the travel allowed means half-lock at full stick, proportionally."""
    s = steering(limit_left_us=1250, limit_right_us=1750)
    assert viz.steering_output_us(s, 2000) == 1750       # full stick, half lock
    assert viz.steering_output_us(s, 1750) == 1625       # and in between


def test_output_is_bounded_even_when_the_stick_goes_past_full_lock():
    """A channel with opened-up endpoints must not scale past the limit."""
    s = steering(limit_left_us=1200, limit_right_us=1800)
    assert viz.steering_output_us(s, 2200) == 1800
    assert viz.steering_output_us(s, 800) == 1200


def test_inverted_direction_mirrors_the_output():
    normal = viz.steering_output_us(steering(), 2000)
    flipped = viz.steering_output_us(steering(inverted=True), 2000)
    assert normal == 2000
    assert flipped == 1000


def test_asymmetric_limits_are_applied_per_side():
    s = steering(limit_left_us=1100, limit_right_us=2000)
    assert viz.steering_output_us(s, 2000) == 2000
    assert viz.steering_output_us(s, 1000) == 1100


def test_steering_trace_spans_the_whole_stick_throw():
    s = steering()
    trace = viz.steering_trace(s)
    assert trace[0][0] == 1000
    assert trace[-1][0] == 2000
    assert all(s.limit_left_us <= us <= s.limit_right_us for _, us in trace)


# --------------------------------------------------------------------------
# Speed modes
#
# A mode scales the travel, and optionally the ramp times by the same figure.
# The consequence worth pinning is what that does to the rate: ramp duration
# already scales with distance, so scaling both makes a low mode reach its
# lower limit FASTER, not more gently. That surprises people, so it is tested
# rather than left as a comment.
# --------------------------------------------------------------------------


def test_a_mode_scales_the_reachable_travel():
    full = defaults(ramp_start_pct=0.0)
    low = viz.scaled_for_mode(full, 1.0 / 3.0)
    # The span is the rate reference and is NOT scaled -- only the reach is.
    assert low.span_us == full.span_us
    assert low.speed_scale == 1.0 / 3.0

    points, _ = viz.throttle_trace(low, forward=True)
    # Full stick now asks for a third of the throw, not a clipped third of
    # the stick range.
    assert abs(points[-1][1] - (1500 + 500 / 3)) < 1.0


def test_scaling_the_ramps_makes_low_mode_quicker_to_its_limit():
    full = defaults(ramp_start_pct=0.0, speed_scales_ramp=True)
    _, full_ms = viz.throttle_trace(full, forward=True)
    _, low_ms = viz.throttle_trace(viz.scaled_for_mode(full, 1.0 / 3.0), forward=True)
    # A third of the distance at a third of the ramp time is a ninth overall.
    assert abs(low_ms - full_ms / 9.0) < 2.0


def test_leaving_the_ramps_alone_keeps_the_original_rate():
    full = defaults(ramp_start_pct=0.0, speed_scales_ramp=False)
    _, full_ms = viz.throttle_trace(full, forward=True)
    _, low_ms = viz.throttle_trace(viz.scaled_for_mode(full, 1.0 / 3.0), forward=True)
    # Same rate, a third of the distance, so a third of the time.
    assert abs(low_ms - full_ms / 3.0) < 2.0


def test_full_speed_mode_changes_nothing():
    full = defaults()
    same = viz.scaled_for_mode(full, 1.0)
    assert same.span_us == full.span_us
    assert same.ramp_ms == full.ramp_ms
    assert same.brake_ramp_ms == full.brake_ramp_ms


def test_a_mode_never_collapses_a_ramp_to_no_ramp():
    """0 means 'no ramp' in the firmware, which a scale did not ask for."""
    brisk = defaults(ramp_ms=2, brake_ramp_ms=2)
    low = viz.scaled_for_mode(brisk, 0.01)
    assert low.ramp_ms >= 1
    assert low.brake_ramp_ms >= 1


def test_the_brake_side_is_scaled_too():
    full = defaults(brake_ramp_start_pct=0.0, brake_limit_pct=100.0)
    low = viz.scaled_for_mode(full, 1.0 / 3.0)
    points, _ = viz.throttle_trace(low, forward=False)
    assert abs(points[-1][1] - (1500 - 500 / 3)) < 1.0
