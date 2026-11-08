# RC car firmware — user manual

STM32F103 ("Blue Pill") receiver-to-PWM controller for an ExpressLRS/CRSF RC
car, with throttle shaping, steering limits, a cutting blade or self-righting
arm, an armed trigger output, and an unattended alarm that ships switched
off.

Every value quoted in this manual is the one currently set in
`include/config.h`. If you change a setting, the manual's numbers change with
it — the settings are the authority, not this document.

**Not the reader for this?** If you just need to know what plugs into what
and how to drive the car, read `MANUAL-plain.md` instead — same car, no code,
no setting names. Russian: `MANUAL-plain-ru.md`.

---

## Contents

1. [Safety](#1-safety)
2. [What the firmware does](#2-what-the-firmware-does)
3. [Wiring](#3-wiring)
4. [Transmitter and receiver setup](#4-transmitter-and-receiver-setup)
5. [Channel map](#5-channel-map)
6. [First power-up](#6-first-power-up)
7. [Setting up the steering](#7-setting-up-the-steering)
8. [Calibrating the ESC](#8-calibrating-the-esc)
9. [Knife or self-righting arm](#9-knife-or-self-righting-arm)
10. [The armed trigger](#10-the-armed-trigger)
11. [The unattended alarm](#11-the-unattended-alarm)
12. [Telemetry on the transmitter](#12-telemetry-on-the-transmitter)
13. [The status LED](#13-the-status-led)
14. [The debug console](#14-the-debug-console)
15. [Building and flashing](#15-building-and-flashing)
16. [Troubleshooting](#16-troubleshooting)
17. [Where every setting lives](#17-where-every-setting-lives)

---

## 1. Safety

Read this section before connecting a battery.

**Wheels off the ground for every test in this manual.** Throttle, steering,
blade and alarm can all move without warning while you are setting up.

**The steering limits protect the servo, not the car.** If the steering rack
reaches its mechanical stop before the servo reaches the end of its travel, the
servo stalls at full torque against the rack and cooks its motor within
seconds. Set the limits with the wheels off the ground, as described in
[section 7](#7-setting-up-the-steering), before driving.

**The blade is a cutting tool.** With `AUX_SERVO_FUNCTION` set to `asfKnife`
the aux servo swings a blade through its full travel whenever the latch channel
is held on. Keep hands clear, and keep the latch switch off while working on
the car.

**The trigger output must never fire unintentionally.** `PB5` is driven LOW the
instant the firmware starts, and only goes HIGH after two separate switches
have both been held on over a valid radio link, no sooner than **5 minutes**
after power-up, and never at all in a session in which either switch was found
on at power-up or at the moment that five minutes ran out. It is nevertheless an undriven floating input for the brief moment
between physical power-on and the firmware running, which no firmware can
control. **If the mechanism on that pin can react to a floating input, fit an
external pull-down resistor on PB5.** The firmware interlock is not a
substitute for that.

**The alarm can fire while nobody is with the car — if you switch it on.** It
is **off by default** (`ALARM_ENABLED`, section 8), and while it is off the
trigger output answers to the arm and fire switches and to nothing else.
Switched on, losing the radio link for long enough — or having the car moved —
drives the trigger output, once the car has been driven for long enough to
qualify. Switching the transmitter back on is what stops it.

---

## 2. What the firmware does

The board sits between an ExpressLRS receiver and the car's ESC and servos. It:

- decodes CRSF channel data from the receiver and drives three PWM outputs;
- shapes the throttle — separate acceleration and braking ramps, a neutral
  dwell so the ESC will engage reverse, and an optional brake ceiling;
- limits and trims the steering, so full stick cannot drive the rack into its
  stop;
- drives one aux servo as **either** a cutting blade **or** a self-righting
  arm — never both, because they share the same output pin;
- drives an armed trigger output guarded by two switches, a safe-start
  interlock, a five-minute lockout from power-up, and a permanent lockout if
  either switch is found on at power-up or when that five minutes expires;
- watches an orientation sensor — an LSM6DSL or an MPU6050, selected by
  `IMU_TYPE` in `include/config.h` — and reports tilt and battery voltage back
  to the transmitter as telemetry;
- can run an unattended alarm that fires if the car is left alone or moved —
  **off by default**, and off is the state in which the trigger output obeys
  the arm and fire switches alone.

---

## 3. Wiring

Pin assignments for the `F103_serial` build (Blue Pill). They come from
`include/target.h` and follow the board, not the configuration.

| Function | Pin | Notes |
|---|---|---|
| Receiver RX | **PA3** | USART2 — receiver's TX pad |
| Receiver TX | **PA2** | USART2 — receiver's RX pad (telemetry) |
| Throttle / ESC | **PB3** | 50 Hz servo PWM |
| Aux servo | **PA8** | blade **or** self-righting arm |
| Steering servo | **PA15** | 50 Hz servo PWM |
| Armed trigger output | **PB5** | digital, LOW at rest |
| Status LED | **PC13** | on-board LED, active low |
| Battery sense | **PA0** (A0) | via divider, R1 = 820, R2 = 120 |
| Orientation sensor SDA | **PB7** | I²C address `0x6A` (LSM6DSL) or `0x68` (MPU6050) |
| Orientation sensor SCL | **PB6** | |
| Debug console TX | **PA9** | USART1, 115200 8N1 |
| Debug console RX | **PA10** | |
| USB | micro-B | also accepts console commands |

The battery divider feeds `PA0` from the pack: R1 is the top leg (pack to pin),
R2 the bottom (pin to ground). R1 + R2 must be under 3178 in the same units.

---

## 4. Transmitter and receiver setup

Set these on the **receiver**, through the ExpressLRS Lua script on the handset
or the receiver's WiFi page. None of them are optional and none can be worked
around from the car's side.

| Setting | Value | Why |
|---|---|---|
| Protocol | **CRSF** | *not* "Inverted CRSF" — see below |
| RCVR UART Baud | **420000** | must match `RECEIVER_BAUD` |
| Half duplex | **OFF** | both pads wired |

**Inverted CRSF cannot work.** The STM32F103 has no UART signal inversion
hardware at all, so an inverted signal cannot be read without an external
inverter. It looks exactly like a receiver that is not plugged in: the LED
blinks, no channels arrive, and nothing appears on the console.

If your receiver has only one signal pad, wire it to the car's RX and set
`RECEIVER_TELEMETRY` to `false`. Receiving works fine on a single wire; only
transmitting has to stop.

**On 915 MHz**, use a packet rate of **50 Hz or 100 Hz**. The link is declared
down after 300 ms without channel data, so 25 Hz leaves only seven frames of
margin before the car cuts out on an ordinary marginal patch.

**Telemetry ratio** of 1:8 or 1:16 is worth setting if you want the battery
voltage and tilt readouts. At *Std* on 900 MHz the link carries roughly one
frame per second and most of what the car sends is dropped.

---

## 5. Channel map

| Function | Channel | Type |
|---|---|---|
| Throttle | **CH2** | proportional |
| Steering | **CH4** | proportional |
| Trigger — arm | **CH5** | switch |
| Trigger — fire | **CH6** | switch |
| Knife latch | **CH7** | switch |

Switch channels on this radio do **not** swing the full 988–2011 µs a switch
normally would. They read **1498 µs idle and 2009 µs active** — the bottom half
of the travel is simply unused, which is what an EdgeTX mixer set to 0…100 %
rather than −100…+100 % produces. The firmware's thresholds are set around that
(on above 1850, off below 1650), and a conventional switch still works through
them unchanged.

Channels 13–16 are ExpressLRS padding. They read a steady 1500 and never move —
do not map anything to them. Channels 1, 3, 8, 9, 10, 11 and 12 are spare.

To change any of this, edit the block in `config.h` section 2. A leading minus
reverses a proportional channel, e.g. `CH_STEERING = -CH4`.

---

## 6. First power-up

1. **Wheels off the ground.** Prop the car up.
2. Connect the debug console (see [section 14](#14-the-debug-console)) — it is
   the only place several faults are visible.
3. Power the car. The LED blinks at 2 Hz until the link comes up, then goes
   solid.
4. Check the boot banner on the console:
   ```
   BOOT proto=CRSF baud=420000 telem=on thr_ch=2 str_ch=4 aux=knife
   ```
5. Switch the transmitter on. Confirm `UP` on the monitor line and that
   `C2` and `C4` move when you work the sticks.
6. Confirm the knife reads `KNIFE=SAFE`, then move the latch switch off and
   back — it should go to `ARMED`. `SAFE` means the safe-start interlock has
   not yet seen the latch in its idle position, and the blade cannot fire.
7. Confirm `TRIG=BOOTWAIT`. For the first **5 minutes** after power-up the
   trigger output is held low whatever the switches do, and `BOOTWAIT` is
   reported in place of the arm state. After 5 minutes it becomes
   `SAFESTART`; move the arm switch off and it should go to `DISARMED`.
8. If it reads `TRIG=LOCKOUT` instead, the arm switch **or** the fire switch
   was on in the first frame the car received — either one is enough. The
   output is dead for the rest of this session by design. Put both switches
   down and power cycle the car.
9. Leave both switches down for the whole `ARM_TIMER` wait, not just at
   power-up. They are checked a second time the moment it expires, and a
   switch found up then locks the output out exactly as one at boot does.

Do not put the car on the ground until section 7 is done.

---

## 7. Setting up the steering

Three settings, all in `config.h` section 3, all in microseconds — the same
units the console prints as `STR_OUT`, so what you set is what you should see.

| Setting | Now | Meaning |
|---|---|---|
| `STEERING_CENTRE_US` | **1465** | trim — output with the stick centred |
| `STEERING_LIMIT_LEFT_US` | **1270** | far end of travel below centre |
| `STEERING_LIMIT_RIGHT_US` | **1550** | far end of travel above centre |

These are the two **ends** of the travel, not one limit written twice. The left
value must be below the centre and the right value above it; the build fails
with a message naming the setting if they are the wrong way round.

Equal lock each way means values equally far from the centre in **opposite**
directions.

**Procedure — wheels off the ground:**

1. Centre the steering stick. Adjust `STEERING_CENTRE_US` until the wheels
   point dead ahead. Rebuild and reflash for each change.
2. Set both limits close to the centre to start with, e.g. centre ± 50.
3. Hold full lock each way and watch `STR_OUT` on the console reach each limit.
4. Widen the limits in steps — ± 100, ± 150, ± 250 — checking after each step.
5. **Stop at the last pair before the rack binds, or the servo buzzes or gets
   warm sitting at either stop.** That is the servo stalling; it will not
   survive it for long.

The two sides do not have to be symmetric. Most steering racks reach further
one way than the other, which is why there are two numbers.

If the car steers the opposite way to the stick, flip `STEERING_DIRECTION`
between `sdNormal` and `sdInverted` (currently `sdInverted`) rather than
reversing the channel on the transmitter. If left and right come out mirrored,
swap the two limit values.

The limits **scale** rather than clip, so the stick stays proportional over its
whole throw instead of going dead partway.

---

## 8. Calibrating the ESC

Set `THROTTLE_MODE` to `tmCalibration` in `config.h` section 4, rebuild, and
flash. That is a straight passthrough: the stick reaches the ESC unaltered,
full range, instantly, with no ramp, brake limit or reverse dwell.

This matters because ESC calibration samples the signal while each endpoint is
held. A ramp that is still travelling when the ESC looks teaches it a mid-ramp
value as "full throttle", and a brake limit skews the reverse endpoint the same
way. The result is a calibration that is wrong in a way that looks like an ESC
fault — most visibly, reverse that the ESC acknowledges but will not drive.

Follow the ESC's own calibration procedure, then set `THROTTLE_MODE` back to
`tmRunning`. Nothing else needs changing; the shaping values stay as tuned and
are simply bypassed while calibrating.

### Throttle shaping, as currently set

| Setting | Now | Meaning |
|---|---|---|
| `THROTTLE_RAMP_MS` | **3000** | time for a full neutral-to-maximum application |
| `THROTTLE_BRAKE_RAMP_MS` | **2000** | same, coming back down |
| `THROTTLE_RAMP_START_PCT` | **7.5** | first 7.5 % of travel is instant |
| `THROTTLE_BRAKE_RAMP_START_PCT` | **100** | brake/reverse from rest is instant |
| `THROTTLE_BRAKE_LIMIT_PCT` | **100** | no brake ceiling |
| `THROTTLE_REVERSE_DWELL_MS` | **200** | neutral hold on a direction change |

Smaller stick movements take proportionally less time, so the *rate* is
constant rather than the duration.

**Two of these must stay as they are on this car.**

`THROTTLE_BRAKE_LIMIT_PCT` must be **100**. Brake and reverse are the same
signal direction on a car ESC, and this ESC decides between them by depth:
shallow reads as brake, deep as reverse. Anything under 100 keeps the signal in
the brake band, so the ESC acknowledges the input but never engages reverse —
the car simply refuses to back up. Measured on this ESC: 1000 µs reverses,
1125 µs (75 %) does not. If you want softer braking, use the ESC's own
brake-force setting.

`THROTTLE_BRAKE_RAMP_START_PCT` is **100** so that reverse from a standstill is
immediate. A slow ramp reads to the ESC as progressive braking: it creeps down
through the shallow brake band for over a second, the ESC commits to brake, and
reverse never engages however deep the signal eventually goes. This does not
disable the braking ramp — lifting off from forward still brakes normally.

`THROTTLE_REVERSE_DWELL_MS` pins the output at exactly neutral for 200 ms on a
direction change, because most car ESCs will not engage reverse until they have
seen a settled neutral. If your ESC has a "reverse type" setting, switching it
from double-tap to direct/instant reverse fixes this at source and the dwell
can go back to 0.

---

## 9. Knife or self-righting arm

There is one spare servo output and two things that want it. Choose with
`AUX_SERVO_FUNCTION` in `config.h` section 5:

| Value | Effect |
|---|---|
| `asfKnife` | **current** — the blade. Flip detection still reports, but nothing rights the car |
| `asfFlip` | the self-righting arm. The knife is off and CH7 is not read |
| `asfNone` | neither; the output is left alone |

They cannot share the pin. Both are position-controlled sweeps that track where
they have moved the servo to and only write the pin when that changes; two
owners writing the same output desyncs both from the real position, and each
then sweeps from somewhere the servo is not.

This is a compile-time choice, not a switch on the transmitter — swapping it
means physically changing what is bolted to the servo horn. Whichever is not
selected costs nothing: it is removed from the build entirely.

After changing it, check the console. `aux=` in the boot banner names the
selected function, and `KNIFE=OFF` confirms the knife is not fitted.

### Using the knife (`asfKnife`)

Hold **CH7** on. The blade fires after `KNIFE_CONFIRM_MS` (**150 ms**) of
continuous "on", so a single glitched packet cannot trigger it, and sweeps
through its full 180° travel.

- It will not fire until the latch has been seen firmly **off** at least once
  since power-up or since the last link loss. Until then the console shows
  `KNIFE=SAFE`.
- The blade returns to rest when you release the latch, when the link drops, or
  after `KNIFE_MAX_CUT_MS` (**5 s**), whichever comes first.
- The 5-second limit is servo protection, not a limit on the cut. A stroke that
  does not get through the wire leaves the servo stalled at full torque, which
  cooks it within seconds. The cut itself is over in a fraction of a second, so
  anything past that is a stall by definition. Cycle the latch off and on to
  fire again.

Console states: `SAFE` (interlocked) → `ARMED` (waiting) → `CUT` (blade out) →
`STALL` (stall guard pulled it home with the latch still on).

### Using the self-righting arm (`asfFlip`)

Fully automatic — there is no switch. When the car reads more than
`FLIP_ANGLE_THRESHOLD_DEG` (**75°**) from upright continuously for
`FLIP_TILT_TRIGGER_MS` (**5 s**), the arm swings, holds, and retries until the
car is upright again.

Tilt is measured against gravity, so it is absolute: powering on upside-down or
nose-down on a ramp does not confuse it.

---

## 10. The armed trigger

A digital output on **PB5** for an external mechanism that must never activate
unintentionally. Two switches, a safe-start interlock, and a sustained confirm
on both — and underneath all of that, two interlocks on the output itself that
neither the switches nor the alarm can be asked for past.

**To fire it:**

1. Wait out `ARM_TIMER` (**5 minutes**) from power-up. Until then the console
   shows `TRIG=BOOTWAIT` and PB5 stays low whatever the switches do.
2. Hold the **arm** switch (CH5) on for `TRIGGER_CONFIRM_MS` (**250 ms**).
   Console shows `TRIG=ARMED`.
3. With the arm switch still on, hold the **fire** switch (CH6) on for the same
   250 ms. Console shows `TRIG=FIRING` and PB5 goes HIGH.

**What stops it:** releasing either switch, any link loss, or any channel
reading outside 900–2100 µs drops PB5 immediately. There is deliberately no
debounce on the way down.

**Safe start.** After power-up and after every reconnection, the arm switch
must be observed **off** before arming is possible. Without this, a transmitter
that powers up with the arm switch already flipped could arm with no deliberate
action in between. Until it is satisfied the console shows `TRIG=SAFESTART`.

**The five-minute boot lockout.** `ARM_TIMER` (**5 minutes**) is a blanket
delay on the output, not on the arming logic. The switches still read, the
arm/disarm state machine still runs and the console still reports what it sees
— PB5 simply cannot go HIGH until it has elapsed, from either path, and nothing
at runtime can shorten or wait it out early. It covers the window nobody is
watching: the model being carried to where it is going, the transmitter being
switched on, the receiver binding, or a brownout mid-handling that silently
restarts the board. Set it to `0` to remove it.

**Either switch on at boot — permanent lockout.** If CH5 **or** CH6 is reading
on in the first valid frame received after power-up, the output is locked out
for the whole session and can never go HIGH — again from either path, the alarm
included. One switch is enough; they do not both have to be up. Only a power
cycle clears it. This is not configurable.

The reasoning is that a switch already up when the link comes up is not a
firing command. It is a transmitter that was put away with it up, a model
switched on underneath a live transmitter, or a board that has reset on its own
with nothing touched, and in all three the operator's hands are nowhere near
the switches.

**Why either switch and not only both:**

*Fire alone is the dangerous one.* `TRIGGER_CONFIRM_MS` starts counting on that
first frame and never restarts while the switch stays up, so the fire confirm
is already satisfied and stays satisfied for the whole session. Without this
lockout the next deliberate arm would put PB5 HIGH the moment arming confirmed,
with no separate pull of the trigger — the two-switch sequence collapsed into
one action, which is the thing this feature exists to prevent.

*Arm alone* is already refused by the safe-start interlock, which will not
permit arming until it has seen that switch off. That is recoverable rather
than a lockout — but a switch left up through a power cycle is not the same
mistake as one flicked mid-session, and it is not worth two different answers
to it.

A channel sitting in the dead band between the two thresholds reads as neither
on nor off and does not latch this.

The console shows `TRIG=LOCKOUT` and prints a line once, when it latches:

```
Trigger: arm or fire ON at boot - output locked out for this session,
power cycle to clear
```

"At boot" means the first frame that carries valid readings for both channels.
There is no link and no channel data at the instant the firmware starts, so the
first look it gets at the switches is the earliest the check can be made.

**And again when `ARM_TIMER` expires.** The switches are checked a second time,
for `ARM_TIMER_CHECK_MS` (**1 second**) from the moment the timer runs out —
which is the moment the output stops being unconditionally dead and becomes
something the switches can drive. Either switch reading on anywhere in that
second latches the same permanent lockout, with its own console line:

```
Trigger: arm or fire ON when ARM_TIMER expired - output locked out for this
session, power cycle to clear
```

This exists because the boot check cannot see it. That one samples the first
frame after power-up and is then finished, so a switch flicked up part way
through the wait — knocked in a pocket, caught while the model was being set
down, or set early by someone expecting to use it — passes it untouched and is
sitting there, already past its confirm time, at the instant the output goes
live. **Leave both switches down for the whole wait, not just at power-up.**

It latches on the first "on" seen anywhere in that second rather than one held
for all of it, so a single glitched packet landing in the on band can cost a
power cycle. That is deliberate: a spurious lockout costs a power cycle, and
the failure it guards against costs a firing nobody asked for. Set
`ARM_TIMER_CHECK_MS` to `0` to disable the second check and let `ARM_TIMER`
expire silently.

**Maximum on time.** `TRIGGER_MAX_HIGH_MS` (**30 s**) caps a single firing.
When it expires the output drops and re-arms, so a firing is one bounded event
rather than something that latches the feature off.

Console states: `OFF` (not built for this board) · `LOCKOUT` · `NOLINK` ·
`BOOTWAIT` · `SAFESTART` · `DISARMED` · `ARMED` · `FIRING`.

`LOCKOUT` is reported ahead of the link check, because it outlives any number
of dropouts and reconnections. `BOOTWAIT` is reported ahead of the arm state,
because it outranks it: the switches can be worked all the way through to
armed-and-firing inside those five minutes and the pin will not move.

See `trigger-flowchart.png` for the full decision logic — every gate between a
flipped switch and the pin, drawn to match `alarm-flowchart.png` so the shared
output stage reads as the one panel it is. The numbers on it are read from
`config.h` when it is generated, so it cannot drift from the firmware.

---

## 11. The unattended alarm

> **This whole section is off by default.** `ALARM_ENABLED` (section 8) is
> `false` as shipped, and everything below describes what happens only once it
> is set `true` and the firmware rebuilt. While it is `false` the trigger
> output answers to `CH_TRIGGER_ARM` and `CH_TRIGGER_FIRE` alone: the
> signal-loss countdown, the movement check, the link-qualify accounting and
> the steering warning sweep are all inert, and losing the link simply drops
> the output and holds it there.
>
> Being `constexpr`, switching it off also folds the alarm out of the build
> rather than leaving it running and ignored — about 900 bytes of flash.

A second, independent path to the same trigger output, for when the car is left
alone. It does not use, and cannot be stopped by, the arm and fire switches —
**switching the transmitter back on is how you silence it.**

It is not, however, exempt from the two interlocks in
[section 10](#10-the-armed-trigger). `ARM_TIMER` and the switch-on-at-boot
lockout gate the output itself, so they apply to the alarm exactly as they
apply to the switches. The alarm is meant to be undefeatable from the
transmitter, not undefeatable full stop.

See `alarm-flowchart.png` for the full decision logic.

### It cannot fire until the car has actually been driven

The alarm is dead until the receiver has been bound and delivering data for a
total of `ALARM_LINK_QUALIFY_MS` (**5 minutes**), counted since power-up. Until
then, losing the link does nothing at all.

This is what separates "the car was driven and has been left alone" from "the
car was switched on next to a transmitter that is off, or never bound". From
inside the firmware those are identical — both are simply no link — so without
it a model that fails to bind would sit there and alarm on its own.

It is a **total**, not one unbroken stretch: a dropout behind a fence does not
throw away credit already earned. Once reached it stays reached until the next
power cycle.

Nothing at all happens in the first `ALARM_BOOT_DELAY_MS` (**10 minutes**)
after power-up.

### Two ways it fires

Both run continuously, and whichever comes first wins.

| Path | Live from | Fires |
|---|---|---|
| Signal loss | the link dropping | **30 min** later |
| Movement | **60 s** after the link drops | immediately, on movement past **30°** |

The movement watch does **not** wait for the countdown. Once its settle delay
has elapsed it is live for the whole countdown — a car picked up 90 seconds
after the link drops alarms at 90 seconds, not at 30 minutes.

The settle delay exists because the car may still be rolling when the link
drops. A reference pose taken from a moving car would either fire on the car's
own motion or bake a moving pose into the baseline.

**One blind window:** movement during that first 60 seconds is not detected,
and the reference pose is captured *after* the delay — so wherever the car has
been moved to becomes the new baseline. A car lifted and set down inside that
window is only caught by the signal-loss countdown.

### The warning

For the last `ALARM_WARNING_MS` (**10 s**) before the signal-loss alarm fires,
**the steering sweeps left and right** — a visible last chance to switch the
transmitter back on. It sweeps between the configured steering limits and no
further, so it cannot drive the rack into its stop.

There is no warning before the movement path, which fires the moment the car is
picked up. Warning whoever is holding it would only tell them how long they
have.

### Timeline, with the transmitter switched off

| Time since link lost | What happens |
|---|---|
| 0 | throttle to neutral, steering centred |
| 0 – 60 s | movement watch settling, not yet armed |
| 60 s | reference pose captured where the car stopped |
| 60 s – 30:00 | **movement watch live** — fires on the spot |
| 29:50 | wheels start sweeping |
| 30:00 | trigger output HIGH |
| 30:30 | output drops, re-arms, countdown restarts |

Switching the transmitter on at any point stops everything and clears the
latch.

That table assumes the car is already past `ARM_TIMER`, which at the shipped
5 minutes it will be long before any of this is reachable — the alarm's own
10-minute boot delay outlasts it. Shortening the alarm's delays below
`ARM_TIMER` does not buy anything: the output stays low until `ARM_TIMER` has
elapsed regardless of what the alarm has decided.

---

## 12. Telemetry on the transmitter

Three sensors, sent back over the CRSF link when `RECEIVER_TELEMETRY` is on.

| Sensor | Content |
|---|---|
| Battery | pack voltage from the divider on PA0 |
| Attitude | angle from upright, in the pitch slot |
| Flight mode | a short status word |

Flight-mode words:

| Word | Meaning |
|---|---|
| `OK` | upright, sensor healthy |
| `OVER` | reads as overturned |
| `CUT` | blade is out (knife mode) |
| `FLIP` | righting sequence running (flip mode) |
| `STUCK` | recovery gave up (flip mode, only if attempts are capped) |
| `NOIMU` | orientation sensor not returning usable readings |

On ExpressLRS these are paced to one frame per 250 ms, because the uplink
carries telemetry in a handful of slots per second. Frames that will not fit
are dropped here, where it costs nothing, rather than piling up inside the
receiver.

---

## 13. The status LED

The on-board LED on PC13:

| Behaviour | Meaning |
|---|---|
| Solid on | radio link up |
| Blinking, 500 ms | link down — no channel data for 300 ms |

A blinking LED with the transmitter on means the receiver is not delivering
channels. Go to [troubleshooting](#16-troubleshooting).

---

## 14. The debug console

Connect a 3.3 V USB-to-serial adapter to **PA9 (car TX) → adapter RX** and
**PA10 (car RX) → adapter TX**, ground to ground, at **115200 8N1**. The USB
socket works too, and commands may be typed on either.

Do not power the board from a 5 V adapter's supply pin without checking your
board's regulator.

### The monitor line

Printed twice a second by default:

```
CRSF UP  B=124839 F=6021 CRCERR=0 CH=5988 SHORT=0 LQ=100 RSSI=-42
  THR_TGT=1500 THR_OUT=1500 STR_OUT=1465 KNIFE=ARMED(c7=1498)
  TRIG=DISARMED(arm c5 fire c6) C1=1500 C2=1500 ... C16=1500
```

| Field | Meaning |
|---|---|
| `B=` | bytes received from the receiver |
| `F=` | valid frames decoded |
| `CRCERR=` | frames that failed their checksum |
| `CH=` | channel frames specifically |
| `SHORT=` | truncated frames (on SBUS: bytes discarded hunting frame alignment) |
| `GLITCH=` | SBUS frames refused by the glitch filter. Always 0 on CRSF |
| `RFDOWN` | receiver says the RF link is down |
| `LQ=` / `RSSI=` | link quality and signal strength |
| `THR_TGT=` | what the stick is asking the throttle to do |
| `THR_OUT=` | what the ESC is actually being sent |
| `STR_OUT=` | what the steering servo is being sent |
| `KNIFE=` | knife state and its latch channel reading |
| `TRIG=` | trigger state and its two channels |
| `ACC=` | orientation, if enabled with `accel` |
| `C1…C16` | every decoded channel, in microseconds |

**`GLITCH=` and SBUS.** SBUS carries no checksum — a frame is accepted on its
header byte and its end byte alone, so a corrupt one can arrive looking like
valid channel data and twitch the steering for a single frame. The firmware
refuses a frame when several channels move further in one frame interval than
a hand could move them (`SBUS_GLITCH_JUMP_US` and `SBUS_GLITCH_CHANNELS`,
section 12). A few over a session is the filter working. A count that climbs
while you are driving hard means the threshold is too low and real input is
being thrown away — raise `SBUS_GLITCH_JUMP_US`.

`THR_TGT` versus `THR_OUT` is the whole of the throttle shaping. If the car
will not do what the stick asks, a runaway lands on one side of that pair or
the other: if the target is already extreme the channel is wrong; if the target
is neutral while the output is not, the ramp or the PWM is.

### Commands

| Command | Effect |
|---|---|
| `channels` | toggle the monitor line (on by default) |
| `accel` | cycle the accelerometer readout: off → on the monitor line → its own line |
| `log` | toggle forwarding of receiver log output, and report how much was dropped |
| `#` | enter the fake-CLI mode used by ExpressLRS configurators |
| `serialpassthrough 5 <baud>` | bridge the console straight to the receiver, to reflash it |

`log` is off by default because ExpressLRS log spam interleaved into the
monitor makes the one diagnostic that matters unreadable. It also cannot block:
only what fits in the buffer right now is forwarded and the rest is counted and
dropped.

---

## 15. Building and flashing

PlatformIO. Three build environments; **`F103_serial` is this car**.

```
pio run -e F103_serial          # build
pio run -e F103_serial -t upload  # flash over ST-Link
```

`CC3D` and `PURPLEPILL` are the upstream project's other boards. They compile,
but their pin maps are the originals and are **not** wired for this car —
check `include/target.h` against your harness before flashing either.

Upload is over ST-Link by default (`upload_protocol = stlink`). Wire SWDIO,
SWCLK, GND and 3.3 V.

Changing any setting means rebuilding and reflashing: everything in `config.h`
is `constexpr` and folded in at compile time, which is why a feature that is
switched off costs nothing at all at runtime.

---

## 16. Troubleshooting

| Symptom | Likely cause |
|---|---|
| LED blinks, no channels, `B=0` | Nothing on the wire. Receiver set to **Inverted CRSF** (impossible on this chip), swapped RX/TX, or no power to the receiver |
| `B=` rising, `F=0`, `CRCERR=` rising | Bytes arrive but never form a frame: wrong baud rate on the receiver |
| `F=` rising but `RFDOWN` shown | Wiring is fine; the RF link is down. Bind or antenna problem |
| Channels arrive, car does nothing | Mapping. Check `C1…C16` moves when you work the control, then fix `config.h` section 2 |
| A channel sits at 1500 and never moves | Not assigned in the transmitter. No change on the car will fix it |
| Wheels will not turn | Steering limits too close to the centre — [section 7](#7-setting-up-the-steering) |
| Steering backwards | Flip `STEERING_DIRECTION` |
| Left and right lock mirrored | Swap the two `STEERING_LIMIT_*_US` values |
| ESC beeps, will not reverse | `THROTTLE_BRAKE_LIMIT_PCT` below 100, or the ESC needs its reverse type set to direct |
| Knife never fires, shows `SAFE` | Safe-start interlock has never seen the latch firmly off. Move the switch fully off, then on |
| Knife shows `OFF` | `AUX_SERVO_FUNCTION` is not `asfKnife` |
| Trigger will not arm, shows `SAFESTART` | Same interlock, on the arm switch |
| Trigger shows `BOOTWAIT`, nothing fires | Within `ARM_TIMER` (5 min) of power-up. The output is held low by design — wait it out |
| Trigger shows `LOCKOUT`, nothing fires, ever | Either switch was on when the car booted, **or** was on when `ARM_TIMER` expired — the console line says which. Put both down and power cycle the car; nothing else clears it |
| Trigger worked yesterday, shows `LOCKOUT` today after a normal-looking start | A switch was up during the `ARM_TIMER` wait rather than at power-up. Both switches must stay down for the whole wait, not just at switch-on |
| Trigger armed and fired but PB5 never moved | `BOOTWAIT` or `LOCKOUT` — both gate the pin, not the arming, so the state machine reaches `ARMED` either way. Check the `TRIG=` state, not the switches |
| `NOIMU`, or `ACC=NOIMU` | The orientation sensor is not answering, or its readings are not plausible gravity. Check PB6/PB7, the 3.3 V supply, and that `IMU_TYPE` matches the part actually fitted — the boot banner prints it as `imu=` |
| Alarm never fires | `ALARM_ENABLED` is `false` — it is off by default. If it is on: the car has not been driven for 5 minutes since power-up, or is still inside the 10-minute boot delay |
| Alarm fires while you are driving | It cannot — the movement check only runs with the link down. Check for a dropout |
| Servo buzzes or gets hot at full lock | **Stop.** The rack is hitting its stop. Narrow the steering limits |

---

## 17. Where every setting lives

One file: **`include/config.h`**. It is organised into numbered sections.

| Section | Contents |
|---|---|
| 1 | Receiver protocol, baud, telemetry on/off |
| 2 | Channel assignment |
| 3 | Steering direction, trim, travel limits |
| 4 | Throttle mode, ramps, brake limit, reverse dwell |
| 5 | Output indices, **knife/flip selection**, failsafe, LED |
| 6 | Knife thresholds, blade positions, timings |
| 7 | Armed trigger switches, confirm time, max on time, **`ARM_TIMER`**, **`ARM_TIMER_CHECK_MS`** |
| 8 | Unattended alarm — **`ALARM_ENABLED`** (off by default), qualification, countdown, warning, movement |
| 9 | Orientation sensor and flip recovery |
| 10 | Battery telemetry — divider, smoothing, scale |
| 11 | Console — baud, monitor, accelerometer readout |
| 12 | CRSF link internals |

Deliberately **not** in `config.h`:

- `include/target.h` — which physical pin is which, per board. That is wiring,
  selected by the build environment, not something to tune.
- `platformio.ini` — board, upload protocol, UART buffer sizes.

Several settings are checked at build time. A steering limit on the wrong side
of the centre, a warning longer than the countdown it precedes, an output count
that does not match the board's pin list, or a battery divider that would
overflow the voltage calculation all fail the build with a message naming the
setting — they cannot be flashed.

The alarm's checks are conditional on `ALARM_ENABLED`, so section 8 can be left
exactly as it is while the alarm is off; they come back the moment it is
switched on. The one thing with no setting at all is the switch-on-at-boot
lockout in [section 10](#10-the-armed-trigger) — it is not tunable, and there
is no way to build the firmware without it.
