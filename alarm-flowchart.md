# Unattended alarm — logic

How the car decides, on its own, that it has been left somewhere and should
fire the trigger output.

![Alarm decision flowchart](alarm-flowchart.png)

Source: `src/trigger.cpp` — `alarmUpdate()` and `triggerDrivePin()`. Every
value on the diagram is set in `include/config.h` section 8; the numbers shown
are the ones configured today.

## Which copy to hand someone

The same logic is drawn four times, in two registers and two languages:

| file | for |
|---|---|
| `alarm-flowchart.png` | reading next to the source — names `ALARM_*`, `downMs`, `alarmUpdate()` |
| `alarm-flowchart-ru.png` | the same, in Russian |
| `alarm-flowchart-plain.png` | **anyone who has never seen the code** — no identifiers at all |
| `alarm-flowchart-plain-ru.png` | the same, in Russian |

The plain pair is the one to give an owner, a tester, or anyone asking "what
does it actually do". It says "the remote" rather than "the link", "alarm on"
rather than "latched", and spells every threshold out in minutes and seconds
instead of naming the constant that holds it. Nothing is simplified away — it
is the same node graph, so an answer read off the plain copy is the answer the
firmware gives.

![Alarm decision flowchart, plain language](alarm-flowchart-plain.png)

---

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

## One firing is a bounded event

`TRIGGER_MAX_HIGH_MS` caps how long the output stays high. When it expires the
pin drops, the latch clears, the movement reference is dropped and the
signal-loss countdown restarts — so the alarm re-arms rather than either
sounding forever or switching itself off permanently.

---

## Regenerating the image

The diagram is generated, so it can follow the config values rather than
drifting from them:

```
python tools/gen_alarm_flowchart.py alarm-flowchart.svg          en
python tools/gen_alarm_flowchart.py alarm-flowchart-ru.svg       ru
python tools/gen_alarm_flowchart.py alarm-flowchart-plain.svg    plain
python tools/gen_alarm_flowchart.py alarm-flowchart-plain-ru.svg plain-ru
npx -y sharp-cli -i alarm-flowchart.svg -i alarm-flowchart-ru.svg \
                 -i alarm-flowchart-plain.svg -i alarm-flowchart-plain-ru.svg \
                 -o . -f png --density 144
```

All four come from one geometry and one set of checks, so they cannot drift
apart -- all wording lives in the `STRINGS` table at the top of the script.
In the `en` and `ru` pair, code identifiers (`downMs`, `ALARM_*`,
`alarmUpdate()`, file paths) are deliberately left untranslated so the diagram
can be read side by side with `config.h`. The `plain` pair deliberately breaks
that rule: it is not meant to be read next to `config.h`, so it carries no
identifiers at all.

The script hand-places every block and then checks its own output: blocks that
overlap, text that overruns a block or a panel, connectors that cross a block
they do not terminate on, band titles that collide with a block, and any
non-orthogonal segment are all reported, and it exits non-zero rather than
writing a diagram with those faults. Because Russian runs longer than English,
the text-fit check names the block and the `w_<id>` override to set when a
translation no longer fits. The PNG step needs network access the first time;
the SVG step needs nothing.
