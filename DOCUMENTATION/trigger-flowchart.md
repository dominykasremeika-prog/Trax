# Armed trigger — how the switches reach the output

How the arm switch and the fire switch on the transmitter, read over the RC
link, get from a flipped switch to the trigger output on PB5 — and every gate
in between that can stop them.

![Armed trigger decision flowchart](trigger-flowchart.png)

Source: `src/trigger.cpp` — `triggerUpdate()`, `triggerOutputPermitted()` and
`triggerDrivePin()`. Every value on the diagram is set in `include/config.h`
section 7, and is **read from there when the diagram is generated** — the
numbers shown are always the ones the firmware was built with.

This is the companion to `alarm-flowchart.md`. That sheet draws the one asker
of the output that does *not* need the transmitter; this one draws the other.
They share the "What reaches the output pin" panel on the right, drawn
identically on both, because it is the same code: `triggerOutputPermitted()`
and `triggerDrivePin()` sit between every request and the pin, whichever path
made it.

## Which copy to hand someone

The same logic is drawn four times, in two registers and two languages:

| file | for |
|---|---|
| `trigger-flowchart.png` | reading next to the source — names `CH5`, `TRIGGER_CONFIRM_MS`, the console states |
| `trigger-flowchart-ru.png` | the same, in Russian |
| `trigger-flowchart-plain.png` | **anyone who has never seen the code** — no identifiers, no microseconds |
| `trigger-flowchart-plain-ru.png` | the same, in Russian |

The plain pair says "the remote" rather than "the link", "flipped on" rather
than "≥ 1850 µs", and carries no console words. It is the same node graph, so
an answer read off it is the answer the firmware gives.

![Armed trigger decision flowchart, plain language](trigger-flowchart-plain.png)

---

## The three bands are three different kinds of gate

**Session lockout** is checked first because it is the only thing on the
sheet that is *permanent*. Two moments matter — the first frame the firmware
ever sees with usable switch data, and the `ARM_TIMER_CHECK_MS` window that
opens the instant `ARM_TIMER` expires — and at either of them, **either**
switch reading ON locks the output out until the board is power-cycled. Not
both switches: either. A fire switch left up on its own is the worse of the
two, because its confirm timer would otherwise be running from the first frame
and the next deliberate arm would fire with no separate pull of the trigger.

**Arming** is the arm-state machine (`SAFESTART` → `DISARMED` → `ARMED`),
drawn as the three questions it amounts to on every pass:

1. Has the arm switch been seen OFF for `TRIGGER_CONFIRM_MS` since the link
   came up? Until it has, the state is `SAFESTART` and nothing can arm — a
   transmitter that powers up with the switch already flipped does not get to
   arm just by being there.
2. Is the arm switch firmly ON right now? Anything less — including the dead
   band between the two thresholds — disarms **instantly**, with no debounce
   on the way down.
3. Has it been firmly ON, without a break, for `TRIGGER_CONFIRM_MS`? Then it
   is `ARMED`.

That linearisation is exact, not a simplification: `ARMED` holds if and only
if safe-start has been passed since the link came up and the arm channel has
read firmly ON without a break for the confirm time — which are precisely the
two timestamps `trigger.cpp` keeps.

**Firing** is one question — is the fire switch firmly ON, and has it been for
`TRIGGER_CONFIRM_MS` — and it is only asked once armed. Its confirm timer runs
independently, so a fire switch flipped *before* arming fires the instant
arming completes. That is by design (it is the ordinary "safety off, then
trigger" sequence), and it is also exactly why the lockout checks test the fire
switch and not just the arm switch.

## The dead band

Between `TRIGGER_SWITCH_LOW_THRESHOLD_US` and `TRIGGER_SWITCH_HIGH_THRESHOLD_US`
a switch reads as neither ON nor OFF. That is deliberate and asymmetric:

| the dead band… | because |
|---|---|
| **disarms** an armed switch | "not firmly ON" is the disarm condition, and this is not firmly ON |
| does **not** satisfy `SAFESTART` | only a positive OFF counts as the switch having been seen down |
| does **not** latch the lockout | a channel that is not saying anything is not a switch that was left up |

A servo channel stuck at mid-travel therefore cannot arm, cannot fire, and
cannot lock the session out — it can only ever drop an armed switch back to
`DISARMED`.

## What a link drop resets, and what it does not

Losing the link, or either channel leaving `TRIGGER_CHANNEL_VALID_*`, resets
the whole RC path: the state goes back to `SAFESTART` and all three switch
timers are cleared. A reconnect therefore requires seeing the arm switch sit
OFF again before anything can re-arm; it does not pick up where it left off.

The one thing that survives is the session lockout. It is set once and never
cleared, and `triggerGetState()` reports it ahead of the link check for the
same reason.

The alarm still gets its say on that branch — a dropped link is exactly the
condition it exists for — which is what the "The alarm still asks →" on the
`NOLINK` block means.

## The output stage is shared

Everything above decides whether the switches *want* the output. Whether
anything is allowed to have it is decided in `triggerDrivePin()`, and that is
the panel on the right — the same four gates, in the same order, as on
`alarm-flowchart.png`. The two lockout blocks in the top band of this sheet
are where the first of those gates gets *set*; the panel is where it is
*tested*, on every request, from either path.

`ARM_TIMER` deserves one note here: inside it, the switches can be worked all
the way through to armed-and-firing and the pin will not move. The console
reports `BOOTWAIT` in that state rather than `ARMED`, because `ARMED` would be
describing the wrong thing.

## Console states, in priority order

`TRIG=` on the console channel monitor reads one of: `LOCKOUT` · `NOLINK` ·
`FIRING` · `BOOTWAIT` · `SAFESTART` · `DISARMED` · `ARMED`. Highest priority
first — `LOCKOUT` outlives any number of dropouts and reconnections, and
`BOOTWAIT` outranks the arm state because the pin cannot move regardless of
it. Each word matches a block on the technical diagram.

---

## Regenerating the image

See the "Regenerating the images" section of `alarm-flowchart.md` — the
commands, the shared library and the self-checks are described there once for
both sheets. In short:

```
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart.svg          en
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-ru.svg       ru
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-plain.svg    plain
python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart-plain-ru.svg plain-ru
```

Unlike the alarm sheet, nothing numeric is written into this script's
`STRINGS` table: every threshold and timer is a `{placeholder}` filled from
`config.h` by `flowchart_lib.read_config()`, and durations are formatted by
`fmt_ms()` with the correct unit and Russian plural. Changing a value in
`config.h` changes the diagram on the next build, in all four registers, with
no string to edit. The self-checks then confirm the new text still fits.
