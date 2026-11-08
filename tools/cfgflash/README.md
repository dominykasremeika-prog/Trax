# CFG-FLASH

A desktop tool for this firmware: edit the settings in `include/config.h`,
rebuild, and flash the board over ST-LINK, without leaving one window.

Українською: [README-uk.md](README-uk.md)

---

## Running it

**Windows** — double-click `CFG-FLASH.bat`.

**Linux** — `./cfg-flash.sh`

**Either** — `python cfgflash.py`

The first run sets itself up: it finds a Python 3.11 or newer, builds a private
virtualenv in `.cfgflash/venv`, installs PySide6 into it and starts. It tells
you what it is about to do and asks first. Later runs skip straight to the
window.

If no suitable Python is found it says so and points at python.org. Nothing
else needs installing by hand.

### Flags

| Flag | Effect |
|---|---|
| `--simulate` | Start in SIMULATE mode — replays recorded ST-LINK output, touches no hardware |
| `--lang uk` / `--lang en` | Start in a given language |
| `--yes` | Answer the first-run setup prompt automatically |
| `--no-bootstrap` | Never build a virtualenv; fail if PySide6 is missing |

---

## What it detected in this project

CFG-FLASH reads the project rather than assuming anything about it:

| | |
|---|---|
| MCU | **STM32F103C8T6** — Cortex-M3, 64 KB flash, 20 KB RAM |
| Flash base | `0x08000000` |
| Build system | **PlatformIO** (`platformio.ini`) |
| Environments | `F103_serial` (default), `CC3D`, `PURPLEPILL` |
| Firmware | `.pio/build/<env>/firmware.elf` |

The MCU comes from `platformio.ini` → `board = genericSTM32F103C8` → the board
JSON in the installed PlatformIO platform. There is no `.ioc` file and no
project-local linker script; the linker script belongs to the Arduino core
variant `Generic_F103Cx`.

---

## The window

```
┌────────────────────────────────────────────────────────────┐
│ CFG-FLASH                        ENV  LANG  [SETTINGS]     │
├────────────────────────────────────────────────────────────┤
│ BOARD STATUS  PROBE  FW  MCU  DEV ID  FLASH  VTARGET  STATE│
├──────────────┬─────────────────────────────────────────────┤
│ GROUPS       │ NAME | VALUE | UNIT | RANGE | DESCRIPTION    │
│ ALL          │                                             │
│ RECEIVER…    │                                             │
│ STEERING     │                                             │
│ …            │                                             │
├──────────────┴─────────────────────────────────────────────┤
│ LOG                                          [progress]    │
├────────────────────────────────────────────────────────────┤
│ RELOAD SAVE DIFF BUILD FLASH ABORT  [ ]FULL ERASE  PRESETS │
└────────────────────────────────────────────────────────────┘
```

- **Amber** value = changed but not saved.
- **Red** value = invalid; SAVE is blocked until it is fixed.
- **DIFF** shows a unified diff against the file on disk before you commit to it.
- **FLASH** runs the whole sequence: save if dirty → build → write → verify →
  reset, stopping at the first non-zero exit code.

---

## How config.h is read

This project's config.h uses `constexpr`, not `#define` — deliberately, as the
note at the foot of `include/target.h` explains. CFG-FLASH parses
`constexpr <type> NAME = <value>;` and also plain `#define` for the leaf
headers.

There are no `@range`/`@group`/`@unit` annotations in the file, so everything
is derived from what is already there:

| Column | Comes from |
|---|---|
| Group | the `// ===== N. SECTION =====` banners — all 12 of them |
| Enum choices | the `enum eX { … };` declarations at the top of the file |
| Unit | the name suffix: `_MS`, `_US`, `_DEG`, `_PCT`, `_HZ`, `_G` |
| Description | the trailing comment, else the first sentence of the block above |
| Range | the C type — `uint8_t` is 0–255, and so on |

Annotations are still honoured if you ever add them:

```c
constexpr int MOTOR_PWM_FREQ = 20000;  // @range 1000 50000 @unit Hz @desc PWM frequency
constexpr int DEBUG_UART = 1;          // @type bool @group Debug
constexpr int MODE = 2;                // @enum 0:IDLE 1:MANUAL 2:AUTO
```

An `@range` blocks saving when violated. Derived ranges only block on a real
type violation; a suspicious-looking value warns in amber but never stops you,
because a `_US` suffix means a servo pulse width on one line and a travel
*span* on the next, and a tool that guessed wrong would just be in the way.

### Writing back

A save changes **only the value token**. Everything else in the file — every
comment, blank line, alignment space and line ending — is copied through
untouched, because the writer splices into recorded character spans rather than
regenerating lines. A five-value edit changes exactly five lines of 981.

Before every write, the current file is copied to
`.cfgflash/backups/config.h.<timestamp>.bak`, and the last 10 are kept.

### What is not editable

| Kind | Why |
|---|---|
| `OUTPUT_FAILSAFE[…] = { … }` | Brace initialiser with mixed int and enum members |
| `CH1`…`CH16`, `CH_NONE` | Four declarators share one line; the file itself says these need no edits |

Everything else — 102 of the 120 rows — is editable.

### Two cases worth knowing about

**Expression values.** Six alarm timers are written as arithmetic, e.g.
`ALARM_BOOT_DELAY_MS = 10UL * 60UL * 1000UL`. CFG-FLASH evaluates these and
shows a spinbox, tagged **EXPR** in the RANGE column. Saving replaces the whole
expression with one number — `600000UL` — so the arithmetic form is lost. If
the line has a trailing comment stating the old duration (`// 10 minutes`),
that comment is *not* updated and will need fixing by hand.

**Channel assignments.** `CH_THROTTLE = CH2` gets a dropdown of CH1–CH16 plus
a REV tick, which writes the leading-minus form (`-CH4`) that config.h
documents as reversing a channel.

---

## Board detection

Every 2 seconds, off the UI thread:

```
STM32_Programmer_CLI -l st-link          → probes, serial numbers, firmware
STM32_Programmer_CLI -c port=SWD mode=UR → device name, ID, flash size, voltage
```

`mode=UR` (connect under reset) is tried first and falls back to `HOTPLUG`.
With several probes attached, pick one by serial number from the dropdown;
that `sn=` is used for every subsequent call. Polling stops while building or
flashing, because the CLI cannot reach a probe another invocation already holds.

**On the MCU warning.** An F103C8 does not report its part number — it says
`STM32F101/F102/F103 Medium-density`, ID `0x410`. So the check compares family
token and device ID, not strings, and stays quiet unless the family genuinely
disagrees. A warning that fired on every connect would just teach you to
ignore it.

### SIMULATE mode

Replays recorded CLI output from `tests/fixtures/` through the identical parse
and state-machine path, so the status panel, progress bar and log can be
exercised with nothing plugged in. It never invokes the CLI and never reaches
hardware. The tick is in the status panel.

---

## Safety

Two rules are enforced in code, in the single function that builds every CLI
argument list — not merely documented:

- **Option bytes are never touched.** Any `-ob` argument raises before a
  process is spawned. Setting RDP level 2 is irreversible: the chip can never
  be reprogrammed or debugged again.
- **Mass erase requires the FULL ERASE tick.** `-e all` is emitted only when
  it is ticked, and that tick is deliberately *not* saved to settings — it
  resets to off on every launch, so a mass erase is always a fresh decision.

Flashing always shows a confirmation dialog first, listing the MCU, probe
serial, firmware path, file size and build time.

---

## Everything is local

CFG-FLASH is a native Qt desktop application. No web view, no server, no
`localhost`, no listening port, no network calls, no telemetry, no account. At
runtime it touches the local filesystem and two local executables
(`pio`, `STM32_Programmer_CLI`) and nothing else. A test
(`tests/test_locality.py`) asserts that no networking module is imported
anywhere in the package, so this cannot regress quietly.

The one exception is first-run setup, which shells out to `pip` to download
PySide6 from PyPI. It happens once, it asks first, and after that the tool runs
entirely offline.

---

## Settings

`.cfgflash/settings.json` — language, tool paths, build command, chosen
environment and probe, poll interval. Edit through the SETTINGS dialog. The
build command is free text, so `pio run -e F103_serial` can become anything
you like.

Presets live in `.cfgflash/presets/*.json` and hold every editable value.

---

## Tests

```
.cfgflash/venv/Scripts/python -m pytest tools/cfgflash/tests/ -v
```

82 tests. The important one is `test_round_trip_of_real_config_is_byte_identical`,
which parses the actual 981-line config.h and writes it back unchanged,
asserting the bytes match. Also covered: every value type, CRLF files (this
repo has `core.autocrlf=true`, so config.h can arrive either way), `#if 0`
skipping, backup rotation, the `-ob` guard, mass-erase absence, MCU matching
against recorded output, and EN/UK catalog parity.

---

## Known limitations

- Real flashing is untested by the author — STM32CubeProgrammer was not
  installed on the development machine and no ST-LINK was attached. Parsing,
  command construction and the safety guards are unit-tested against recorded
  output; the write to silicon is not.
- An EXPR rewrite leaves a stale trailing comment, as described above.
- `OUTPUT_FAILSAFE` is read-only.
