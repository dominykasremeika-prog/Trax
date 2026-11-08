# Unattended alarm — logic

How the car decides, on its own, that it has been left somewhere and should
fire the trigger output.

> **The alarm is off by default.** `ALARM_ENABLED` (config.h section 8) is
> `false` as shipped, which is the first gate on the diagram — everything below
> it describes what happens only once it is switched on. With it off the
> trigger output answers to `CH_TRIGGER_ARM` and `CH_TRIGGER_FIRE` alone.

![Alarm decision flowchart](alarm-flowchart.png)

Source: `src/trigger.cpp` — `alarmUpdate()`, `triggerOutputPermitted()` and
`triggerDrivePin()`. Every value on the diagram is set in `include/config.h`,
section 8 for the alarm and section 7 for `ARM_TIMER`; the numbers shown are
the ones configured today.

## Which copy to hand someone

The same logic is drawn four times, in two registers and two languages:

| file | for |
|---|---|
| `alarm-flowchart.png` | reading next to the source — names `ALARM_*`, `downMs`, `alarmUpdate()` |
| `alarm-flowchart-ru.png` | the same, in Russian |
| `alarm-flowchart-plain.png` | **anyone who has never seen the code** — no identifiers at all |
| `alarm-flowchart-plain-ru.png` | the same, in Russian |

There is a companion sheet for the *other* thing that can ask for the output
— the arm and fire switches on the transmitter — in `trigger-flowchart.md`,
drawn in the same four registers. The two share the "What reaches the output
pin" panel, drawn identically on both, because it is the same code.

The plain pair is the one to give an owner, a tester, or anyone asking "what
does it actually do". It says "the remote" rather than "the link", "alarm on"
rather than "latched", and spells every threshold out in minutes and seconds
instead of naming the constant that holds it. Nothing is simplified away — it
is the same node graph, so an answer read off the plain copy is the answer the
firmware gives.

![Alarm decision flowchart, plain language](alarm-flowchart-plain.png)

---

## The master switch comes first

`ALARM_ENABLED` is checked before anything else in `alarmUpdate()`, ahead even
of the timekeeping. That ordering is the point: with it `false` nothing here
accrues, latches or warns — the link-qualify total is not counted, no reference
pose is captured, no countdown runs, and the steering is never taken over for a
warning sweep. There is no half-running state to reason about.

Because it is `constexpr`, `false` also folds the alarm out of the build rather
than leaving it running and ignored — about 900 bytes of flash on this target.

## Why the qualification gate exists

From inside the firmware these two situations are identical — both are simply
"no link":

- a car that was driven and has now been left alone → **should** alarm
- a car switched on next to a transmitter that is off, or that never bound
  → **must not** alarm

`ALARM_LINK_QUALIFY_MS` is the only thing separating them. It is counted as a
*total* since power-up rather than one unbroken stretch, so a dropout behind a
fence does not throw away credit already earned — fifteen twenty-second bursts
of driving qualify exactly as five solid minutes does. Once reached it stays
reached until the next power cycle: the car has been driven, so it is worth
guarding for as long as it stays switched on.

## Two ways to latch, and they run in parallel

| path | live from | fires | warned first? |
|---|---|---|---|
| signal loss | link drops | `ALARM_SIGNAL_LOST_MS` later | yes — `ALARM_WARNING_MS` of steering sweep |
| movement | `ALARM_MOTION_ARM_DELAY_MS` after the link drops | immediately, on any movement past `ALARM_MOVEMENT_DEG` | no |

Both are evaluated on every pass, and whichever latches first fires the alarm.
The movement watch does **not** wait for the signal-loss countdown: once the
settle delay has elapsed it is live for the whole of that countdown, so a car
picked up at 90 seconds alarms at 90 seconds, not at 30 minutes.

The movement path gets no warning because it does not count down to anything:
it fires the moment the car is picked up, and telling whoever is holding it how
long they have would be worse than useless.

### The one blind window

Movement during the first `ALARM_MOTION_ARM_DELAY_MS` after the link drops is
not detected, and worse, it is not merely missed: the reference pose is
captured on the first good reading *after* that delay, so wherever the car has
been moved to becomes the new baseline. A car lifted and set down within that
window is then only caught by the signal-loss countdown.

The delay exists because a reference taken from a car that is still rolling or
settling is worse than no reference at all -- it would either fire on the car's
own motion or bake a moving pose into the baseline. Shortening it narrows the
blind window and raises that risk; the two cannot both be had.

## Two interlocks the alarm does not get past

Latching is not the same as firing. Everything above decides whether the alarm
*wants* the output; `triggerOutputPermitted()` decides whether anything is
allowed to have it, and it is checked inside `triggerDrivePin()` — the one
function permitted to raise the pin. That is the "What reaches the output pin"
panel on the diagram, and both of its top two gates belong to the output rather
than to either path into it:

| gate | scope | cleared by |
|---|---|---|
| either switch found on — in the first valid frame after power-up, or in the `ARM_TIMER_CHECK_MS` window when `ARM_TIMER` expires | the whole session | a power cycle, and nothing else |
| within `ARM_TIMER` of power-up (**5 min**) | until it elapses | waiting |

So the alarm can be latched, the console can read `LATCHED`, and PB5 can still
be low — because `CH_TRIGGER_ARM` or `CH_TRIGGER_FIRE` was found up at power-up
or when `ARM_TIMER` expired (either switch, either moment), or simply because
`ARM_TIMER` has not run out yet. Neither gate is reachable from the transmitter, in either
direction: they cannot be defeated from it, and the alarm cannot buy its way
past them either. The alarm is meant to be undefeatable from the transmitter,
not undefeatable full stop.

Where those two gates come *from* — the first valid frame after power-up, and
the `ARM_TIMER_CHECK_MS` window — is drawn in full on `trigger-flowchart.png`,
along with everything else the switches have to get past.

`ARM_TIMER` is shorter than `ALARM_BOOT_DELAY_MS` (10 min) at the values set
today, so in practice the alarm clears it long before it can reach a latch.
Shortening the alarm's own delays below it does not change that: the output
stays low until `ARM_TIMER` has elapsed whatever the alarm has decided.

## One firing is a bounded event

`TRIGGER_MAX_HIGH_MS` caps how long the output stays high. When it expires the
pin drops, the latch clears, the movement reference is dropped and the
signal-loss countdown restarts — so the alarm re-arms rather than either
sounding forever or switching itself off permanently.

---

## Regenerating the images

Both sheets are generated, and both are held to `include/config.h` — in two
different ways, because their text is built differently:

- **`gen_trigger_flowchart.py`** reads every threshold and timer out of
  `config.h` and formats it into the text at build time. Change
  `TRIGGER_CONFIRM_MS` and the next build says the new number, in all four
  registers, with the right Russian plural.
- **`gen_alarm_flowchart.py`** has its numbers written into the prose by hand
  (they sit mid-sentence in four languages), so instead it carries a table of
  every value it assumes and **refuses to build** if `config.h` disagrees,
  naming the constant and both values. It cannot drift silently; it can only
  fail loudly until the strings are updated. Its alarm-off branch also reads
  `ALARM_ENABLED` and says whether that is how this build is set.

```
python tools/gen_alarm_flowchart.py   DOCUMENTATION/alarm-flowchart.svg            en
python tools/gen_alarm_flowchart.py   DOCUMENTATION/alarm-flowchart-ru.svg         ru
python tools/gen_alarm_flowchart.py   DOCUMENTATION/alarm-flowchart-plain.svg      plain
python tools/gen_alarm_flowchart.py   DOCUMENTATION/alarm-flowchart-plain-ru.svg   plain-ru
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart.svg          en
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-ru.svg       ru
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-plain.svg    plain
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-plain-ru.svg plain-ru
npx -y sharp-cli -i DOCUMENTATION/alarm-flowchart.svg                  -i DOCUMENTATION/alarm-flowchart-ru.svg                  -i DOCUMENTATION/alarm-flowchart-plain.svg                  -i DOCUMENTATION/alarm-flowchart-plain-ru.svg                  -i DOCUMENTATION/trigger-flowchart.svg                  -i DOCUMENTATION/trigger-flowchart-ru.svg                  -i DOCUMENTATION/trigger-flowchart-plain.svg                  -i DOCUMENTATION/trigger-flowchart-plain-ru.svg                  -o DOCUMENTATION -f png --density 144
```

The drawing primitives, the SVG emitter and every self-check live in
`tools/flowchart_lib.py`, shared by both scripts, so a check added for one
sheet holds for the other. Each script is then only its `STRINGS` table and
the hand-placed geometry.

All four registers of a sheet come from one geometry and one set of checks, so
they cannot drift apart -- all wording lives in the `STRINGS` table at the top
of the script.
In the `en` and `ru` pair, code identifiers (`downMs`, `ALARM_*`,
`alarmUpdate()`, file paths) are deliberately left untranslated so the diagram
can be read side by side with `config.h`. The `plain` pair deliberately breaks
that rule: it is not meant to be read next to `config.h`, so it carries no
identifiers at all.

Each script hand-places every block and then checks its own output: blocks that
overlap, text that overruns a block or a panel, connectors that cross a block
they do not terminate on, band titles that collide with a block, and any
non-orthogonal segment are all reported, and it exits non-zero rather than
writing a diagram with those faults. Because Russian runs longer than English,
the text-fit check names the block and the `w_<id>` override to set when a
translation no longer fits. The PNG step needs network access the first time;
the SVG step needs nothing.
