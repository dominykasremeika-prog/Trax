# The car — plain guide

For someone who has never seen this car before and does not read code.

It tells you **what plugs into what**, **what every switch on the remote
does**, and **how to drive it without breaking anything**.

There is a Russian copy of this guide in `MANUAL-plain-ru.md`.

> **This guide describes the car exactly as it is set up today.** The settings
> live inside the board and can only be changed with a computer, a cable and
> the right software. You cannot change them from the remote. If something in
> here does not match your car, someone has changed the settings — ask them,
> do not guess.

---

## Contents

1. [Read this first](#1-read-this-first)
2. [What the box actually does](#2-what-the-box-actually-does)
3. [What plugs into what](#3-what-plugs-into-what)
4. [Setting up the remote](#4-setting-up-the-remote)
5. [What each control does](#5-what-each-control-does)
6. [Driving it the first time](#6-driving-it-the-first-time)
7. [How it drives](#7-how-it-drives)
8. [The blade](#8-the-blade)
9. [The trigger output](#9-the-trigger-output)
10. [The alarm](#10-the-alarm)
11. [The little light on the board](#11-the-little-light-on-the-board)
12. [Readouts on the remote](#12-readouts-on-the-remote)
13. [When something is wrong](#13-when-something-is-wrong)
14. [Things not to do](#14-things-not-to-do)

---

## 1. Read this first

**Prop the car up so the wheels spin free, every time you switch it on for
testing.** The wheels, the steering and the blade can all move on their own
with no warning.

**The blade is a real cutting tool.** When the blade switch is held on, the
blade swings all the way through, fast. Keep hands, cable and clothing out of
its path. Keep that switch off while you are working on the car.

**The car can set its trigger output off while nobody is holding the remote.**
That is the alarm, and it is meant to. Read [section 10](#10-the-alarm) before
you leave the car switched on and walk away.

**Never let the steering push against its own stops.** If the wheels reach the
end of their travel and the steering servo is still pushing, the servo burns
itself out in seconds. You will hear it buzzing and it will get hot. If that
happens, switch off immediately — see [section 13](#13-when-something-is-wrong).

**Switch on in this order, every time:**

1. Remote on first.
2. Car on second.

**Switch off in the opposite order:** car off first, remote last. If you switch
the remote off while the car is still on, the car thinks it has been abandoned
and starts the alarm countdown.

---

## 2. What the box actually does

The car has a small circuit board between the radio receiver and everything
that moves. Nothing is wired straight through — every command goes through the
board first, and the board decides what actually happens.

That is why:

- the throttle does not respond instantly — it is smoothed on purpose;
- the steering will not go all the way to full lock — it is limited on purpose;
- the blade needs the switch held, not tapped;
- the trigger needs two switches, not one;
- the car can act on its own when you are not holding the remote.

None of that is a fault. All of it is deliberate.

---

## 3. What plugs into what

The board is a blue rectangle about the size of a stick of gum, with rows of
pins down both long edges. **Every pin has its name printed next to it on the
board itself** — `PA3`, `PB3`, and so on. Find the printed name, and that is
the hole the wire goes in.

### The main connections

| What | Which pin on the board | Notes |
|---|---|---|
| Radio receiver — its **TX** wire | `PA3` | this is how the car hears the remote |
| Radio receiver — its **RX** wire | `PA2` | this is how the car talks back |
| Speed controller (ESC) | `PB3` | the thing that drives the motor |
| Steering servo | `PA15` | |
| Blade servo (or self-righting arm) | `PA8` | one or the other — never both |
| Trigger output | `PB5` | see [section 9](#9-the-trigger-output) |
| Tilt sensor — `SDA` | `PB7` | small square chip, four wires |
| Tilt sensor — `SCL` | `PB6` | |
| Battery voltage sense | `PA0` | through two resistors, see below |
| Status light | `PC13` | already on the board, nothing to wire |

### How it goes together

```
   REMOTE  ))))                    (((( RECEIVER
  (in your hands)                  (small box in the car)
                                          |
                                    TX ---+--- RX
                                     |         |
                                  PA3|         |PA2
                              +------+---------+------+
                              |                       |
                              |                       |--- PB3 ---> ESC ---> motor
                              |                       |
                 PA0 ---------|      THE BOARD        |--- PA15 --> steering servo
            (battery sense)   |                       |
                              |                       |--- PA8 ---> blade servo
                              |                       |
                              |                       |--- PB5 ---> trigger output
                              +-----+-----------+-----+
                                    |PB6        |PB7
                                    |           |
                                   SCL         SDA
                                    +-tilt sensor-+
```

And the battery sense, which is the one part you must not shortcut:

```
   battery +  ---[ 8.2 kOhm ]---+---[ 1.2 kOhm ]---  ground
                                |
                                +--- PA0
```

### Two things that catch people out

**The receiver's TX goes to the car's RX, and the receiver's RX goes to the
car's TX.** They cross over. Wire them straight across and nothing works at
all — the light blinks forever and the car never responds.

**The battery sense needs two resistors, not a direct wire.** Connecting the
pack straight to `PA0` destroys the board instantly — the pin can take 3.3 V
and nothing more. Two resistors divide the pack voltage down: **8.2 kΩ**
between the battery positive and the pin, and **1.2 kΩ** between the pin and
ground, with `PA0` tapped off the join between them. If someone else built the
car, this is already done — leave it alone.

Everything shares a common ground. The receiver, the servos and the board must
all have their negative wires connected together, or nothing works reliably.

---

## 4. Setting up the remote

These are set on the **receiver** (through the menu on your handset), not on
the car. The car cannot work around any of them.

| Setting | Must be |
|---|---|
| Protocol | **CRSF** — *not* "Inverted CRSF" |
| Baud rate | **420000** |
| Half duplex | **OFF** |
| Packet rate (on 915 MHz) | **50 Hz or 100 Hz** — not 25 Hz |

**"Inverted CRSF" can never work on this car.** The chip physically cannot read
it. It looks exactly like a receiver that is not plugged in, so if you are
chasing a dead car, check this first.

If you want the battery and tilt readouts on your handset, set the telemetry
ratio to **1:8** or **1:16**.

---

## 5. What each control does

| Control | Channel | What it does |
|---|---|---|
| Throttle stick | **2** | forwards, brake, reverse |
| Steering stick | **4** | left and right |
| **Arm** switch | **5** | unlocks the trigger — on its own it does nothing |
| **Fire** switch | **6** | fires the trigger, but only while Arm is on |
| **Blade** switch | **7** | hold on to swing the blade |

Channels 13 to 16 do nothing at all — they are padding and never move. Channels
1, 3, and 8 to 12 are free and unused.

---

## 6. Driving it the first time

Do all of this with the **wheels off the ground**.

1. **Prop the car up.** Wheels must spin free.
2. **Switch the remote on.**
3. **Switch the car on.**
4. **Watch the light on the board.** It blinks for a moment, then goes solid.
   Solid means the car is hearing the remote. If it keeps blinking, stop and go
   to [section 13](#13-when-something-is-wrong).
5. **Flick the Arm switch off, then leave it off.** The car refuses to arm
   anything until it has seen that switch sitting in the off position. This is
   deliberate — it stops the car firing the instant you switch on with a switch
   already flipped.
6. **Flick the Blade switch off, then leave it off.** Same reason.
7. **Test the steering.** Turn the wheel slowly, both ways. The wheels should
   move smoothly and stop before anything strains.
   **Listen.** A buzz or a grinding sound at full lock means stop now.
8. **Test the throttle gently.** The wheels should spool up smoothly over a
   couple of seconds, not jump.
9. Only when all of that is right, put it on the ground.

---

## 7. How it drives

**The throttle is deliberately smoothed.** Slamming the stick fully forward
takes about **3 seconds** to reach full power, and about **2 seconds** to come
back down. This is not lag or a flat battery — it is set that way on purpose so
the car does not flip itself over or shred its tyres.

The first small movement of the stick is instant. It is only the big movements
that are smoothed.

**Reverse takes a moment.** When you go from forwards to backwards, the car
holds still for a fraction of a second before reversing. Most speed controllers
refuse to reverse unless they see the throttle sit at neutral first, so the car
does that for you. Hold the stick back and wait — it will go.

**The steering does not use its full range.** It is limited so the wheels stop
before the steering mechanism hits its own end stop. A car that steers less
than you expect is a car with a servo that will still be working next month.

---

## 8. The blade

Only if a blade is fitted to the spare servo. This car currently has the
**blade** fitted rather than the self-righting arm — it is one or the other,
because they share the same socket.

**To use it:** hold the **Blade** switch on. Let go and the blade returns.

- It waits a fraction of a second before firing, so a momentary radio glitch
  cannot set it off.
- It comes back on its own after **5 seconds**, even if you keep holding the
  switch. That is not a timer on the cut — the cut itself takes a fraction of a
  second. It is there because a blade stuck against something it cannot cut
  will burn the servo out. If it comes home on its own, let go of the switch
  and try again.
- It will not fire at all until you have flicked the switch fully off once
  since switching on. If the blade does nothing, that is almost always why.
- It returns immediately if the radio link drops.

### If the self-righting arm is fitted instead

There is no switch for it. If the car ends up on its roof and stays there for
**5 seconds**, the arm swings out by itself and keeps trying until the car is
back on its wheels. Nothing for you to do.

---

## 9. The trigger output

This is a signal wire for some external mechanism. It is guarded, because it
must never go off by accident.

**To fire it deliberately:**

1. Hold the **Arm** switch on for about a quarter of a second.
2. Keeping Arm on, hold the **Fire** switch on for about a quarter of a second.

**To stop it:** let go of either switch. It stops instantly.

It also stops instantly if the radio link drops, and it switches itself off
after **30 seconds** even if you hold both switches. After that it is ready to
go again — one firing does not disable it.

**It will not arm until it has seen the Arm switch sitting off** since the car
was switched on, and again after every radio dropout. If nothing happens when
you arm, flick the Arm switch fully off and back on.

> **The alarm uses this same output**, and the Arm and Fire switches have no
> power over the alarm at all. You cannot switch the alarm off with them.

---

## 10. The alarm

The car can decide it has been abandoned and set the trigger output off on its
own.

**There is one way to stop it: switch the remote back on.** That is it. No
switch combination will do it.

**There is a full picture of this in `alarm-flowchart-plain.png`** — the same
logic drawn out, in plain words.

### It cannot go off while you are driving

Three things must all be true before the alarm can do anything:

1. The car has been switched on for more than **10 minutes**.
2. The car has actually been driven — the remote has been connected for
   **5 minutes in total** since switching on. It does not have to be 5 minutes
   in one go; short dropouts do not lose you the credit.
3. The remote is now off or out of range.

Until the car has earned that 5 minutes, losing the remote does nothing at all.
This is what stops a car that simply failed to connect from sitting there and
alarming at nobody.

### Two ways it goes off

Once the remote goes off, **two things watch at the same time**, and whichever
happens first sets the alarm off:

| | When | What sets it off |
|---|---|---|
| **The countdown** | starts the moment the remote goes off | **30 minutes** pass |
| **The movement watch** | wakes up **60 seconds** after the remote goes off | the car gets tilted or turned by more than **30°** |

The movement watch does **not** wait for the countdown to finish. If someone
picks the car up 90 seconds after you walk away, it goes off at 90 seconds —
not at 30 minutes.

### The warning

**For the last 10 seconds before the countdown runs out, the front wheels
waggle left and right.** That is the car telling you it is about to go off, and
it is your last chance to switch the remote on.

There is no warning before the movement watch. It goes off the instant the car
is moved.

### One gap you should know about

**Movement in the first 60 seconds after the remote goes off is not noticed.**
The car spends that minute settling — it may still be rolling — and only then
does it memorise the position it is sitting in. If someone picks the car up and
puts it down within that first minute, that new position becomes the one it
remembers, and only the 30-minute countdown will catch them.

### What it looks like, minute by minute

| Time since the remote went off | What is happening |
|---|---|
| 0 | throttle stops, steering centres |
| 0 – 60 seconds | movement watch still settling — nothing is noticed |
| 60 seconds | the car memorises how it is sitting |
| 1 min – 30 min | **movement watch awake** — move it and it goes off at once |
| 29 min 50 s | wheels start waggling — last chance |
| 30 min | trigger output goes on |
| 30 min 30 s | output goes off, and the whole countdown starts again |

Switching the remote on at any point in that table stops everything.

---

## 11. The little light on the board

| The light | What it means |
|---|---|
| **Solid on** | the car is hearing the remote — all good |
| **Blinking steadily** | the car is hearing nothing from the remote |

A blinking light while the remote is switched on and next to the car means the
receiver is not passing anything through. Go to
[section 13](#13-when-something-is-wrong).

---

## 12. Readouts on the remote

If telemetry is switched on, the handset shows three things from the car:

| Readout | What it is |
|---|---|
| Battery | the pack voltage in the car |
| Attitude / pitch | how far the car is leaning from upright |
| A short status word | see below |

| Word | Meaning |
|---|---|
| `OK` | upright, everything healthy |
| `OVER` | the car reads as turned over |
| `CUT` | the blade is out right now |
| `FLIP` | the self-righting arm is working |
| `STUCK` | the self-righting arm gave up |
| `NOMPU` | the tilt sensor is not answering — see below |

---

## 13. When something is wrong

| What you see | What it usually is |
|---|---|
| Light blinks, car does nothing at all | The receiver is set to **Inverted CRSF** (which can never work), or its TX and RX wires are not crossed over, or it has no power |
| Light blinks but the receiver's own light is on | Wiring between receiver and board is fine, but the remote and receiver are not paired, or an antenna problem |
| Car responds to some controls but not others | The switches are not assigned to the right channels on your handset — check [section 5](#5-what-each-control-does) |
| One control does nothing at all, ever | That channel is not set up on your handset at all. Nothing on the car can fix that |
| Throttle feels slow or laggy | Normal — see [section 7](#7-how-it-drives) |
| Speed controller beeps but will not reverse | Hold the stick back and wait a moment. If it still refuses, the speed controller needs its own reverse setting changed to "direct" |
| Wheels barely turn | The steering limits are set too tight. Needs a computer to change |
| Car steers the wrong way | Needs a settings change — do not fix this by reversing the channel on your handset |
| **Steering servo buzzes or gets hot** | **Switch off now.** The steering is pushing against its own stop and is burning out |
| Blade does nothing | Flick the Blade switch fully off, then on |
| Blade comes home by itself while you are still holding the switch | It has hit its 5-second limit. Let go, then try again |
| Trigger will not arm | Flick the Arm switch fully off, then on |
| Tilt readout says `NOMPU` | The tilt sensor is not answering. Check its four wires at `PB6` and `PB7` |
| Alarm never goes off | The car has not been driven for 5 minutes since switch-on, or is still inside its first 10 minutes |
| Alarm went off while you were driving | It cannot. The movement watch only runs with the remote off — you had a dropout |

---

## 14. Things not to do

**Do not connect the battery straight to the voltage sense pin.** It needs the
two resistors. Straight through destroys the board.

**Do not wire the receiver's TX to the car's TX.** They cross over.

**Do not plug anything into the blade socket and the self-righting arm at the
same time.** It is one socket, and only one of the two is set up at a time.

**Do not keep driving a steering servo that is buzzing.** It is burning out
while you listen to it.

**Do not switch the remote off first and leave the car running.** That starts
the alarm countdown.

**Do not try to change any of the numbers in this guide from the remote.** They
are fixed inside the board and need a computer, a cable and the right software.
If a number needs changing, find whoever set the car up.

---

## Want to change something?

Everything in this guide is fixed inside the board when the software is loaded
onto it. Changing any of it means editing a settings file on a computer and
loading the software onto the board again.

If that is you, the full technical manual is `MANUAL.md` (Russian:
`MANUAL-ru.md`) and every setting lives in `include/config.h`.
