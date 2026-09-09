#pragma once

// =====================================================================
//
//                        F I R M W A R E   C O N F I G
//
// Every tunable in this firmware, in one file. Nothing below needs the code
// to be understood -- change a value here, rebuild, and the whole firmware
// follows.
//
// What is deliberately NOT here:
//
//   include/target.h   Which physical pin is which, per board. That is
//                      wiring, selected by the build environment in
//                      platformio.ini (F103_serial / CC3D / PURPLEPILL),
//                      not something to tune.
//   platformio.ini     Board, upload protocol, UART buffer sizes.
//
// Values are constexpr, so everything here is folded at compile time -- a
// limit set to "off" costs nothing at runtime, and a feature switched off
// mostly vanishes from the binary.
//
// SECTIONS
//   1.  Receiver and link
//   2.  Channel assignment
//   3.  Steering
//   4.  Throttle
//   5.  Outputs, failsafe and LED   <- AUX_SERVO_FUNCTION: knife or flip
//   6.  Knife
//   7.  Armed trigger
//   8.  Unattended alarm
//   9.  Orientation sensor and flip recovery
//   10. Battery telemetry
//   11. Console                     <- CONSOLE_ACCEL_OUTPUT: accelerometer
//   12. CRSF link internals
//
// =====================================================================

#include <stdint.h>
#include <crsf_protocol.h>

// NOTE ON INCLUDE ORDER: lib/CrsfSerial/CrsfSerial.h includes THIS file for
// eReceiverProtocol and the link timings in section 12, so nothing here may
// include CrsfSerial.h back. crsf_protocol.h above is a leaf header (stdint
// only), which is why the baud rate constants come from there.

// ---------------------------------------------------------------------
// Selector types used by the settings below. Defined here rather than beside
// the code that reads them, so this file is the only thing that has to be
// open while configuring.
// ---------------------------------------------------------------------

// Which receiver is plugged into USART_INPUT (see target.h for the pins).
//
// rpCrsf and rpElrs are the SAME protocol on the wire -- ExpressLRS is a CRSF
// receiver and speaks the identical framing, addresses and 11-bit channel
// scale as a TBS Crossfire. "Nano" is only a form factor (the small JR bay /
// small receiver), not a protocol variant, and 915MHz vs 2.4GHz changes only
// the RF side, which the receiver hides from us completely.
//
// They are separate entries because the two behave differently on the
// *serial* side in ways this firmware has to account for:
//
//   rpCrsf - TBS Crossfire. Generous telemetry bandwidth, so telemetry frames
//            go straight out as they are produced.
//   rpElrs - ExpressLRS. The uplink carries telemetry in a handful of slots
//            per second (far fewer at the low 900MHz packet rates), so frames
//            are paced through a queue instead of being dumped on the line as
//            fast as the firmware makes them. See TELEMETRY_INTERVAL_ELRS_MS.
//   rpSbus - SBUS. Different wire format entirely: 100000 baud 8E2, and no
//            telemetry back-channel at all.
enum eReceiverProtocol { rpCrsf, rpSbus, rpElrs };

// What an output does when the link drops. Either of these, or a literal
// pulse width in microseconds. See OUTPUT_FAILSAFE.
enum eFailsafeAction { fsaNoPulses, fsaHold };

// Which way the steering servo travels relative to the stick.
enum eSteeringDirection { sdNormal, sdInverted };

// Whether the throttle shaping runs at all.
enum eThrottleMode { tmRunning, tmCalibration };

// Shape of a throttle ramp.
//   trLinear      - constant slew rate; the throttle climbs at a fixed
//                   microseconds-per-second until it reaches the stick.
//   trExponential - accelerating curve; barely moves at first, then builds,
//                   arriving in the same total time as trLinear.
enum eThrottleRamp { trLinear, trExponential };

// Which end of a switch channel means "on". Used by the knife latch and by
// both trigger switches.
enum eSwitchPolarity { spActiveHigh, spActiveLow };

// Which feature owns the one shared servo output. See AUX_SERVO_FUNCTION in
// section 5 -- knife and flip recovery drive the same physical pin, so
// exactly one of them can be live at a time.
enum eAuxServoFunction { asfKnife, asfFlip, asfNone };

// How much the console says about the accelerometer. See CONSOLE_ACCEL_OUTPUT
// in section 11.
enum eConsoleAccel { caOff, caInline, caLine };


// =====================================================================
// 1. RECEIVER AND LINK
// =====================================================================

// Which receiver is fitted. Currently: a 915MHz ExpressLRS nano RX.
constexpr eReceiverProtocol RECEIVER_PROTOCOL = rpElrs;

// Wire speed: CRSF_BAUDRATE_ELRS (420000) or CRSF_BAUDRATE_CROSSFIRE
// (416666). Ignored for rpSbus, which forces its own 100000 8E2.
//
// The two CRSF rates are 0.8% apart, well inside what an 8N1 receiver
// tolerates, so 420000 reads both. The Crossfire figure is there for the case
// where a marginal link needs the exact rate.
//
// Settings the ExpressLRS receiver itself must have, via the ELRS Lua script
// on the handset or the receiver's WiFi web UI. These are not optional and
// none of them can be worked around from this end:
//
//   Protocol:        CRSF        NOT "Inverted CRSF". The STM32F103 has no
//                                UART signal inversion hardware at all (that
//                                arrives on the F3/F4/F7), so an inverted
//                                signal cannot be read here without an
//                                external inverter. This reads as a receiver
//                                that is plainly not there: LED blinks, no
//                                channels, no shifty bytes on the console.
//   RCVR UART Baud:  420000      Matches this setting.
//   Half duplex:     OFF         Both pads wired, RX->our RX, TX->our TX. If
//                                the receiver only has the one pad, wire it
//                                to our RX and set RECEIVER_TELEMETRY false.
//
// And on the 915MHz side specifically: a packet rate of 50Hz or 100Hz. The
// link-lost cutoff is CRSF_FAILSAFE_STAGE1_MS (section 12, 300ms), so 25Hz
// leaves only seven frames of margin before the car cuts out on a normal
// marginal patch.
//
// Telemetry ratio is worth setting to 1:8 or 1:16 rather than Std if the
// battery voltage and tilt readouts matter; at Std on 900MHz the link carries
// roughly one frame a second and most of what this sends will be dropped.
constexpr uint32_t RECEIVER_BAUD = CRSF_BAUDRATE_ELRS;

// Set false for a receiver wired half duplex (a single pad carrying both
// directions). Telemetry stops; the control link is unaffected. Ignored for
// SBUS, which has no back-channel to talk on in the first place.
constexpr bool RECEIVER_TELEMETRY = true;


// =====================================================================
// 2. CHANNEL ASSIGNMENT
//
// The one place channel numbers are set. Change a line here and the whole
// firmware follows -- the mixing, the knife, the trigger, the console
// monitor and the boot banner all read these.
// =====================================================================

// Channel numbers, so the assignments below read as CH7 rather than a bare 7.
// These match the "C1=" .. "C16=" columns the console channel monitor prints,
// so whatever number you read off the monitor is the name you type. Nothing
// to change here -- the assignments are the block underneath.
constexpr int CH_NONE = 0;
constexpr int CH1  = 1,  CH2  = 2,  CH3  = 3,  CH4  = 4;
constexpr int CH5  = 5,  CH6  = 6,  CH7  = 7,  CH8  = 8;
constexpr int CH9  = 9,  CH10 = 10, CH11 = 11, CH12 = 12;
constexpr int CH13 = 13, CH14 = 14, CH15 = 15, CH16 = 16;

constexpr int CH_THROTTLE     = CH2;
constexpr int CH_STEERING     = CH4;
constexpr int CH_KNIFE        = CH7;
constexpr int CH_TRIGGER_ARM  = CH5;
constexpr int CH_TRIGGER_FIRE = CH6;

// What each one drives:
//
//   CH_THROTTLE      The ESC, through the ramps in section 4. Proportional.
//   CH_STEERING      The steering servo. Proportional.
//   CH_KNIFE         Fires the cutting blade (section 6).
//   CH_TRIGGER_ARM   Arms the trigger output (section 7).
//   CH_TRIGGER_FIRE  Fires it -- but only while the arm switch is on.
//
// What is actually on this radio, measured with the console channel monitor:
//
//   Ch      Reads                 Notes
//   ------  --------------------  ------------------------------------------
//   1-4     proportional, ~1498   sticks. 1 and 3 are SPARE.
//           at centre
//   5-12    1498 idle, 2009 on    switches. 8, 9, 10, 11, 12 are SPARE.
//   13-16   1500, never moves     ExpressLRS padding. Nothing is assigned to
//                                 these -- do not map anything here.
//
// If a control turns out to be on the wrong channel, move it to one of the
// spares and re-check on the monitor. A channel that reads a steady 1500 and
// never moves when you work the control is not assigned in the transmitter,
// and no change on this end will make it work.
//
// A leading minus on either proportional entry reverses that channel:
//
//     constexpr int CH_STEERING = -CH4;
//
// Steering also has STEERING_DIRECTION in section 3, and the two compose:
// flipping either reverses the servo, flipping both cancels out.
//
// CH_NONE leaves a function unmapped. It reads back as an invalid channel
// rather than as a stick sitting at centre, so the knife parks its blade and
// the trigger refuses to arm instead of acting on a value nothing is sending.
//
// Not set here: which end of a switch means "on", and where the thresholds
// between the ends sit. Those are properties of the switch itself rather than
// of the channel it lands on, so they live with the feature that reads them
// -- KNIFE_LATCH_POLARITY in section 6, TRIGGER_ARM/FIRE_POLARITY and the
// switch thresholds in section 7.


// =====================================================================
// 3. STEERING
// =====================================================================

// Steering direction. If the car steers the opposite way to the stick, swap
// this between sdInverted and sdNormal -- no need to reverse the channel on
// the transmitter or turn the servo horn around.
// Currently sdInverted: the linkage travels opposite to the stick as mounted.
constexpr eSteeringDirection STEERING_DIRECTION = sdInverted;

// Steering travel limits -- how far the wheels are allowed to turn each way,
// as the actual pulse width the servo is allowed to reach at full stick.
//
// These are in microseconds, the same units the console prints as STR_OUT and
// the same units STEERING_CENTRE_US below is in, so what is set here is what
// should be seen on the console at full lock. A servo channel runs 1000-2000
// about the 1500 centre, so 1000 and 2000 are full travel each way and
// anything closer to 1500 is less.
//
// Currently +/-50us of travel: the output moves between 1450 and 1550 and
// goes no further. That is a tenth of what the servo can do, so the wheels
// will turn only slightly -- if the car barely steers, this is why, and these
// two numbers are the only thing to change.
//
// >>> BOTH SIDES ARE CHECKED AGAINST THE RACK, NOT AGAINST THE SERVO. <<<
//
// The reason for limiting travel at all: a linkage that reaches its
// mechanical stop before the servo reaches the end of its travel leaves the
// servo stalled at full torque against the steering rack, which cooks it in
// seconds. Widen these in steps with the wheels off the ground -- 1400/1600,
// then 1300/1700 -- holding full lock each way and watching STR_OUT, and stop
// at the last pair before the rack binds or the servo buzzes or warms at the
// stop.
//
// The two sides are set separately and do not have to be symmetric, which is
// the point of having two numbers: most steering racks reach further one way
// than the other. LEFT must be at or below STEERING_CENTRE_US and RIGHT at or
// above it, and neither may ask for more than the servo's full travel; a
// static_assert in outputs.cpp fails the build otherwise.
//
// This scales rather than clips, so full stick still commands the full
// *available* lock and everything between stays proportional -- at half
// travel the stick works normally over its whole throw rather than going dead
// halfway.
//
// The limits are applied after STEERING_DIRECTION, so they belong to physical
// directions of the wheels, not of the stick. If left and right come out
// mirrored on the car, swap these two values.
// NOT the same number on both lines: these are the two ENDS of the travel,
// so LEFT is below 1500 and RIGHT is above it. Equal amounts of lock each way
// means values equally far from 1500 in opposite directions -- 1450 and 1550
// is 50us of travel on each side, 1400/1600 is 100us on each side, and so on.
constexpr int STEERING_LIMIT_LEFT_US  = 1270; // the far end below centre
constexpr int STEERING_LIMIT_RIGHT_US = 1550; // the far end above centre

// Centre of the steering OUTPUT: the pulse width sent to the servo when the
// stick is at neutral, and the point the limits above measure travel from.
// This is the trim -- raise or lower it until the wheels point dead straight
// with the stick centred, and the limits above stay measured from wherever
// that turns out to be.
constexpr int STEERING_CENTRE_US = 1465;

// Centre of the steering INPUT: what the receiver sends with the stick at
// neutral. Not the same number as the trim above and not to be adjusted to
// match it -- this one describes the transmitter, that one describes the
// linkage.
//
// Keeping them apart is what lets the trim actually work. While a single
// value did both jobs, trimming it also told the firmware the stick now
// rested somewhere it does not, so a centred stick came out slightly off the
// trim and full lock one way fell short of its limit while the other way
// overshot -- the trim diluted itself in proportion to how far it was moved.
//
// 1500 is the standard for every RC channel and there is no reason to change
// it. If a transmitter really does rest elsewhere, fix it on the transmitter
// (subtrim) rather than here, so that everything else reading that channel
// sees a centred stick too.
constexpr int STEERING_STICK_CENTRE_US = 1500;

// How far from STEERING_STICK_CENTRE_US a full-throw stick reaches, i.e. what
// the limits above are scaled against. 500 is the standard 1000-2000us
// channel, which is what the receiver delivers; it is here rather than
// written into the mixing so both ends of that calculation are stated in the
// same place.
constexpr int STEERING_FULL_LOCK_US = 500;


// =====================================================================
// 4. THROTTLE
// =====================================================================

// Throttle shaping master switch.
//
//   tmRunning     - normal driving. Every ramp, limit and dwell below applies.
//   tmCalibration - straight passthrough: the stick reaches the ESC unaltered,
//                   full range, instantly, with no ramp, brake limit or
//                   reverse dwell.
//
// Switch to tmCalibration whenever the ESC's throttle range is being taught.
// Calibration samples the signal while each endpoint is held, so a ramp that
// is still travelling when the ESC looks teaches it a mid-ramp value as "full
// throttle", and a brake limit skews the reverse endpoint the same way. The
// resulting calibration is wrong in a way that looks like an ESC fault --
// most visibly, reverse that the ESC acknowledges but will not drive.
//
// Switch back to tmRunning once calibration is done. Nothing below needs
// changing either way; the values stay as tuned and are simply bypassed.
constexpr eThrottleMode THROTTLE_MODE = tmRunning;

// Neutral/stopped for a car ESC, and the point the ramps measure travel from.
constexpr int THROTTLE_NEUTRAL_US = 1500;

// The distance that defines every ramp rate below: a ramp time is the time
// taken to travel this far, i.e. a full neutral-to-maximum application.
// Smaller stick movements cover less ground and so take proportionally less
// time, which is what makes the rate constant rather than the duration.
constexpr int THROTTLE_RAMP_SPAN_US = 500;

// Throttle ramp. Slams of the throttle stick are smoothed out before they
// reach the ESC: THROTTLE_RAMP_MS is how long a full neutral-to-maximum
// application takes to arrive, and smaller movements take proportionally
// less. Set THROTTLE_RAMP_MS to 0 to pass the stick straight through.
//
// Applies to throttle going *up* -- away from neutral, in either direction.
constexpr eThrottleRamp THROTTLE_RAMP_MODE = trLinear;
constexpr uint32_t THROTTLE_RAMP_MS = 3000;

// Braking ramp: throttle coming *down* -- lifting off, braking, stopping.
// Time has the same meaning as above (a full-scale change), so smaller stick
// movements take proportionally less. Set to 0 for an immediate stop.
//
// This deliberately slows the car more gently than a bare stick release
// would. A link loss is NOT affected -- failsafe still cuts straight to
// neutral with no ramp at all.
constexpr eThrottleRamp THROTTLE_BRAKE_RAMP_MODE = trLinear;
constexpr uint32_t THROTTLE_BRAKE_RAMP_MS = 2000;

// Where each ramp starts, as a percentage of full travel from neutral.
// Anything within this much of neutral is handed to the ESC immediately, and
// the ramp covers only the travel beyond it -- so small, delicate inputs stay
// sharp and the ramps govern the big ones. Slamming to full throttle jumps
// straight to this level and ramps from there.
//
// Do not set these below the ESC's own neutral deadband (typically 5-8%), or
// small inputs land inside the deadband and the car does nothing at all.
//
// The brake/reverse side is at 100 deliberately, i.e. no ramp at all from a
// standstill. A car ESC decides "brake or reverse?" from how the signal
// arrives, and a slow ramp reads as progressive braking: it creeps down
// through the shallow brake band for over a second, the ESC commits to brake,
// and reverse never engages however deep the signal eventually goes. Reverse
// has to be asked for decisively.
//
// This does NOT disable the braking ramp. Only moves whose start AND end both
// sit inside their free zones bypass the ramp, so lifting off from forward
// still brakes on THROTTLE_BRAKE_RAMP_MS as before -- it is specifically
// reverse-from-rest that becomes immediate.
constexpr float THROTTLE_RAMP_START_PCT = 7.5f;         // forward side
constexpr float THROTTLE_BRAKE_RAMP_START_PCT = 100.0f; // brake/reverse side

// Ceiling on how much brake/reverse is ever sent to the ESC, as a percentage
// of full travel. 100 leaves it untouched.
//
// This scales the stick rather than clipping it: full stick still commands
// the full *available* brake, so the whole travel stays proportional and
// usable. Clipping instead would make the last half of the stick do nothing.
// At 50, pulling full brake gives the ESC half brake, and half stick gives a
// quarter.
//
// MUST be 100 on this car. Brake and reverse are the same signal direction on
// a car ESC, and this ESC decides between them by depth: shallow reads as
// brake, deep as reverse. Anything under 100 keeps the signal in the brake
// band, so the ESC acknowledges the input (LED changes) but never engages
// reverse -- the car simply refuses to back up. Measured on this ESC: 1000us
// reverses, 1125us (75%) does not.
//
// So brake force cannot be limited from here without also disabling reverse.
// If softer braking is wanted, use the ESC's own brake-force setting, which
// applies to braking only and leaves the reverse threshold alone.
constexpr float THROTTLE_BRAKE_LIMIT_PCT = 100.0f;

// Neutral dwell on a direction change. Most car ESCs will not engage reverse
// straight from a forward command: the first pull back is taken as brake, and
// reverse only unlocks once the ESC has seen a settled neutral. Ramping
// smoothly through neutral gives it roughly one millisecond of neutral, which
// is nowhere near enough -- the ESC lights up as having a reverse signal and
// then just sits there braking.
//
// So a crossing is pinned at exactly neutral for this long before the far
// side is driven. Raise it if reverse is still unreliable, lower it for a
// snappier change of direction. 0 disables the hold.
//
// If the ESC has a "reverse type" setting, switching it from double-tap to
// direct/instant reverse fixes this at source and this can go back to 0.
constexpr uint32_t THROTTLE_REVERSE_DWELL_MS = 200;


// =====================================================================
// 5. OUTPUTS, FAILSAFE AND LED
// =====================================================================

// How many PWM outputs this firmware drives, and which job each one has.
// They are taken from the front of OUTPUT_PIN_MAP in target.h, in the order
// of the indices below -- so output 0 is that list's first pin, and so on.
//
// A board may list more pins than this uses (the CC3D and PURPLEPILL entries
// in target.h are the upstream project's eight-channel maps). The surplus is
// simply never written and stays in its power-on state; only running off the
// end of the list is an error, and a static_assert in outputs.cpp catches
// that, naming both files. Those two boards build but are wired for the
// upstream project rather than for this car, and are untested with it --
// check which pin is which in target.h before flashing one.
//
// Raising NUM_OUTPUTS needs a matching entry added to OUTPUT_FAILSAFE below,
// and an index here to say what the new output does.
//
// Output 1 is the shared "aux" servo: it carries either the knife blade or
// the anti-flip arm, whichever AUX_SERVO_FUNCTION selects below.
constexpr unsigned int NUM_OUTPUTS = 3;
constexpr unsigned int THROTTLE_OUTPUT_INDEX = 0;
constexpr unsigned int AUX_SERVO_INDEX       = 1;
constexpr unsigned int STEERING_OUTPUT_INDEX = 2;

// >>> KNIFE OR FLIP RECOVERY -- pick one. <<<
//
// There is one spare servo output on this car and two things that want it.
// The knife blade (section 6) and the anti-flip arm (section 9) are both
// position-controlled sweeps that own the pin outright and track their own
// idea of where the servo currently is, so they cannot share it: two owners
// writing the same PWM pin desyncs both of their tracked positions from the
// real output, and each then sweeps from a position the servo is not at.
//
//   asfKnife - the blade. Fired from the CH_KNIFE latch switch, section 6.
//              Flip detection still runs (the tilt angle is still measured,
//              still alarms, still goes out as telemetry) -- only the
//              righting *motion* is off, because the arm is not fitted.
//   asfFlip  - the anti-flip arm. The car rights itself automatically when it
//              reads overturned for FLIP_TILT_TRIGGER_MS, section 9. The
//              knife is off: CH_KNIFE is not read and the blade never moves.
//   asfNone  - neither. Nothing drives that output: no channel is mapped to
//              it, so it is left at whatever its OUTPUT_FAILSAFE entry below
//              asks for and never moves again. With fsaHold there, as it
//              ships, that means the pin is left undriven from power-up --
//              put a literal like 1500 in that slot instead to park the servo
//              somewhere definite. Use this when nothing is bolted to that
//              horn, so a stray sweep cannot damage a linkage.
//
// This is a compile-time selector, not a switch on the transmitter. Swapping
// it means physically changing what is bolted to the servo, so there is
// nothing to gain from being able to change it in the field -- and a runtime
// switch would mean whichever feature was not selected still had to be woken
// mid-stroke, which is exactly the shared-ownership problem above.
//
// Whichever is not selected costs nothing: the constant is constexpr, so the
// unselected feature's state machine folds out of the build entirely.
//
// After changing this, check the console. KNIFE= shows OFF when the knife is
// not selected, and the boot banner prints the selected function.
constexpr eAuxServoFunction AUX_SERVO_FUNCTION = asfKnife;

// Standard analogue servo/ESC frame rate.
constexpr uint32_t PWM_FREQ_HZ = 50;

// The failsafe action for each output: fsaNoPulses, fsaHold, or a literal
// pulse width in microseconds.
//
// Throttle and steering are car-style bidirectional servo/ESC channels where
// 1500us is neutral/stopped (988 -- a drone-ESC "motor off" convention --
// commanded hard reverse here instead of stopping).
//
// The aux servo entry is only applied when AUX_SERVO_FUNCTION is asfNone. With
// either feature selected that output is owned entirely by it and must not be
// force-written out from under it -- the owner tracks its own servo position
// and would be desynced from the real output by a write it was never told
// about. fsaHold documents the intent, and both features park their own servo
// on link loss regardless.
constexpr int OUTPUT_FAILSAFE[NUM_OUTPUTS] = {
    1500, fsaHold, 1500  // throttle, aux servo (knife/flip arm), steering servo
    };

// Blink period of the link LED while the link is down. Solid on means the
// link is up.
constexpr uint32_t LINK_LED_BLINK_MS = 500;


// =====================================================================
// 6. KNIFE
//
// A blade on the shared aux servo, fired from a latch switch on the
// transmitter to cut a wire. That output is owned outright by the knife -- it
// is never RC passthrough.
//
// ACTIVE ONLY WHEN AUX_SERVO_FUNCTION IS asfKnife (section 5). With asfFlip
// the arm has the servo instead, CH_KNIFE is not read, and everything below
// is compiled out.
// =====================================================================

// A switch channel is either firmly at one end or it is not trusted. The gap
// between the two thresholds is deliberately wide so a channel sitting near
// mid-travel (noise, a mis-set 3-position switch, a channel mapped to the
// wrong control) can never read as a firm ON.
//
// These are the raw ends of the channel's travel. Which end means "cut" is
// KNIFE_LATCH_POLARITY below, not these.
//
// Measured on this radio: the switch channels do NOT swing the full
// 988-2011us a switch normally would. They sit at 1498us idle and 2009us
// active -- the bottom half of the travel is simply not used, which is what
// an EdgeTX mixer set to 0..100% rather than -100..+100% produces.
//
// That is what actually stopped the knife working, and no choice of polarity
// could have fixed it. With the old 1200us low threshold, an idle reading of
// 1498 fell in the dead band between the two, so the latch read as neither ON
// nor OFF -- and the safe-start interlock, which will not arm until it has
// seen the latch firmly OFF at least once, therefore never released.
//
// So the band straddles the midpoint of the travel that actually exists: 1498
// and 2009 have their centre at 1753, and 1650/1850 leaves ~150us of margin
// at each end. A conventional 988-2011 switch still works unchanged through
// these, and a 3-position switch parked at centre still reads as OFF rather
// than ON, so nothing is weakened.
constexpr int KNIFE_SWITCH_HIGH_THRESHOLD_US = 1850;
constexpr int KNIFE_SWITCH_LOW_THRESHOLD_US  = 1650;

// Which end of the latch channel means "cut".
//
// spActiveHigh: watched on the channel monitor, channel 7 reads 1498us with
// the switch down and 2009us with it up, so up is the fire position.
//
// Kept as a selector rather than hardcoded because it is the one thing about
// a switch that cannot be worked out from a static reading -- an idle channel
// and a stuck channel look identical until the switch is actually moved.
constexpr eSwitchPolarity KNIFE_LATCH_POLARITY = spActiveHigh;

// A reading outside this range is not a real switch position -- it is an
// unset/zero value, a corrupt packet, or a disconnected channel.
constexpr int KNIFE_CHANNEL_VALID_MIN_US = 900;
constexpr int KNIFE_CHANNEL_VALID_MAX_US = 2100;

// Servo calibration. These mean what they meant for the anti-flip arm that
// used to drive this output: the Servo.attach(pin, 500, 2400) mapping over
// 0-180 degrees.
constexpr int KNIFE_SERVO_PULSE_MIN_US   = 500;
constexpr int KNIFE_SERVO_PULSE_MAX_US   = 2400;
constexpr int KNIFE_SERVO_PULSE_RANGE_DEG = 180;

// Where the blade sits, in degrees.
//
// The full 180-degree throw, end to end -- the same stroke the flip arm made,
// from the same home position and in the same direction. (This was tried at
// 45 degrees of travel first; the blade needs the whole sweep to get through
// the wire.)
constexpr int KNIFE_REST_POS = 180;
constexpr int KNIFE_CUT_POS  = 0; // 180 degrees of travel from rest

// ms per 1-degree step of the sweep. Over the full throw that is a ~180ms
// commanded stroke, which is about as fast as the servo can actually travel
// anyway -- stepping simply keeps the write pattern smooth and non-blocking
// rather than slowing the blade down.
constexpr uint32_t KNIFE_SERVO_STEP_DELAY_MS = 1;

// The latch must read firmly ON continuously for this long before the blade
// moves, so a single glitched packet cannot fire it.
constexpr uint32_t KNIFE_CONFIRM_MS = 150;

// How long the blade is allowed to stay driven out before it is returned to
// rest on its own, or 0 to hold out for as long as the latch is on.
//
// This is servo protection, not a limit on the cut: a stroke that does not
// get through the wire leaves the servo stalled at full torque against it,
// which cooks the motor within seconds. The cut itself is over in a fraction
// of a second, so anything past this is a stall by definition. Cycling the
// latch off and back on fires it again.
constexpr uint32_t KNIFE_MAX_CUT_MS = 5000;


// =====================================================================
// 7. ARMED TRIGGER
//
// A digital output (DPIN_TRIGGER in target.h -- defined for the bluepill
// target only) that fires an external mechanism which must NEVER activate
// unintentionally. Two switches, a safe-start interlock and a sustained
// confirm on both. Compiled out entirely on targets with no DPIN_TRIGGER.
// =====================================================================

// Same reasoning, and the same measured switch travel, as the knife
// thresholds above. Kept separate so the two features can be set apart.
constexpr int TRIGGER_SWITCH_HIGH_THRESHOLD_US = 1850;
constexpr int TRIGGER_SWITCH_LOW_THRESHOLD_US  = 1650;

// Which end of each switch channel means "on". spActiveHigh for both:
// watched on the channel monitor, channels 5 and 6 each read 1498us with the
// switch down and 2009us with it up, so up is "on".
constexpr eSwitchPolarity TRIGGER_ARM_POLARITY  = spActiveHigh;
constexpr eSwitchPolarity TRIGGER_FIRE_POLARITY = spActiveHigh;

// A channel reading outside this range isn't a real switch position -- it's
// an unset/zero value, a corrupt packet, or a disconnected channel -- and is
// always treated as invalid (forces disarm).
constexpr int TRIGGER_CHANNEL_VALID_MIN_US = 900;
constexpr int TRIGGER_CHANNEL_VALID_MAX_US = 2100;

// Both the arm switch and the fire switch must read ON continuously for this
// long before the output is allowed HIGH, and the arm switch must likewise
// sit OFF this long before arming is even permitted (the safe-start
// interlock). This rejects a single glitched packet or a momentary reading
// during switch travel -- it has to be a real, deliberate, held switch
// position. There is deliberately no equivalent delay on the way down to
// disarmed/LOW.
constexpr uint32_t TRIGGER_CONFIRM_MS = 250;

// Maximum time the output is allowed to stay HIGH for any one firing, from
// either path (switches or the unattended alarm below). When it expires the
// output drops and the alarm goes straight back to monitoring from scratch,
// so a firing is a single bounded event rather than something that latches
// the feature off. 0 disables the limit and restores hold-for-as-long-as-
// commanded.
constexpr uint32_t TRIGGER_MAX_HIGH_MS = 30UL * 1000UL; // 30 seconds


// =====================================================================
// 8. UNATTENDED ALARM
//
// A second, independent path to the trigger output, for when the car is left
// alone: it fires if the transmitter has been away long enough that the car
// is clearly no longer being driven, or if something moves it while it sits
// there. It does not use, and cannot be stopped by, the arm/fire switches --
// switching the transmitter back on is how the owner silences it.
//
// The movement check only runs while the link is DOWN. With the link up the
// car is being driven, so it is tilting and turning constantly; watching for
// movement then would fire within seconds of the first corner. Link-down is
// what "unattended" actually means for this firmware, so that is the gate.
// =====================================================================

// Everything is held off for this long after power-up. That covers setting
// the car down, walking back to the pits, and switching the transmitter on --
// all of which look exactly like "no link" from here.
constexpr uint32_t ALARM_BOOT_DELAY_MS = 10UL * 60UL * 1000UL; // 10 minute

// >>> THE ALARM CANNOT FIRE AT ALL UNTIL THIS MUCH LINK TIME HAS HAPPENED. <<<
//
// Total time the receiver must have been bound and delivering channel data,
// counted since power-up, before either alarm path below is allowed to arm.
// Until it is reached, losing the link does nothing whatsoever.
//
// This is what separates "the car was being driven and has been left alone"
// from "the car was switched on and never connected to anything". Without it
// the two are identical from in here -- both are simply no link -- so a model
// powered up next to a transmitter that is off, or one that fails to bind at
// all, would sit there and alarm on its own a minute later. That is the case
// this exists to stop.
//
// Counted as a TOTAL, not as one unbroken stretch: a dropout behind a fence
// or at the far end of the garden should not throw away the credit already
// earned and make the car start again from nothing. Fifteen separate twenty
// second bursts of driving qualify exactly as five solid minutes does.
//
// Once reached it stays reached until the next power cycle. Nothing after
// that point can un-qualify the car -- it has been driven, so it is worth
// guarding for the rest of the time it is switched on.
constexpr uint32_t ALARM_LINK_QUALIFY_MS = 5UL * 60UL * 1000UL; // 5 minutes

// How long the link must have been gone before the alarm fires on its own.
// The countdown only runs once ALARM_LINK_QUALIFY_MS above has been met.
constexpr uint32_t ALARM_SIGNAL_LOST_MS = 30UL * 60UL * 1000UL; // 30 minutes

// --- Warning before it goes off -----------------------------------------
//
// The steering sweeps left and right for this long before the signal-loss
// alarm fires, so there is a visible last chance to switch the transmitter
// back on. At the values above that is the final 10 seconds of the 1 minute:
// the wheels start moving at 50 seconds and the alarm fires at 60.
//
// Switching the transmitter on at any point during the warning stops it and
// re-centres the wheels, exactly as it stops the alarm itself. 0 disables the
// warning and lets the alarm fire with no notice.
//
// Only the signal-loss path is warned about, because it is the only one that
// counts down to anything -- the movement check fires the moment the car is
// picked up, and warning someone who is already moving it would only tell
// them how long they have.
constexpr uint32_t ALARM_WARNING_MS = 10UL * 1000UL; // 10 seconds

// Time for one complete left-right-back-again cycle of the warning sweep.
// Fast enough to read as deliberate rather than as a servo glitch, slow
// enough that the servo actually reaches each end before being sent back.
constexpr uint32_t ALARM_WARNING_SWEEP_MS = 800;

// How far the warning sweeps, as a percentage of the steering travel allowed
// by STEERING_LIMIT_LEFT_US/RIGHT_US in section 3. 100 uses all of it.
//
// It cannot exceed those limits, and deliberately so: the warning would
// otherwise drive the rack into its mechanical stop and stall the servo
// there, which is the one thing those limits exist to prevent. So the sweep
// is only as big as the steering itself is -- if the limits are set narrow,
// widen them (and check the linkage) rather than raising this.
constexpr float ALARM_WARNING_SWEEP_PCT = 100.0f;

// Settling time between the link dropping and the movement check going live.
//
// Losing the link does not mean the car has stopped. A momentary RF dropout
// mid-corner, or a crash that takes the link out with it, both leave the car
// moving with no transmitter -- and arming instantly would capture a
// reference pose from a car that is still tumbling, then immediately fire on
// its own motion. Waiting lets it coast to a halt first, so the baseline is
// taken from a car that has actually settled, and gives a brief dropout time
// to recover before anything is armed at all.
//
// The signal-loss trigger is unaffected; this gates only the movement check.
constexpr uint32_t ALARM_MOTION_ARM_DELAY_MS = 60UL * 1000UL; // 60 seconds

// Degrees of orientation change, against the pose the car was left in, that
// counts as "someone has moved it". Checked on pitch, roll and the Z-axis
// tilt independently -- any one of them exceeding this is enough.
constexpr float ALARM_MOVEMENT_DEG = 30.0f;


// =====================================================================
// 9. ORIENTATION SENSOR AND FLIP RECOVERY
//
// Two halves, and only the second one is optional.
//
// The ORIENTATION half always runs, whatever AUX_SERVO_FUNCTION is set to. It
// is what measures the tilt angle, and that angle feeds the movement alarm in
// section 8, the tilt telemetry sent to the transmitter, and the console
// accelerometer readout in section 11. Everything from MPU6050_ADDR down to
// MPU_RECOVERY_INTERVAL_MS belongs to it.
//
// The RECOVERY half -- the servo motion that rights the car -- runs only when
// AUX_SERVO_FUNCTION is asfFlip (section 5), because that is the only time
// the arm is actually on the servo. The FLIP_SERVO_*/FLIP_HOLD_*/FLIP_RETRY_*
// /FLIP_TILT_TRIGGER_MS/FLIP_MAX_ATTEMPTS values at the end of this section
// belong to it and are ignored otherwise.
//
// FLIP_ANGLE_THRESHOLD_DEG and FLIP_RECOVERY_HYSTERESIS_DEG sit across both:
// they decide what counts as "flipped", which is reported either way and acted
// on only under asfFlip.
// =====================================================================

// I2C address of the MPU6050. 0x68 with AD0 low, 0x69 with AD0 high.
constexpr uint8_t MPU6050_ADDR = 0x68;

// How often the sensor is read.
constexpr uint32_t MPU_READ_INTERVAL_MS = 50;

// Complementary filter split for the pitch/roll telemetry angles: how much of
// each update comes from the integrated gyro versus the accelerometer. 0.98
// leans on the gyro for responsiveness and lets the accelerometer correct its
// drift slowly.
constexpr float COMPLEMENTARY_FILTER_ALPHA = 0.98f;

// Smoothing for the Z-axis tilt that flip detection acts on. That value is a
// direct geometric measurement, not an integrated/drifting quantity, so it
// only needs light smoothing to reject accelerometer noise from vibration --
// not the slow-drift-correcting 98/2 split used for pitch/roll above. At the
// 50ms read rate this gives a ~125ms time constant, far faster than the
// multi-second decisions it feeds into.
constexpr float TILT_LOWPASS_ALPHA = 0.6f;

// Flip detection measures the angle between "up" and the sensor's Z axis, so
// it assumes the MPU6050's +Z points away from the ground when the car is
// upright (chip face up on a GY-521 breakout). Set this to -1.0f if the board
// is ever remounted inverted -- with the wrong sign, upright reads ~180
// degrees and the car looks permanently flipped.
constexpr float FLIP_UP_AXIS_SIGN = +1.0f;

// Degrees from upright that count as flipped, and how far back towards
// upright the car must come to count as recovered.
constexpr float FLIP_ANGLE_THRESHOLD_DEG = 75.0f;
constexpr float FLIP_RECOVERY_HYSTERESIS_DEG = 30.0f;

// How often the tilt/attitude telemetry frame is sent to the transmitter.
constexpr uint32_t FLIP_TELEMETRY_INTERVAL_MS = 500;

// --- Sensor health -------------------------------------------------------
//
// On a bench/console supply the MPU is reliable, but sharing a battery with
// the ESC and servos is a much harsher environment: inrush when the pack is
// plugged in, and stall current when a servo drives, both sag the rail. A
// sagging rail can reset the MPU6050 back to its power-on default, which is
// SLEEP -- and a sleeping MPU still ACKs every I2C transaction, it just
// returns 0x00 from all of its data registers. Supply noise can equally leave
// the bus hung with a slave holding SDA low.
//
// Neither shows up as a failed read. Left unchecked, an all-zero accel sample
// normalizes to exactly 90 degrees of tilt: past the trigger threshold,
// permanently. Every sample is therefore checked for a plausible gravity
// magnitude before it is allowed anywhere near the flip decision.
//
// A stationary car reads 1g. Two bands, because "this sample isn't usable"
// and "this sensor is broken" are different claims:
//
//   outside VALID     -- dominated by dynamic acceleration (vibration, a
//                        landing, a kerb strike) rather than gravity. Skip the
//                        sample; it says nothing reliable about which way is
//                        up. NOT a fault -- a hard-driven car produces these
//                        constantly and must keep its flip recovery armed.
//   below FAULT_MIN   -- no meaningful acceleration at all. Nothing on Earth
//                        sustains this; a dead, asleep or disconnected sensor
//                        reads 0g and stays there. This is the actual failure
//                        signature being screened for.
constexpr float MPU_ACCEL_VALID_MIN_G = 0.50f;
constexpr float MPU_ACCEL_VALID_MAX_G = 2.50f;
constexpr float MPU_ACCEL_FAULT_MIN_G = 0.25f;

// Consecutive unusable samples before the sensor is declared faulty. At the
// 50ms read rate this is 2 seconds -- longer than any jump, landing, or
// one-off dropped read, short enough to park the servo promptly.
constexpr uint8_t MPU_FAULT_SAMPLES = 40;

// How often to retry the bus/sensor while faulted.
constexpr uint32_t MPU_RECOVERY_INTERVAL_MS = 1000;

// --- Flip recovery motion (asfFlip only -- see the section header) --------
//
// Ported from a reference implementation that drove the servo through the
// Arduino Servo library via attach(pin, 500, 2400) -- i.e. angle 0-180 maps
// linearly to a 500-2400us pulse.
constexpr int FLIP_SERVO_PULSE_MIN_US    = 500;
constexpr int FLIP_SERVO_PULSE_MAX_US    = 2400;
constexpr int FLIP_SERVO_PULSE_RANGE_DEG = 180;
constexpr int FLIP_SERVO_REST_POS = 180; // rest position (degrees)
constexpr int FLIP_SERVO_FLIP_POS = 0;   // full 180-degree throw from rest
constexpr uint32_t FLIP_SERVO_STEP_DELAY_MS = 1;  // ms per 1-degree step
constexpr uint32_t FLIP_HOLD_AT_TARGET_MS = 3000; // hold at flipped position
constexpr uint32_t FLIP_RETURN_HOLD_MS = 500;     // debounce back to rest
constexpr uint32_t FLIP_RETRY_WAIT_MS = 3000;     // retry if still inverted
constexpr uint32_t FLIP_TILT_TRIGGER_MS = 5000;   // past threshold this long

// Cap on how many times the recovery sequence will re-fire for one episode,
// or 0 to keep trying for as long as the car reads flipped.
//
// Currently 0: a car that cannot right itself is no use stranded, so it keeps
// working at it rather than giving up while nobody is there to help. The cost
// is that a car wedged somewhere the servo can never free it from will cycle
// until the pack is flat -- set this to 3 or so to trade that away for a
// bounded number of attempts.
constexpr uint8_t FLIP_MAX_ATTEMPTS = 0;


// =====================================================================
// 10. BATTERY TELEMETRY
// =====================================================================

// Resistor divider on the VBAT input (APIN_VBAT in target.h). R1 is the top
// leg, R2 the bottom. R1+R2 must be less than 3178.
constexpr unsigned int VBAT_R1 = 820;
constexpr unsigned int VBAT_R2 = 120;

// ADC resolution used for the reading.
constexpr unsigned int VBAT_ADC_BITS = 12;

// How often a smoothed voltage is produced, and how many raw samples go into
// each one. Samples are taken at VBAT_INTERVAL_MS / VBAT_SMOOTH.
constexpr uint32_t VBAT_INTERVAL_MS = 500;
constexpr unsigned int VBAT_SMOOTH = 5;

// Scale applied to the reported voltage. Use this to calibrate against a
// meter, or to change to the CRSF standard 0.1V scale.
constexpr float VBAT_SCALE = 1.0f;


// =====================================================================
// 11. CONSOLE
// =====================================================================

// Baud of the debug/console UART (CONSOLE_SERIAL in globals.h).
constexpr uint32_t CONSOLE_BAUD = 115200;

// Whether the live per-channel dump starts enabled. On by default: a receiver
// that is not delivering channels looks exactly like a receiver that is not
// connected, and the difference is only visible here -- so the monitor has to
// be running before anyone thinks to ask for it, not after. Toggle at runtime
// with the "channels" command.
constexpr bool CONSOLE_CHANNEL_MONITOR_DEFAULT = true;
constexpr uint32_t CONSOLE_CHANNEL_MONITOR_INTERVAL_MS = 500;

// Whether bytes the CRSF parser could not fit into a frame -- usually
// ExpressLRS log output on the same pad as the channel data -- are forwarded
// to the console. Off by default: that spam interleaved into the channel
// monitor makes the one diagnostic that matters unreadable. Toggle at runtime
// with the "log" command.
constexpr bool CONSOLE_LOG_RECEIVER_DEFAULT = false;

// Whether the terminal output carries accelerometer data, and in what form.
//
//   caOff    - no accelerometer anywhere in the console output. The channel
//              monitor line is receiver/throttle/steering/knife/trigger only.
//   caInline - the readings are appended to the channel monitor line, so
//              orientation and channels are read off one timestamped row:
//
//                ... TRIG=DISARMED(...) ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE
//
//              This adds NO extra console traffic beyond the ~30 characters
//              on a line that was being printed anyway.
//   caLine   - the readings get their own line at CONSOLE_ACCEL_INTERVAL_MS,
//              in the original format:
//
//                X;-66.4 , Y;-166.3 , Z;113.2 FLIP=TRUE
//
//              Use this when the MPU6050 itself is what is being looked at
//              and it needs sampling faster than the channel monitor prints.
//
// X/Y are the accelerometer-derived pitch and roll, Z is the angle from
// upright that flip detection acts on, and FLIP is whether the car currently
// reads as overturned. "ACC=NOMPU" in place of the numbers means the sensor is
// not returning usable gravity readings (see section 9) -- which is a
// different thing from the car being level, and is why it is not printed as
// an angle.
//
// caOff by default. At CONSOLE_ACCEL_INTERVAL_MS caLine prints four times a
// second against the channel monitor's twice, so the lines that matter for
// diagnosing the receiver end up buried two-to-one in orientation data -- and
// at 115200 baud the two together are enough console traffic to start costing
// CRSF frames. caInline avoids that entirely and is the better choice unless
// the extra sample rate is actually wanted.
//
// This is the printing only. The sensor keeps running in every mode: the same
// readings feed the movement alarm in section 8, the flip recovery in section
// 9 and the attitude telemetry sent back to the transmitter, none of which is
// affected by this.
//
// Toggle at runtime with the "accel" console command, which cycles the same
// three modes
constexpr eConsoleAccel CONSOLE_ACCEL_OUTPUT = caOff;
constexpr uint32_t CONSOLE_ACCEL_INTERVAL_MS = 250; // caLine only


// =====================================================================
// 12. CRSF LINK INTERNALS
//
// Timing of the receiver parser itself. These rarely need touching, but the
// failsafe cutoff in particular interacts with the packet rate set on the
// transmitter -- see RECEIVER_BAUD in section 1.
// =====================================================================

// Buffer is flushed if no data is received in this time.
constexpr unsigned int CRSF_PACKET_TIMEOUT_MS = 100;

// No channels for this long and the link is declared down, which runs the
// failsafe in section 5.
constexpr unsigned int CRSF_FAILSAFE_STAGE1_MS = 300;

// Minimum gap between telemetry frames leaving the port, for rpElrs.
//
// Crossfire is unpaced -- straight out, which is what a Crossfire link has
// the bandwidth for. ExpressLRS does not: telemetry rides in a slot every Nth
// uplink packet (the "telemetry ratio"), and a 900MHz link at 50Hz with the
// default ratio has roughly one slot a second, each carrying a few bytes.
// This firmware produces six frames a second between battery, attitude and
// flight mode -- an order of magnitude more than the link can lift. The
// frames the receiver cannot send pile up in its own UART buffer, and a
// receiver wired half duplex has our writes landing on top of the channel
// data it is trying to send us. 250ms is a rate the link can actually carry,
// and the queue below means the overflow is dropped here, where it costs
// nothing, rather than inside the receiver.
constexpr unsigned int TELEMETRY_INTERVAL_ELRS_MS = 250;

// Depth of that queue, and the largest frame it holds. The frames this
// firmware sends are 10-12 bytes (battery is the biggest at 12), and four
// slots covers the worst case of every sender firing in the same loop with
// room to spare.
constexpr uint8_t TELEMETRY_QUEUE_SLOTS = 4;
constexpr uint8_t TELEMETRY_SLOT_LEN = 16;
