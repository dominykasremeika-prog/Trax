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
//   7.  Armed trigger           <- ARM_TIMER_MINUTES: dead this long at boot
//   8.  Unattended alarm        <- ALARM_ENABLED: off unless switched on
//   9.  Orientation sensor and flip recovery
//   10. Battery telemetry
//   11. Console                     <- CONSOLE_CHANNEL_VALUES / CONSOLE_IMU_VALUES:
//                                      what the monitor prints
//   12. CRSF link internals
//   13. Hardware selector pads  <- two solder jumpers, read once at boot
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
//   rpAuto - work it out at boot. Not a wire format: the firmware probes
//            for the others and settles on whichever answers, so the same
//            binary runs on either link. See RECEIVER_PROTOCOL below.
enum eReceiverProtocol { rpCrsf, rpSbus, rpElrs, rpAuto };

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

// Which idle conditions have to hold before the car goes to sleep. See
// SLEEP_REQUIRE in section 4.
//
//   srBoth         throttle idle AND steering still. The safe one.
//   srEither       either alone is enough.
//   srThrottleOnly the steering is not consulted at all.
enum eSleepRequire { srBoth, srEither, srThrottleOnly };

// How the knife channel drives the blade. See KNIFE_CONTROL_MODE, section 6.
//
//   kcLatch        a switch: the blade is either home or fully out, and the
//                  channel only says which.
//   kcProportional a potentiometer: the blade follows the channel to any
//                  position between its two ends.
enum eKnifeControl { kcLatch, kcProportional };

// Speed mode, selected at runtime by the three-position switch on
// CH_SPEED_MODE. Scales the throttle; see section 4.
enum eSpeedMode { smLow, smMedium, smMax };

// What is allowed to deploy the aux servo, selected at runtime by the
// three-position switch on CH_AUX_TRIGGER. See section 5.
//
//   atSwitch - the latch channel only. The orientation sensor is ignored,
//              however far over the car is.
//   atGyro   - the orientation sensor only. The latch channel is ignored,
//              so the servo cannot be deployed by hand.
//   atBoth   - either. Whichever asks first gets it, and the other cannot
//              interrupt a sweep that is already running.
enum eAuxTrigger { atSwitch, atGyro, atBoth };

// Which feature owns the one shared servo output. See AUX_SERVO_FUNCTION in
// section 5 -- knife and flip recovery drive the same physical pin, so
// exactly one of them can be live at a time.
enum eAuxServoFunction { asfKnife, asfFlip, asfNone };

// Which raw channel values the channel monitor line carries. See
// CONSOLE_CHANNEL_VALUES in section 11.
enum eConsoleChannels { ccNone, ccMapped, ccAll };

// Where and how often the orientation sensor readout is printed. See
// CONSOLE_ACCEL_OUTPUT in section 11.
enum eConsoleAccel { caOff, caInline, caLine };

// What that readout consists of: the derived angles, the raw accelerometer,
// the raw gyro, or combinations. See CONSOLE_IMU_VALUES in section 11.
enum eConsoleImuValues { ivAngles, ivAccel, ivGyro, ivAccelGyro, ivAll };

// Which orientation sensor is fitted. See IMU_TYPE in section 9 -- this is
// the one line to change when the board is built with the other part.
enum eImuType { imuMpu6050, imuLsm6dsl };


// =====================================================================
// 1. RECEIVER AND LINK
// =====================================================================

// Which receiver is fitted. Currently: a 915MHz ExpressLRS nano RX.
// rpAuto removes the reflash when the link changes. The two protocols cannot
// be listened for at once -- CRSF is 420000 8N1 and SBUS is 100000 8E2, and
// a UART is one or the other -- so the firmware tries each in turn until one
// of them produces real frames, and then stays there.
//
// What counts as "real" is the parsing that already exists, which is the
// point: CRSF frames must pass their CRC, and SBUS frames must satisfy the
// header, the end byte and the reserved flag bits (section 12). Neither is
// something noise supplies by accident, so the probe cannot settle on a
// protocol that is not actually there.
//
// It keeps probing until it finds something, so powering the car before the
// transmitter is fine -- it locks on whenever the link appears. Once locked
// it stays locked: a dropout must not be able to make the car change its
// mind about what it is listening to. Changing the link therefore needs a
// power cycle, which is the thing this replaces a reflash with.
//
// CRSF framing is adopted as rpElrs, because the only difference between
// the two CRSF entries is how telemetry is paced and ExpressLRS's pacing is
// the conservative one -- it is correct on a Crossfire link too, merely
// slower. Name rpCrsf explicitly if that matters.
constexpr eReceiverProtocol RECEIVER_PROTOCOL = rpAuto;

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
constexpr bool RECEIVER_TELEMETRY = false;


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
constexpr int CH_KNIFE        = CH12;
constexpr int CH_TRIGGER_ARM  = CH5;
constexpr int CH_TRIGGER_FIRE = CH6;

// The two three-position mode switches. CH_NONE disables either one, which
// leaves its feature at the configured default for the whole session.
constexpr int CH_SPEED_MODE   = CH7;
constexpr int CH_AUX_TRIGGER  = CH8;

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
constexpr int STEERING_LIMIT_LEFT_US  = 1000; // the far end below centre
constexpr int STEERING_LIMIT_RIGHT_US = 2000; // the far end above centre

// Centre of the steering OUTPUT: the pulse width sent to the servo when the
// stick is at neutral, and the point the limits above measure travel from.
// This is the trim -- raise or lower it until the wheels point dead straight
// with the stick centred, and the limits above stay measured from wherever
// that turns out to be1530 and 1570
constexpr int STEERING_CENTRE_US = 1500;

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

// How far the commanded position must move before the servo is actually sent
// a new pulse. 0 disables it and writes every frame, as this did before.
//
// WHAT THIS FIXES: wheels that twitch or buzz while the stick is held still.
// A receiver does not deliver a perfectly constant number -- a few
// microseconds of wander frame to frame is normal and comes from the
// transmitter's own ADC as much as from the link. Nothing above filters it:
// steeringApplyLimit() scales and bounds the value, and the result went
// straight to pwm_start(). At the SBUS frame rate that is 70-140 servo
// updates a second, each one or two microseconds different from the last,
// which a servo answers by hunting around the position it is already at.
//
// A hold threshold rather than a dead zone around centre, and that
// distinction matters: the noise is there at every stick position, not only
// at neutral, so a centre-only deadband would leave the wheels twitching
// everywhere except straight ahead. Measured against the position last sent,
// so the servo simply is not told about movement too small to have been
// asked for.
//
// It costs a little precision: the output can sit up to this far from what
// the stick is strictly asking for, and a very slow sweep arrives in steps
// this size. At a few microseconds against the 500us of travel in
// STEERING_FULL_LOCK_US that is well under a percent, and far below what the
// linkage's own slop contributes.
//
// 3us suits a clean link. Raise it if the wheels still move at rest -- the
// console's channel monitor shows how far the channel is actually wandering,
// and this wants to be a little above that. Note a value above the jitter
// does NOT slow the steering down: a real input clears the threshold on its
// first frame and is passed on in full.
constexpr int STEERING_DEADBAND_US = 3;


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
constexpr eThrottleMode THROTTLE_MODE = tmCalibration;

// --- Sleep mode ---------------------------------------------------------
//
// Stops driving the servos once the car has plainly been parked. A servo
// holding a position hunts around it, draws current doing so and makes a
// noise, all of which is wasted on a car that is standing still; cutting the
// pulses lets it go limp.
//
// WAKES ON: a deliberate stick movement, the orientation sensor reporting
// the car overturned, or the unattended alarm starting its warning sweep --
// that sweep drives the steering, and sleeping through it would leave the
// one signal a returning owner is meant to see with no power behind it.
//
// READ THIS BEFORE SETTING srEither. "The steering has not moved for 15
// seconds" is also an exact description of holding a straight line at speed,
// so on srEither a car driven down a long straight will switch its own
// steering off mid-drive. srBoth cannot do that, because the throttle is not
// idle while the car is moving, and it is the default for that reason. The
// other two are offered for cars used in ways where that cannot arise.
constexpr bool SLEEP_ENABLED = true;
constexpr eSleepRequire SLEEP_REQUIRE = srBoth;
constexpr uint32_t SLEEP_IDLE_MS = 15000;

// Which outputs lose their pulses while asleep.
//
// The throttle is false by default and wants thinking about before it is
// changed: an ESC reads absent pulses as a lost signal, and many answer with
// a beep, a re-arm, or a refusal to start until the signal has been clean
// again for a while. That is a worse idle than the one being cured. The
// armed trigger output is not a servo and is never involved.
constexpr bool SLEEP_DISABLE_STEERING = true;
constexpr bool SLEEP_DISABLE_AUX      = false;
constexpr bool SLEEP_DISABLE_THROTTLE = false;

constexpr bool SLEEP_WAKE_ON_FLIP = true;

// The hysteresis, as two thresholds per input rather than one.
//
// A channel wanders a couple of microseconds without anybody touching it. A
// single threshold would have to treat that wander either as driving -- so
// the car never sleeps -- or as nothing -- so a genuine small input never
// wakes it. So the movement that KEEPS the car awake is smaller than the
// movement that WAKES it, and the gap between them is the dead space the
// wander lives in.
//
// IDLE_US values want to be a little above the +/- span the console's
// channel monitor shows on those channels at rest. WAKE_MOVE_US wants to be
// comfortably above them again, and below the smallest input worth waking
// for.
constexpr int SLEEP_THROTTLE_IDLE_US = 25;
constexpr int SLEEP_STEERING_IDLE_US = 15;
constexpr int SLEEP_WAKE_MOVE_US     = 40;

// --- Speed modes --------------------------------------------------------
//
// A three-position switch that scales the throttle, so the same car can be
// driven gently indoors and flat out outside without reflashing it.
//
// The scale is applied to two things together:
//
//   TRAVEL     how far from neutral the stick is allowed to command. At a
//              third, full stick asks for a third of the throw, in both
//              directions, and everything between stays proportional -- the
//              stick is not simply clipped at a third of its range.
//   RAMP TIME  the times below are scaled by the same figure.
//
// Scaling both is what makes a mode feel like a smaller version of the car
// rather than the same car with less top end. Note what it does to the rate:
// ramp duration already scales with distance, so a third of the travel over
// a third of the time is three times the acceleration it would otherwise
// have had. Low mode is therefore brisk to its lower limit, not sluggish to
// it. If that is not what you want, set the three scales to 1/3, 2/3 and 1
// but leave SPEED_MODE_SCALES_RAMP false so only the travel changes.
//
// The default applies before the switch has ever been read, and whenever
// CH_SPEED_MODE is CH_NONE. smMax means "behaves exactly as it did before
// this feature existed", which is the right thing for a car whose switch is
// not wired yet.
constexpr bool SPEED_MODES_ENABLED = true;
constexpr eSpeedMode SPEED_MODE_DEFAULT = smMax;
constexpr bool SPEED_MODE_SCALES_RAMP = true;

constexpr float SPEED_MODE_LOW_SCALE    = 0.3333f;
constexpr float SPEED_MODE_MEDIUM_SCALE = 0.6667f;
constexpr float SPEED_MODE_MAX_SCALE    = 1.0f;

// Neutral/stopped for a car ESC, and the point the ramps measure travel from.
constexpr int THROTTLE_NEUTRAL_US = 1500;

// How far either side of THROTTLE_NEUTRAL_US the stick must move before the
// throttle does anything at all. Inside this band the ESC is sent exactly
// neutral. 0 disables it.
//
// WHAT THIS FIXES: a car that creeps, or blips, when nobody is asking it to.
// A throttle channel does not sit perfectly still -- the transmitter's own
// gimbal and ADC wander a few microseconds, a spring-centred trigger does
// not return to precisely the same place twice, and a knock against the
// stick is a real input as far as everything downstream is concerned. None
// of that is throttle, and this is where it is thrown away.
//
// A band around neutral, NOT the hold threshold that STEERING_DEADBAND_US
// applies. The two faults are different: steering twitches at every stick
// position, so what it needs is a threshold on movement. Throttle only
// needs protecting around the one position where "no throttle" is meant,
// and a movement threshold there would not help -- a stick resting 10us off
// neutral is perfectly steady, and steadily asking the car to creep.
//
// SIZING IT. Set it above the wander you actually measure, which the
// console's channel monitor reports as the +/- span on CH_THROTTLE, and
// leave some margin. 15us suits a clean link. What it costs is that much of
// the throw: at 15us against the 500us of THROTTLE_RAMP_SPAN_US that is 3%,
// and the stick position where the car starts to move shifts by the same
// amount.
//
// Entering the band is a step down to neutral rather than a ramp, which is
// what makes it a deadband and not another filter: lifting off inside the
// band stops the car now. Leaving it steps up by the same amount, so keep
// the band small -- a large one would make the throttle pick up with a
// lurch. Most ESCs have a neutral deadband of their own, usually wider than
// this, so a small band here is normally invisible in how the car drives.
//
// Bypassed entirely in tmCalibration, along with the ramps and the brake
// limit, so the ESC is taught its range from an unaltered stick.
constexpr int THROTTLE_NEUTRAL_RANGE_US = 15;

// The distance that defines every ramp rate below: a ramp time is the time
// taken to travel this far, i.e. a full neutral-to-maximum application.
// Smaller stick movements cover less ground and so take proportionally less
// time, which is what makes the rate constant rather than the duration.
constexpr int THROTTLE_RAMP_SPAN_US = 500;

// Largest change a stick channel may make between two frames before the
// reading is treated as impossible and held at its previous value. 0
// disables the check.
//
// WHAT THIS IS FOR: a corrupt frame that disturbs one channel and leaves the
// rest of the frame plausible passes every structural check in section 12,
// because nothing in an SBUS frame says what its channel values ought to be.
// The only thing left that marks it out is the size of the step: sticks have
// mass and fingers have limits, and a full-throw jump between two frames 7ms
// apart is not something a hand did.
//
// SIZING IT. A full 1000us throw slammed in 100ms is about 70us per frame on
// SBUS; the quickest flick a person can manage is perhaps twice that. 250us
// is comfortably clear of both and still far below the ~1000us excursions
// corruption produces. Raise it if fast inputs feel like they are being
// swallowed; the console's channel monitor shows how far your channels
// actually move frame to frame.
//
// Applies to the four stick channels only (1-4). Switch channels are meant
// to step the whole way at once, so the same rule would refuse every genuine
// switch flick.
//
// HELD, not clamped: the previous reading stands for that frame and the next
// frame is judged against it. A clamp would let a run of corrupt frames walk
// the output across the full range in steps just under the limit. One frame
// of a real fast movement is deferred, not lost -- the following frame is
// within the limit of the one before it and goes through.
//
// Works with CONTROL_MEDIAN_FILTER below rather than instead of it: the
// median removes a lone bad sample outright, this catches a bad one that
// arrives two frames running.
constexpr int STICK_MAX_STEP_US = 250;

// Whether the throttle and steering channels are passed through a
// median-of-three filter before anything acts on them. 0 disables it.
//
// WHAT THIS FIXES: brief twitches on an otherwise healthy link -- the
// throttle blipping, or the wheels flicking, for a fraction of a second with
// nothing on the channel monitor to show for it.
//
// Those are single corrupt frames. The checks in section 12 reject the great
// majority, but one that disturbs a single channel and leaves the flags byte
// plausible satisfies every one of them, because nothing in a frame says
// what its channel values ought to be. It is accepted, the ramp sets off
// towards it, and the next good frame pulls it back -- a blip too short to
// move the car but long enough to see.
//
// A median of the last three readings removes it completely, and that is a
// property of the median rather than a threshold that happens to be set
// well: of three samples where only one is wrong, the middle one is always
// a good one. There is nothing to tune and nothing for an unusual value to
// slip past.
//
// WHAT IT COSTS is one frame of delay on a genuine movement, because a real
// change has to appear in two samples before it becomes the median. That is
// 7ms on SBUS and 4ms on CRSF -- below what a driver can perceive, and far
// less than the ramps in this section deliberately add.
//
// It is not a substitute for the frame checks in section 12. Those reject a
// corrupt frame outright, so no channel is disturbed; this only limits the
// damage of one that gets past them. Both are wanted.
constexpr bool CONTROL_MEDIAN_FILTER = true;

// How stale the last accepted channel reading may be before the throttle
// stops acting on it. 0 disables the check.
//
// WHAT THIS FIXES: the car continuing to accelerate -- or starting to --
// after the commands have stopped arriving.
//
// The ramp carries the output towards a target over THROTTLE_RAMP_MS, and it
// had no idea how old that target was. Nothing re-examined it until the link
// was declared down, which takes CRSF_FAILSAFE_STAGE1_MS (300ms). So any
// target standing when the frames stopped kept being driven towards for 300
// milliseconds: at a 500ms ramp that is 60% of full throw, applied to a car
// nobody is commanding any more, and then snapped back by the failsafe.
//
// It only needs one bad frame to put a high target there. SBUS has no CRC,
// and while the filters in section 12 reject the great majority of corrupt
// frames, "the great majority" is not "all" -- and a single frame that slips
// through sets the ramp running towards whatever it claimed.
//
// Treating the stale target as neutral means the car slows on its braking
// ramp the moment commands stop, instead of accelerating into the gap. That
// is the right default in every case: a real dropout, a burst of corruption,
// or a receiver that has stopped talking.
//
// SIZING IT. Frames arrive every 7ms on SBUS and every 4ms on CRSF, so this
// is counted in missed frames: 100ms is 14 missed SBUS frames, well beyond
// any normal gap and well beyond the three consecutive frames
// SBUS_GLITCH_MAX_REJECTS may refuse. Lower is safer and more twitchy; much
// below 50ms risks reacting to ordinary jitter in frame arrival.
//
// This does not replace the failsafe, it precedes it: CRSF_FAILSAFE_STAGE1_MS
// still declares the link down and OUTPUT_FAILSAFE still applies.
constexpr uint32_t THROTTLE_COMMAND_TIMEOUT_MS = 100;

// Throttle ramp. Slams of the throttle stick are smoothed out before they
// reach the ESC: THROTTLE_RAMP_MS is how long a full neutral-to-maximum
// application takes to arrive, and smaller movements take proportionally
// less. Set THROTTLE_RAMP_MS to 0 to pass the stick straight through.
//
// Applies to throttle going *up* -- away from neutral, in either direction.
constexpr eThrottleRamp THROTTLE_RAMP_MODE = trExponential;
constexpr uint32_t THROTTLE_RAMP_MS = 500;

// Braking ramp: throttle coming *down* -- lifting off, braking, stopping.
// Time has the same meaning as above (a full-scale change), so smaller stick
// movements take proportionally less. Set to 0 for an immediate stop.
//
// This deliberately slows the car more gently than a bare stick release
// would. A link loss is NOT affected -- failsafe still cuts straight to
// neutral with no ramp at all.
constexpr eThrottleRamp THROTTLE_BRAKE_RAMP_MODE = trExponential;
constexpr uint32_t THROTTLE_BRAKE_RAMP_MS = 200;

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
constexpr float THROTTLE_RAMP_START_PCT = 0.0f;         // forward side
constexpr float THROTTLE_BRAKE_RAMP_START_PCT = 50.63f; // brake/reverse side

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
// How long the output must sit at neutral before the opposite direction is
// allowed. 0 removes the hold.
//
// A car ESC will not reverse until it has seen a settled neutral; that is
// its own protection against a direction change at speed, and it is why
// reverse can appear to need asking for twice. The firmware now applies the
// pause itself, so the first request works -- it just takes this long to
// take effect.
//
// It applies however neutral was reached: thrown straight from forward to
// reverse, or driven the ordinary way with a pause in between. Only time
// genuinely spent at neutral counts.
//
// Too short and the ESC still refuses the first request, which is the fault
// this exists to prevent; most want somewhere between 100 and 500ms. Too
// long and reverse feels unresponsive. Raise it until reverse engages first
// time, every time.
constexpr uint32_t THROTTLE_REVERSE_DWELL_MS = 250;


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

// NUM_OUTPUTS has to cover every index above and match OUTPUT_FAILSAFE below.
// Lowered on its own it still compiles far enough to produce "too many
// initializers for 'const int [2]'" pointing at the closing brace of
// OUTPUT_FAILSAFE, which says nothing about the setting that actually caused
// it -- so the real problem is named here instead.
static_assert(THROTTLE_OUTPUT_INDEX < NUM_OUTPUTS
           && AUX_SERVO_INDEX < NUM_OUTPUTS
           && STEERING_OUTPUT_INDEX < NUM_OUTPUTS,
    "NUM_OUTPUTS (config.h section 5) is smaller than one of the output "
    "indexes beside it. Every *_OUTPUT_INDEX / AUX_SERVO_INDEX must be less "
    "than NUM_OUTPUTS, OUTPUT_FAILSAFE must have exactly NUM_OUTPUTS entries, "
    "and OUTPUT_PIN_MAP in target.h must list that many pins.");

// --- What may deploy the aux servo --------------------------------------
//
// AUX_SERVO_FUNCTION below decides WHAT is bolted to the servo. This decides
// what is allowed to DEPLOY it, from a three-position switch on
// CH_AUX_TRIGGER, without reflashing:
//
//   atSwitch  the latch channel only -- a blade fired by hand, or an arm
//             deployed by hand, with the orientation sensor ignored however
//             far over the car is
//   atGyro    the orientation sensor only -- automatic, and the latch
//             channel cannot deploy it
//   atBoth    either, whichever asks first
//
// It means one thing for each servo function. With asfKnife the blade is
// normally switch-fired, and atGyro makes it fire on its own when the car
// goes over. With asfFlip the arm is normally gyro-fired, and atSwitch makes
// it a manual deploy. atBoth gives both behaviours at once in either case.
//
// Whichever source starts a sweep owns the servo until that sweep finishes.
// The other cannot interrupt it: the two would otherwise both be tracking
// where they believe the servo is, which is the same desync that stops the
// knife and the arm sharing the output in the first place.
//
// false leaves the firmware behaving as it did before the selector existed,
// which is both sources permitted. AUX_TRIGGER_DEFAULT applies until the
// switch has been read, and whenever CH_AUX_TRIGGER is CH_NONE.
constexpr bool AUX_TRIGGER_SELECTABLE = true;
constexpr eAuxTrigger AUX_TRIGGER_DEFAULT = atSwitch;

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
// --- How the channel drives the blade -----------------------------------
//
// kcLatch is the original behaviour: a switch, two positions, with the
// thresholds and the confirm time above deciding which. kcProportional makes
// the blade follow a potentiometer to anywhere between its ends.
//
// The two ends are the same either way -- KNIFE_REST_POS and KNIFE_CUT_POS
// below are the whole of the blade's travel in both modes, so a linkage set
// up for one is still correct for the other.
//
// What changes with kcProportional:
//
//   The latch thresholds and KNIFE_CONFIRM_MS stop being used. A pot does
//   not have an "on" position to confirm, and a confirm delay on a
//   continuous input would simply lag it.
//
//   The safe-start interlock still applies, measured at the rest end
//   instead: the blade will not follow the pot until the pot has been seen
//   at rest once since power-up or since the link returned. Without that, a
//   car switched on with the pot left mid-travel would drive the blade out
//   immediately.
//
//   KNIFE_MAX_CUT_MS applies only at the fully-out end, where the servo can
//   be stalled against its stop. Holding the blade at an intermediate
//   position is an ordinary thing to do with a pot and is not timed out.
constexpr eKnifeControl KNIFE_CONTROL_MODE = kcProportional;

// The ends of the pot's own travel, used only by kcProportional. These are
// what the blade's two ends are mapped onto, so a channel that does not
// reach 1000-2000 would otherwise never reach full travel: set them to what
// the channel monitor actually shows at each end of the pot.
//
// KNIFE_LATCH_POLARITY still decides which end is which, so a reversed pot
// is fixed there rather than by swapping these.
constexpr int KNIFE_INPUT_MIN_US = 1000;
constexpr int KNIFE_INPUT_MAX_US = 2000;

// Snapping and holding at the ends, for kcProportional.
//
// A pot does not sit still: its last few microseconds wander, and a blade
// asked for 178 degrees when the pot is nominally at the end sits just off
// its stop, hunting. So the last stretch of travel at each end is treated as
// the end itself.
//
//   BAND        how close to an end the input must come to snap to it
//   HYSTERESIS  how much FURTHER it must then move to leave again
//
// The hysteresis is what stops the output flickering in and out of the end
// when the pot is parked right at the edge of the band -- without it, the
// band's own boundary becomes the new place to jitter around. Together they
// mean an end, once reached, is held until the pot has genuinely been moved
// off it.
//
// Both are in microseconds of channel travel. 30 and 20 against the 1000us
// of pot travel is 3% to snap and 5% to release.
constexpr int KNIFE_ENDPOINT_BAND_US = 30;
constexpr int KNIFE_ENDPOINT_HYSTERESIS_US = 20;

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
// confirm on both. Optionally a hit registered by the accelerometer can stand
// in for the fire switch -- IMPACT_ENABLED below, off by default. Compiled out
// entirely on targets with no DPIN_TRIGGER.
//
// Two further interlocks sit underneath all of that and gate the output
// itself rather than the arming logic, so nothing -- not the switches, and
// not the unattended alarm in section 8 -- can get past them:
//
//   ARM_TIMER_MINUTES  the output is dead for this long after power-up
//   (not configurable) the output is dead until the next power cycle if the
//                      arm channel OR the fire channel was on at boot, or was
//                      still on ARM_TIMER_CHECK_MS after the timer expired
// =====================================================================

// --- Three-position switches ------------------------------------------
//
// Where the two mode switches' travel is divided. A three-position switch is
// not two two-position switches: the middle is a real position and has to be
// recognised as one, which is why these are their own thresholds rather than
// the knife and trigger bands. Those two are deliberately far apart so that
// anything near the middle reads as NEITHER end -- exactly the wrong answer
// here.
//
// Measured travel on this radio is 988 / 1500 / 2011, so the split points
// sit halfway between the positions with room to spare either side.
constexpr int SWITCH3_LOW_MAX_US  = 1300;
constexpr int SWITCH3_HIGH_MIN_US = 1700;

// Outside this band the reading is not a switch position at all -- an unset
// channel, a corrupt packet, or a channel nothing is mapped to. The mode
// then holds whatever it last read: a dropout is not a request to change
// speed, and the throttle has its own failsafe for the dropout itself.
constexpr int SWITCH3_VALID_MIN_US = 900;
constexpr int SWITCH3_VALID_MAX_US = 2100;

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

// (moved: see THROTTLE_COMMAND_TIMEOUT_MS in section 4)

// Maximum time the output is allowed to stay HIGH for any one firing, from
// either path (switches or the unattended alarm below). When it expires the
// output drops and the alarm goes straight back to monitoring from scratch,
// so a firing is a single bounded event rather than something that latches
// the feature off. 0 disables the limit and restores hold-for-as-long-as-
// commanded.
constexpr uint32_t TRIGGER_MAX_HIGH_MS = 30UL * 1000UL; // 30 seconds

// --- Impact firing ------------------------------------------------------
//
// A second way to pull the trigger once it is armed: a hit. Off by default.
//
// With this on, the output fires when the accelerometer reads more than
// IMPACT_THRESHOLD_G while the trigger is ARMED. ARMED means exactly what it
// means for the fire switch, so every interlock on that path applies to this
// one unchanged, and there is nothing to set up separately:
//
//   - the arm switch must be confirmed ON (TRIGGER_CONFIRM_MS), after the
//     safe-start interlock has seen it OFF at least once
//   - the ARM_TIMER_MINUTES boot lockout must have expired
//   - neither switch may have latched the boot / ARM_TIMER_CHECK_MS lockout
//   - the link must be up with valid channel data. Losing it disarms this
//     path exactly as it disarms the fire switch, and a reconnect goes back
//     through safe-start before either can arm again
//
// The hit stands in for the fire switch and for nothing else: it cannot arm,
// and it does nothing while disarmed -- a knock taken with the arm switch
// down is forgotten, not held over to fire the moment the switch goes up.
// Both switches held ON still fires exactly as before, on or off.
//
// Once fired the output stays HIGH until the arm switch is turned off --
// that is how it is silenced, and arming again makes it live again -- or
// until TRIGGER_MAX_HIGH_MS runs out, whichever comes first. After a timeout
// the next hit while still armed fires afresh.
//
// The console prints one line for every hit over the threshold, whether it
// fired or not: "firing", or the trigger state that stopped it (BOOTWAIT is
// the boot lockout, DISARMED is the arm switch, and so on). A wall that did
// is therefore never a mystery -- the line says which interlock held it.
// Being constexpr, false folds the whole path out of the build.
constexpr bool IMPACT_ENABLED = false;

// Total acceleration, in g, that counts as a hit. Total, not on top of
// gravity: a car sitting still reads 1.0g, so 2.0 is a shock of at least 1g
// beyond that from whichever direction it comes. Must be above 1.0, or it
// fires at rest; the build refuses a value that low.
//
// The sensor is set to +/-4g (flip.cpp), so nothing past ~3.9g can be
// measured on one axis and a threshold there or above can never fire -- the
// build refuses that too. To find the right number, set CONSOLE_IMU_VALUES
// (section 11) to ivAccel and watch PEAK_G on the console: it is the largest
// reading since the previous line, so driving into the wall and reading it
// off is the whole calibration. Then set this below what the wall reads and
// above what a kerb does.
constexpr float IMPACT_THRESHOLD_G = 3.0f;

// How often the accelerometer is sampled for a hit while IMPACT_ENABLED,
// independently of IMU_READ_INTERVAL_MS (section 9), which stays the rate of
// the orientation pipeline and its filters and is not affected by this. A
// car stopping against a wall is a pulse of a few tens of milliseconds: at
// the orientation rate of 50ms it is a coin toss per hit whether a sample
// lands inside it at all, which is not good enough for something the
// trigger depends on.
//
// 10ms suits both supported parts. The LSM6DSL produces a new sample every
// 9.6ms at the 104Hz it is configured for, so reading faster only re-reads
// the same one; the MPU6050 samples at 1kHz behind its ~44Hz low-pass, so it
// can go lower if a shorter, sharper hit has to be caught. Each read is about
// 0.5ms on the 400kHz I2C bus, so 10ms costs roughly 5% of the loop and
// blocks for far less than the receive buffer's slack (see the note above
// loop() in main.cpp). Ignored while IMPACT_ENABLED is false.
constexpr uint32_t IMPACT_SAMPLE_INTERVAL_MS = 10;

// --- Boot lockout -------------------------------------------------------
//
// Milliseconds after power-up during which the output cannot go HIGH at all,
// whatever is asking for it. The switches still read, the arm/disarm state
// machine still runs and the console still reports what it sees -- the pin
// simply stays LOW until this has elapsed.
//
// This is the blanket interlock across the whole feature, not a per-path
// delay: it covers the switch path and the unattended alarm in section 8
// equally, and it cannot be armed around, waited out with the switches held,
// or shortened by anything at runtime. Its job is the window nobody is
// watching -- the model being carried to where it is going, the transmitter
// being switched on, the receiver binding, a brownout mid-handling that
// silently restarts the board -- during which the one guaranteed-safe state
// for the output is off.
//
// The clock starts inside triggerSetup(), which main.cpp calls as its first
// statement, so it starts as close to power-up as firmware can get.
//
// MINUTES, which is the unit this is actually thought about in -- "dead for
// the first couple of minutes while the model is carried out and switched on".
// It used to be milliseconds under a name that did not say so, which is a bad
// trade for a safety interlock: 1 reads as a minute, means a millisecond, and
// leaves the output live from power-up while the config still reads as though
// it were not.
//
// Whole minutes only. 0 removes the delay entirely.
constexpr uint32_t ARM_TIMER_MINUTES = 1; // @range 0 120

// Derived from the setting above -- not a setting itself, and nothing in the
// firmware is set in milliseconds here any more. Milliseconds is simply what
// millis() counts in, so this is where the one conversion lives.
constexpr uint32_t ARM_TIMER_MS = ARM_TIMER_MINUTES * 60UL * 1000UL;

// How long to watch the two switches at the moment the boot lockout runs out.
//
// That instant is where the output stops being unconditionally
// dead and becomes something the switches can drive. This is the check that
// nobody has spent that time leaving a switch up: for this long after the
// timer expires, either switch reading ON latches the same permanent lockout
// the boot check below does, and the output stays dead until the next power
// cycle.
//
// It closes the window the boot check cannot see. That one samples the very
// first frame after power-up and is then finished, so a switch flicked up part
// way through the wait -- knocked in a pocket, caught while the model was being
// set down, or simply set early by someone expecting to use it -- passes it
// untouched and is sitting there, already confirmed, at the moment the output
// goes live.
//
// The lockout latches on the first ON seen anywhere in this window rather than
// on one held for all of it. That means a single glitched packet landing
// inside the ON band can lock the output out for the session, which is
// accepted deliberately: a spurious lockout costs a power cycle, and the
// failure it guards against costs a firing nobody asked for.
//
// 0 disables the check and lets the boot lockout expire silently.
constexpr uint32_t ARM_TIMER_CHECK_MS = 1000; // 1 second

// NOT CONFIGURABLE, and deliberately so: if CH_TRIGGER_ARM *or* CH_TRIGGER_FIRE
// is reading ON in the first valid frame received after power-up, the output is
// locked out until the next power cycle and can never go HIGH in that session
// -- again from either path, the alarm included. Either switch is enough; they
// do not both have to be up.
//
// The ARM_TIMER_CHECK_MS window above latches this same lockout. The two
// checks ask the same question at the two moments that matter -- when the
// firmware first sees the switches, and when the output first becomes able to
// act on them -- and both are answered by the same power cycle.
//
// A switch already sitting on when the link comes up is not a firing command.
// It is a transmitter that was put away with it up, a model switched on
// underneath a live transmitter, or a board that has reset on its own with the
// sticks untouched, and in all three the operator's hands are nowhere near the
// switches. It does not clear when the switches are cycled -- power-cycling
// the board is the only way out, so the recovery is deliberate and physical.
//
// Why either switch and not only both:
//
//   Fire alone is the dangerous one. TRIGGER_CONFIRM_MS starts counting on
//   that first frame and never restarts while the switch stays up, so the
//   confirm is already satisfied and stays satisfied. Without this lockout the
//   next deliberate arm would put the output HIGH the moment arming confirmed,
//   with no separate pull of the trigger -- the two-switch sequence collapsed
//   into one action, which is the one thing this whole feature exists to stop.
//
//   Arm alone is already refused by the safe-start interlock, which will not
//   permit arming until it has seen that switch OFF. That is a recoverable
//   state rather than a lockout, but a switch left up through a power cycle is
//   not the same thing as one being flicked during a session, and it is not
//   worth two different answers to the same mistake.
//
// A channel sitting in the dead band between the two thresholds reads as
// neither ON nor OFF and does not latch this.
//
// The console reports this as TRIG=LOCKOUT, and it is printed to the console
// once at the moment it latches.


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
//
// The whole section is OFF by default -- see ALARM_ENABLED immediately below.
// =====================================================================

// >>> THE MASTER SWITCH FOR EVERYTHING ELSE IN THIS SECTION. <<<
//
// false (the default) removes the unattended alarm completely. The trigger
// output then answers to CH_TRIGGER_ARM and CH_TRIGGER_FIRE and to nothing
// else: the signal-loss countdown, the movement check, the link-qualify
// accounting and the steering warning sweep are all inert, and losing the
// link does exactly what it did before this feature existed -- drops the
// output LOW and holds it there.
//
// Everything else in this section is read only when this is true, so the
// values below can be left as they are while it is false; they describe an
// alarm that is not running. Being constexpr, switching it off also folds the
// alarm out of the build rather than leaving it running and ignored.
//
// The switch path is unaffected either way. The boot lockout and the one in
// section 7 still apply when this is true -- turning the alarm on does not
// buy the output any way past them.
constexpr bool ALARM_ENABLED = false;

// Everything is held off for this long after power-up. That covers setting
// the car down, walking back to the pits, and switching the transmitter on --
// all of which look exactly like "no link" from here.
constexpr uint32_t ALARM_BOOT_DELAY_MS = 1UL * 60UL * 1000UL; // 1 minute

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
constexpr uint32_t ALARM_LINK_QUALIFY_MS = 1UL * 60UL * 1000UL; // 1 minutes

// How long the link must have been gone before the alarm fires on its own.
// The countdown only runs once ALARM_LINK_QUALIFY_MS above has been met.
constexpr uint32_t ALARM_SIGNAL_LOST_MS = 1UL * 60UL * 1000UL; // 1 minutes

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
constexpr uint32_t ALARM_MOTION_ARM_DELAY_MS = 10UL * 1000UL; // 10 seconds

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
// accelerometer readout in section 11. Everything from IMU_TYPE down to
// IMU_RECOVERY_INTERVAL_MS belongs to it.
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

// >>> WHICH ORIENTATION SENSOR IS FITTED. <<<
//
// This is the only line to change to move between the two parts. Everything
// that differs between them -- I2C address, register map, configuration
// sequence, burst layout, byte order and both scale factors -- follows from
// it in flip.cpp. Nothing else in this section changes.
//
//   imuMpu6050 - InvenSense MPU6050, as on a GY-521 breakout.
//   imuLsm6dsl - ST LSM6DSL.
//
// constexpr, so the driver for the part that is NOT fitted folds out of the
// binary entirely and costs no flash -- the same way AUX_SERVO_FUNCTION in
// section 5 compiles out whichever feature is not selected.
//
// The console boot banner prints the selected part as "imu=", so a capture
// records which driver the firmware on the board was actually built with.
// Getting this wrong is not subtle: WHO_AM_I will not match, the console says
// "IMU not responding" and orientation stays permanently unknown.
constexpr eImuType IMU_TYPE = imuMpu6050;

// I2C address of each part, used only when that part is the one selected
// above. Both are the AD0/SA0-low address; the alternative is listed beside
// each for a module that pulls that pin up instead.
//
// Which one a breakout ships as is a property of the module rather than of
// the chip -- some tie the pin to GND, others pull it up -- so it is worth
// confirming rather than assuming. The symptom of the wrong address is total
// silence: imuConfigure() cannot read WHO_AM_I, the console says "IMU not
// responding", and the car runs with orientation unknown. If that is what you
// see, try the other address before suspecting anything else.
constexpr uint8_t IMU_ADDR_MPU6050 = 0x68; // 0x69 with AD0 high
constexpr uint8_t IMU_ADDR_LSM6DSL = 0x6A; // 0x6B with SA0 high

// How often the sensor is read.
constexpr uint32_t IMU_READ_INTERVAL_MS = 50;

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
// it assumes the sensor's +Z points away from the ground when the car is
// upright (chip face up, per the axis diagram on the module). Set this to
// -1.0f if the board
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
// On a bench/console supply the sensor is reliable, but sharing a battery
// with the ESC and servos is a much harsher environment: inrush when the pack
// is plugged in, and stall current when a servo drives, both sag the rail. A
// sagging rail can reset the LSM6DSL back to its power-on default, which is
// both output data rates at zero -- power-down -- and a powered-down LSM6DSL
// still ACKs every I2C transaction, it just returns 0x00 from its data
// registers. Supply noise can equally leave the bus hung with a slave holding
// SDA low.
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
constexpr float IMU_ACCEL_VALID_MIN_G = 0.50f;
constexpr float IMU_ACCEL_VALID_MAX_G = 2.50f;
constexpr float IMU_ACCEL_FAULT_MIN_G = 0.25f;

// Consecutive unusable samples before the sensor is declared faulty. At the
// 50ms read rate this is 2 seconds -- longer than any jump, landing, or
// one-off dropped read, short enough to park the servo promptly.
constexpr uint8_t IMU_FAULT_SAMPLES = 40;

// How often to retry the bus/sensor while faulted.
constexpr uint32_t IMU_RECOVERY_INTERVAL_MS = 1000;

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

// Which raw channel values ride on the end of that monitor line. The line
// always carries the link counters, the throttle/steering outputs and the
// knife/trigger states; this selects the C<n>=<us> list that follows them.
//
//   ccNone   - no per-channel values. The line ends at TRIG=(...). Use this
//              when the channels are known to be right and the ~110 characters
//              they cost per line are better spent on console bandwidth.
//   ccMapped - only the channels this firmware actually uses: CH_THROTTLE,
//              CH_STEERING, CH_KNIFE, CH_TRIGGER_ARM and CH_TRIGGER_FIRE
//              (section 2), in channel order, each printed once. A channel a
//              disabled feature would have used is left out with it. This is
//              the mode for watching a switch: five values instead of sixteen.
//   ccAll    - every decoded channel, C1 through C16. The ground truth for
//              "which channel is my switch actually on" -- a switch on a
//              channel nothing is mapped to is only visible here.
//
// ccAll by default: a channel mapping mistake is the first thing to rule out,
// and it can only be ruled out by seeing the channels the firmware is NOT
// listening to. Cycle at runtime with the "chvals" console command.
constexpr eConsoleChannels CONSOLE_CHANNEL_VALUES = ccAll;

// Whether bytes the CRSF parser could not fit into a frame -- usually
// ExpressLRS log output on the same pad as the channel data -- are forwarded
// to the console. Off by default: that spam interleaved into the channel
// monitor makes the one diagnostic that matters unreadable. Toggle at runtime
// with the "log" command.
constexpr bool CONSOLE_LOG_RECEIVER_DEFAULT = false;

// Where the orientation sensor readout goes, and how often. What the readout
// contains is the next setting, CONSOLE_IMU_VALUES.
//
//   caOff    - no sensor data anywhere in the console output. The channel
//              monitor line is receiver/throttle/steering/knife/trigger only.
//   caInline - the readout is appended to the channel monitor line, so
//              orientation and channels are read off one timestamped row:
//
//                ... TRIG=DISARMED(...) ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE
//
//              This adds NO extra console traffic beyond the ~30 characters
//              on a line that was being printed anyway. It rides on that
//              line, though, so it prints NOTHING while the channel monitor
//              is off (CONSOLE_CHANNEL_MONITOR_DEFAULT, "channels") -- use
//              caLine to watch the sensor without the channels.
//   caLine   - the readout gets its own line at CONSOLE_ACCEL_INTERVAL_MS,
//              same fields, same format, no channel data:
//
//                ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE
//
//              Use this when the sensor itself is what is being looked at
//              and it needs sampling faster than the channel monitor prints,
//              or when the channel monitor is off altogether.
//
// At CONSOLE_ACCEL_INTERVAL_MS caLine prints four times a second against the
// channel monitor's twice, so with both running the lines that matter for
// diagnosing the receiver end up buried two-to-one in orientation data -- and
// at 115200 baud the two together are enough console traffic to start costing
// CRSF frames. caInline avoids that entirely and is the better choice when
// both are wanted at once, unless the extra sample rate is actually needed.
//
// This is the printing only. The sensor keeps running in every mode: the same
// readings feed the movement alarm in section 8, the flip recovery in section
// 9 and the attitude telemetry sent back to the transmitter, none of which is
// affected by this.
//
// Toggle at runtime with the "accel" console command, which cycles the same
// three modes.
constexpr eConsoleAccel CONSOLE_ACCEL_OUTPUT = caLine;
constexpr uint32_t CONSOLE_ACCEL_INTERVAL_MS = 250; // caLine only

// What the sensor readout consists of, wherever CONSOLE_ACCEL_OUTPUT puts it.
//
//   ivAngles    - the derived orientation, which is what the firmware acts on:
//
//                   ACC=X-66.4/Y-166.3/Z113.2 FLIP=TRUE
//
//                 X/Y are the filtered pitch and roll, Z is the angle from
//                 upright that flip detection acts on (section 9), FLIP is
//                 whether the car currently reads as overturned.
//   ivAccel     - the raw accelerometer, in g, on the sensor's own axes, and
//                 the largest total acceleration seen since the previous
//                 line:
//
//                   ACCEL_G=X0.02/Y-0.01/Z0.99 PEAK_G=1.03
//
//                 Upright and still this reads ~1.0 on one axis and ~0 on the
//                 other two, which is the quickest check of how the board is
//                 mounted (FLIP_UP_AXIS_SIGN) and whether IMU_TYPE matches the
//                 part fitted: the wrong driver gives numbers that move with
//                 the car but never sum to 1g. PEAK_G is what the impact
//                 trigger (section 7) sees: the X/Y/Z are the latest sample,
//                 which a hit is over long before, but the peak holds every
//                 sample in between, so this is how IMPACT_THRESHOLD_G is
//                 set -- hit the wall, read the number.
//   ivGyro      - the raw gyro, in degrees per second, on the sensor's own
//                 axes:
//
//                   GYRO_DPS=X0.3/Y-1.2/Z0.0
//
//                 Reads ~0 on every axis at rest; the drift left over is what
//                 the complementary filter in section 9 exists to cancel.
//   ivAccelGyro - both raw groups, no derived angles.
//   ivAll       - the angles followed by both raw groups.
//
// The raw groups print whenever the sensor answered on the bus, including
// while the firmware has declared it unhealthy -- that is the case where the
// raw numbers are wanted, since they show WHY the gravity check is failing.
// The angles, by contrast, print as "ACC=NOIMU" whenever the sensor is not
// returning usable gravity readings (see section 9): unusable is a different
// thing from level, and is not printed as an angle. "NOIMU" on a raw group
// means the bus read itself failed.
//
// ivAngles by default. The raw groups are each ~28 characters more per line,
// which on the channel monitor line at 115200 baud is not free (see the note
// on console traffic above). Cycle at runtime with the "imu" console command.
constexpr eConsoleImuValues CONSOLE_IMU_VALUES = ivAccelGyro;

// --- Raw wire capture ---------------------------------------------------
//
// How many bytes the "raw" console command captures. One SBUS frame is 25
// bytes and one CRSF channels frame is 26, so 75 is three frames of either --
// enough to see the repeating structure and where the gaps fall, which is
// what identifies the format. Each byte costs about 7 characters of output.
constexpr unsigned int CONSOLE_RAW_CAPTURE_BYTES = 75;

// Whether a capture is armed automatically at boot, so the first bytes the
// board ever sees are the ones recorded. Use this when the receiver only
// sends during a window that is hard to catch by typing a command, or when
// the console input is not wired. Off normally: it prints a 75 byte dump once
// per power-up whether or not anyone wanted one.
constexpr bool CONSOLE_RAW_CAPTURE_AT_BOOT = false;



// =====================================================================
// 12. CRSF LINK INTERNALS
//
// Timing of the receiver parser itself. These rarely need touching, but the
// failsafe cutoff in particular interacts with the packet rate set on the
// transmitter -- see RECEIVER_BAUD in section 1.
// =====================================================================

// --- SBUS glitch filter -------------------------------------------------
//
// SBUS HAS NO CRC. A CRSF frame carries a checksum and a corrupt one is
// thrown away before anything sees it; an SBUS frame is accepted on its
// header byte and its end byte alone, 25 bytes apart. Those two markers are
// the only integrity check the format has, and random bytes satisfy them
// often enough that a corrupt frame occasionally decodes as 16 perfectly
// plausible channel values. The symptom is the car twitching the steering,
// or blipping the throttle, for a single frame with nothing wrong upstream.
//
// This rejects a frame whose channels moved further in one frame interval
// than a hand could move them, which is what separates corruption from
// input. Two numbers decide it, and both matter:
//
//   JUMP_US      how far one channel must move to be suspicious
//   CHANNELS     how many must do it at once for the frame to be refused
//
// The count is what makes this safe. A person moves one stick, occasionally
// two; a corrupt frame scrambles the whole packed bitfield and typically
// throws most of the sixteen at once. Requiring several channels to jump
// together means an ordinary fast input -- even a violent one -- is never
// mistaken for corruption.
//
// SIZING JUMP_US. Frames arrive every 7ms (or 14ms in analogue mode). A full
// 1000us throw slammed in 100ms is about 70us per frame; the quickest flick a
// person can manage is perhaps twice that. 300us is comfortably above any of
// that and still far below the ~1000us excursions corruption produces, so
// there is a wide gap on both sides. Lower it if glitches are getting
// through; raise it if GLITCH climbs while the car is being driven hard,
// which would mean real inputs are being refused.
//
// MAX_REJECTS is the escape hatch, and it is the reason this cannot wedge
// the car. A reference that has gone stale -- the stick genuinely somewhere
// else after a dropout -- would otherwise make every subsequent frame look
// like a jump, and the filter would reject for ever. After this many refusals
// in a row the next frame is accepted whatever it says, so the worst this can
// cost is that many frames: about 20ms at the default, against the 300ms of
// CRSF_FAILSAFE_STAGE1_MS. Rejected frames do NOT refresh the link timer, so
// a stream of pure garbage still fails safe on schedule.
//
// Ignored entirely on CRSF and ExpressLRS, which have a CRC and do not need
// this. 0 in JUMP_US disables it.
//
// The console's GLITCH= counter reports how many frames have been refused.
// On a healthy link it should sit at or near zero.
// Structural checks on the frame itself, which cost nothing and do not
// depend on how far anything moved. The jump filter below needs several
// channels to misbehave at once, so a corruption that disturbs only one
// channel walks straight past it; these two catch that case instead.
//
//   END BYTE   SBUS ends every frame with 0x00. Futaba receivers also use
//              0x04, 0x14, 0x24 and 0x34 there to flag 18-channel and
//              high-speed modes, and those five are the whole documented
//              set. The parser used to accept any byte whose low nibble was
//              4 -- sixteen values rather than four -- which let three times
//              as much noise satisfy the frame markers.
//
//   FLAGS      Bits 0-3 of the flags byte are ch17, ch18, frame-lost and
//              failsafe. Bits 4-7 are reserved and a conforming receiver
//              always sends them as zero, so a frame with any of them set
//              did not come out of a receiver intact. One check, and it
//              rejects fifteen corrupt frames in sixteen on its own.
//
// Together these take a random 25-byte window from passing the frame markers
// at roughly 1 in 3800 to roughly 1 in 200000.
//
// true is right for every receiver this firmware supports. Set it false only
// if a receiver turns out to use the reserved bits for something -- the
// symptom would be GLITCH climbing steadily on a link that is otherwise
// perfect, with the car unable to arm.
constexpr bool SBUS_STRICT_FRAME_CHECKS = true;

constexpr int SBUS_GLITCH_JUMP_US = 300;
constexpr unsigned int SBUS_GLITCH_CHANNELS = 4;
constexpr unsigned int SBUS_GLITCH_MAX_REJECTS = 3;

// How long each candidate protocol is listened to before trying the other,
// and how many frames it must produce to be believed.
//
// The dwell has to cover several frames of the slower protocol: SBUS sends
// one every 7ms, or 14ms in analogue mode, so 150ms is ten frames at worst.
// Worst case to lock is one dwell per candidate -- about 300ms from power-up,
// or from whenever the transmitter is switched on.
//
// Three frames rather than one, because one frame is the number that noise
// can occasionally supply. Three consecutive valid frames at the right rate
// is a link.
constexpr uint32_t RECEIVER_AUTODETECT_DWELL_MS = 150;
constexpr uint32_t RECEIVER_AUTODETECT_FRAMES = 3;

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


// =====================================================================
// 13. HARDWARE SELECTOR PADS
//
// Two solder jumpers on the board, read once at boot, for the settings that
// are a property of HOW THIS BOARD IS WIRED rather than of how the car is
// driven. They exist so one binary can serve a board built for an SBUS
// receiver and a board built for ExpressLRS, without a rebuild and without a
// console command that could be typed by accident.
//
// Pads are PIN_CFG_PAD0/PIN_CFG_PAD1 in target.h (PB15 and PB14 on the
// Bluepill). Each is a two-pad footprint: one half on the pin, one half on
// GND, bridged with solder. The pin also wants a 10k pull-up to 3V3 and 100nF
// to GND -- the internal pull-up alone is 30-50k, too high an impedance to
// leave floating near a 2.5W video transmitter.
//
//   OPEN (no solder)  use the compile-time setting from section 1
//   BRIDGED (to GND)  use the alternative named below
//
// An open pad always means "whatever this firmware was built with", so a
// board with no jumpers fitted behaves exactly as it would without this
// feature. A pad can only move a setting away from config.h, never to some
// third thing neither file asked for.
//
// Deliberately NOT on a pad: AUX_SERVO_FUNCTION (section 5). Knife versus
// flip arm means physically changing what is bolted to the servo horn, so
// there is nothing to gain from selecting it in the field -- and a misread
// pad would sweep whichever actuator is not fitted. It is also the one
// selector that costs flash to make runtime, because constexpr currently
// folds the unselected state machine out of the build entirely.
// =====================================================================

// Master switch. False ignores the pads entirely and runs on section 1, on a
// board that has them fitted. Boards whose target.h defines no pads ignore
// them regardless -- see CFG_PADS_PRESENT in target.h.
constexpr bool CFG_PADS_ENABLED = true;

// How many pads there are. Raising this needs a matching PIN_CFG_PADn in
// target.h and an entry in CFG_PAD_PINS in hwconfig.cpp.
constexpr unsigned int CFG_PAD_COUNT = 2;

// --- Pad 0 (PIN_CFG_PAD0, PB15): receiver protocol --------------------
//
// Which receiver is physically plugged into USART_INPUT. Open runs
// RECEIVER_PROTOCOL from section 1; bridged runs the protocol below.
//
// rpSbus is the useful thing to strap to, because it is the one that also
// changes the wire format: CrsfSerial reopens the port at 100000 baud 8E2
// instead of RECEIVER_BAUD 8N1, and turns telemetry off, since SBUS has no
// back-channel. Both of those follow automatically from the protocol -- there
// is nothing else to set.
constexpr unsigned int CFG_PAD_PROTOCOL = 0;
constexpr eReceiverProtocol CFG_PAD_PROTOCOL_BRIDGED = rpCrsf;

// --- Pad 1 (PIN_CFG_PAD1, PB14): receiver telemetry -------------------
//
// Whether the receiver has both pads wired. A half duplex receiver carries
// both directions on one pad, and writing telemetry onto it lands on top of
// the channel data it is trying to send us -- which is a fact about the
// receiver that is soldered to this board, not a preference, and is exactly
// what a strap should carry. Open runs RECEIVER_TELEMETRY from section 1;
// bridged forces telemetry off.
//
// Only meaningful when the link is CRSF or ELRS. SBUS has no back-channel in
// the first place, so with pad 0 bridged this one changes nothing.
constexpr unsigned int CFG_PAD_TELEMETRY = 1;
constexpr bool CFG_PAD_TELEMETRY_BRIDGED = false;

// --- Reading ----------------------------------------------------------
//
// Time for the 10k/100nF on each pad to charge after the pull-up is enabled,
// before the first sample is taken. The RC is 1ms; this is five of them.
constexpr uint32_t CFG_PAD_SETTLE_MS = 5;

// Samples per pad, 1ms apart, and how many must read LOW to call the pad
// bridged. A simple majority, so one sample corrupted by RF pickup cannot
// decide how the receiver is parsed for the rest of the drive.
constexpr unsigned int CFG_PAD_SAMPLES = 5;
constexpr unsigned int CFG_PAD_AGREE = 4;
