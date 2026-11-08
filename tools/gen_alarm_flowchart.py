# -*- coding: utf-8 -*-
"""Generates the alarm flowchart SVG.

    python tools/gen_alarm_flowchart.py DOCUMENTATION/alarm-flowchart.svg [en|ru|plain|plain-ru]

Layout is hand-placed rather than auto-routed so the reading order is a single
top-to-bottom spine, with every branch that ends the pass exiting to the right
and every branch that skips ahead returning down the left rail.

All wording lives in STRINGS below, so all four diagrams share one geometry and
one set of self-checks and cannot drift apart.

There are two registers, in two languages each:

  en / ru        for a reader holding the diagram next to the source. Code
                 identifiers (downMs, ALARM_*, alarmUpdate(), file paths) are
                 deliberately NOT translated in these -- they are symbols in
                 the source, and the reader has to be able to match them
                 against config.h character for character.

  plain/plain-ru for a reader who has never seen the source. These carry no
                 identifiers at all: every threshold is spelled out in plain
                 units, and "link"/"latched"/"TX" become "remote"/"alarm on".

Per-language width and font-size overrides ("w_F", "fs_G", ...) exist because
Russian runs longer than English; the text-fit check below reports exactly
which block needs one.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from flowchart_lib import Diagram, C, FONT, MONO, read_config  # noqa: E402

STRINGS = {}

STRINGS["en"] = {
    "title": u"Unattended alarm — decision logic",
    "sub": u"src/trigger.cpp   alarmUpdate()  —  evaluated every loop() iteration",
    "note": u"Both shaded groups below run on every pass. The movement watch does NOT wait for "
            u"the countdown — whichever latches first fires the alarm.",
    "band1": u"SIGNAL-LOSS COUNTDOWN",
    "band2": u"MOVEMENT WATCH  —  live from 60 s",
    "yes": u"yes", "no": u"no",

    "n_A": [u"alarmUpdate()"],
    "n_EN": [u"ALARM_ENABLED?"],
    "n_B": [u"Within ALARM_BOOT_DELAY_MS", u"of power-up?     10 min"],
    "n_C": [u"Link up?"],
    "n_D": [u"QUALIFIED?", u"5 min of link time earned"],
    "n_E": [u"downMs = time since link last up"],
    "n_F": [u"downMs ≥ ALARM_SIGNAL_LOST_MS?", u"30 min"],
    "n_G": [u"Not latched, and inside the", u"final ALARM_WARNING_MS?   10 s"],
    "n_H": [u"downMs ≥ ALARM_MOTION_ARM_DELAY_MS?", u"60 s — let the car settle first"],
    "n_I": [u"IMU readings usable?"],
    "n_J": [u"Reference pose captured?"],
    "n_L": [u"Any axis moved more than", u"ALARM_MOVEMENT_DEG?    30°"],
    "n_RET": [u"return  —  latched?"],
    "n_X0_off": [u"no alarm, ever  —  this is", u"the default. The output obeys",
                 u"the arm/fire switches alone"],
    "n_X0_on": [u"no alarm, ever. The output", u"obeys the arm/fire switches",
                u"alone. (Not this build — it's on)"],
    "p2note": u"Asked by the alarm above or the arm/fire switches (trigger-flowchart.png)",
    "n_X1": [u"no alarm", u"nothing remembered yet"],
    "n_X2": [u"no alarm  —  reset all", u"turning the TX back on", u"is what silences it"],
    "n_X3": [u"no alarm  —  never driven,", u"so it has not been", u"left anywhere"],
    "n_LA": [u"LATCHED", u"the alarm will fire"],
    "n_WA": [u"WARNING", u"wheels sweep left ↔ right"],
    "n_CP": [u"capture pitch/roll/tilt", u"as the pose it was left in"],
    "n_L2": [u"LATCHED", u"someone moved it"],

    "p1": u"How QUALIFIED is earned",
    "p1lines": [(u"Time the link is up is added to a running total,", 0),
                (u"counted from power-up.", 0),
                (u"", 0),
                (u"Once that total reaches ALARM_LINK_QUALIFY_MS", 1),
                (u"(5 min) the car is QUALIFIED for good, until it is", 1),
                (u"switched off.", 1),
                (u"", 0),
                (u"A total, not one unbroken stretch: a dropout does", 0),
                (u"not throw away credit already earned.", 0)],

    "p2": u"What reaches the output pin",
    "n_PB0A": [u"Session locked out?", u"a switch was found up"],
    "n_PB0B": [u"Less than ARM_TIMER", u"since power-up?  5 min"],
    "n_PB1": [u"Anything asking", u"for the output?"],
    "n_PB2": [u"Held HIGH for 30 s", u"already?"],
    "n_PB3": [u"pin LOW · re-arm", u"countdown restarts"],
    "n_PLK": [u"pin LOW", u"until power cycle"],
    "n_PLB": [u"pin LOW"],
    "n_PN1": [u"pin LOW"],
    "n_PN2": [u"pin HIGH"],

    "p3": u"After the transmitter goes off",
    "p3rows": [(u"0", u"link drops, throttle neutral, steering centred", 0),
               (u"0 – 60 s", u"movement watch settling, not yet armed", 0),
               (u"60 s", u"reference pose captured where it stopped", 0),
               (u"60 s – 30:00", u"movement watch LIVE — fires on the spot", 1),
               (u"29:50", u"wheels start sweeping, last chance", 0),
               (u"30:00", u"trigger output HIGH", 0),
               (u"30:30", u"output drops, re-arms, countdown restarts", 0)],
    "p3foot": [u"Turning the transmitter on at any point above",
               u"stops everything and clears the latch."],

    "p4": u"Shapes",
    "legend": [u"start / end", u"action", u"decision", u"stops, no alarm",
               u"alarm fires", u"warning only"],
}

STRINGS["ru"] = {
    "title": u"Автономная сигнализация — логика решения",
    "sub": u"src/trigger.cpp   alarmUpdate()  —  выполняется на каждой итерации loop()",
    "note": u"Обе выделенные группы выполняются на каждом проходе. Контроль движения НЕ ждёт "
            u"окончания отсчёта — сработает то, что защёлкнётся первым.",
    "band1": u"ОТСЧЁТ ПОТЕРИ СВЯЗИ",
    "band2": u"КОНТРОЛЬ ДВИЖЕНИЯ  —  активен с 60 с",
    "yes": u"да", "no": u"нет",

    "n_A": [u"alarmUpdate()"],
    "n_EN": [u"ALARM_ENABLED?"],
    "n_B": [u"Прошло менее ALARM_BOOT_DELAY_MS", u"с момента включения?     10 мин"],
    "n_C": [u"Связь есть?"],
    "n_D": [u"QUALIFIED?", u"набрано 5 мин связи"],
    "n_E": [u"downMs = время с последней связи"],
    "n_F": [u"downMs ≥ ALARM_SIGNAL_LOST_MS?", u"30 мин"],
    "n_G": [u"Не защёлкнуто, и идут последние", u"ALARM_WARNING_MS?   10 с"],
    "n_H": [u"downMs ≥ ALARM_MOTION_ARM_DELAY_MS?", u"60 с — дать машине успокоиться"],
    "n_I": [u"Данные IMU пригодны?"],
    "n_J": [u"Опорное положение снято?"],
    "n_L": [u"Любая ось отклонилась больше", u"ALARM_MOVEMENT_DEG?    30°"],
    "n_RET": [u"возврат  —  защёлкнуто?"],
    "n_X0_off": [u"тревоги не будет никогда —", u"это значение по умолчанию.",
                 u"Выход слушает только тумблеры"],
    "n_X0_on": [u"тревоги не будет никогда.", u"Выход слушает только тумблеры.",
                u"(Не эта сборка — тревога вкл.)"],
    "p2note": u"Запрос идёт от тревоги выше или от тумблеров (trigger-flowchart-ru.png)",
    "n_X1": [u"тревоги нет", u"запоминать ещё нечего"],
    "n_X2": [u"тревоги нет  —  сброс всего", u"включить передатчик —", u"это и отключает тревогу"],
    "n_X3": [u"тревоги нет  —  не ездили,", u"значит машину нигде", u"не оставляли"],
    "n_LA": [u"ЗАЩЁЛКНУТО", u"тревога сработает"],
    "n_WA": [u"ПРЕДУПРЕЖДЕНИЕ", u"колёса ходят влево ↔ вправо"],
    "n_CP": [u"снять pitch/roll/tilt", u"как положение, где оставили"],
    "n_L2": [u"ЗАЩЁЛКНУТО", u"машину сдвинули"],

    "p1": u"Как зарабатывается QUALIFIED",
    "p1lines": [(u"Время работы связи складывается в общий", 0),
                (u"счёт, считая от включения питания.", 0),
                (u"", 0),
                (u"Когда счёт достигает ALARM_LINK_QUALIFY_MS", 1),
                (u"(5 мин), машина получает QUALIFIED до самого", 1),
                (u"выключения питания.", 1),
                (u"", 0),
                (u"Именно сумма, а не непрерывный отрезок:", 0),
                (u"обрыв связи не обнуляет накопленное.", 0)],

    "p2": u"Что доходит до выходного вывода",
    "n_PB0A": [u"Сеанс заблокирован?", u"тумблер был поднят"],
    "n_PB0B": [u"Прошло менее ARM_TIMER", u"с включения?    5 мин"],
    "n_PB1": [u"Кто-нибудь запрашивает", u"выход?"],
    "n_PB2": [u"Уже держится 30 с", u"во включённом?"],
    "n_PB3": [u"вывод LOW · перевзвод", u"отсчёт начинается заново"],
    "n_PLK": [u"вывод LOW", u"до передёргивания питания"],
    "n_PLB": [u"вывод LOW"],
    "n_PN1": [u"вывод LOW"],
    "n_PN2": [u"вывод HIGH"],

    "p3": u"После выключения передатчика",
    "p3rows": [(u"0", u"связь пропала, газ в нейтраль, руль в центр", 0),
               (u"0 – 60 с", u"контроль движения ещё не взведён", 0),
               (u"60 с", u"снято опорное положение на месте остановки", 0),
               (u"60 с – 30:00", u"контроль движения АКТИВЕН — сработает сразу", 1),
               (u"29:50", u"колёса начинают ходить, последний шанс", 0),
               (u"30:00", u"выход HIGH", 0),
               (u"30:30", u"выход снят, перевзвод, отсчёт заново", 0)],
    "p3foot": [u"Включение передатчика в любой момент",
               u"останавливает всё и снимает защёлку."],

    "p4": u"Обозначения",
    "legend": [u"начало / конец", u"действие", u"решение", u"стоп, без тревоги",
               u"тревога", u"только предупреждение"],

    # Russian runs longer than English -- these are the blocks the text-fit
    # check flagged, widened just enough to hold the translated wording.
    "w_B": 540, "w_E": 470, "w_G": 580, "w_I": 520, "w_L": 560,
    "w_X2": 330, "w_WA": 330, "w_CP": 330, "w_PB1": 300, "w_PB3": 310,
    "fs_p3v": 13,
}

# Plain English: the same logic with every code identifier and every piece of
# jargon taken out, for a reader who has never seen the source. This is the one
# language that deliberately breaks the "identifiers stay untranslated" rule
# above -- it is not meant to be read next to config.h, it is meant to be read
# by someone who only wants to know what the car does. Timings are spelled out
# in plain units instead of naming the constant that holds them.
STRINGS["plain"] = {
    "title": u"How the car decides it has been left alone",
    "sub": u"What the car works out, over and over, while nobody is holding the remote",
    "sub_mono": False,
    "note": u"Both shaded areas are checked every time. The movement watch does NOT wait for "
            u"the countdown — whichever happens first sets off the alarm.",
    "band1": u"30-MINUTE COUNTDOWN",
    "band2": u"MOVEMENT WATCH  —  awake after 60 s",
    "yes": u"yes", "no": u"no",

    "n_A": [u"The car runs this check many times a second"],
    "n_EN": [u"Has the alarm been switched", u"on for this car?"],
    "n_B": [u"Has the car been switched on", u"for less than 10 minutes?"],
    "n_C": [u"Is the remote switched on", u"and in range?"],
    "n_D": [u"Has the car ever been driven?", u"(5 minutes connected, added up)"],
    "n_E": [u"Work out how long the remote has been off"],
    "n_F": [u"Has the remote been off", u"for 30 minutes?"],
    "n_G": [u"Alarm not on yet, and the", u"30 minutes is 10 s away?"],
    "n_H": [u"Has the remote been off for 60 s?", u"(time for the car to settle)"],
    "n_I": [u"Can the tilt sensor", u"be read right now?"],
    "n_J": [u"Has the resting position", u"been remembered?"],
    "n_L": [u"Has the car tilted or turned", u"more than 30° since then?"],
    "n_RET": [u"Done  —  is the alarm on?"],
    "n_X0_off": [u"no alarm, ever — and this is", u"how the car is set up today.",
                 u"The output obeys the switches"],
    "n_X0_on": [u"no alarm, ever. The output", u"obeys the switches alone.",
                u"(Not how the car is set up today)"],
    "p2note": u"By the alarm above, or the remote's switches — trigger-flowchart-plain.png",
    "n_X1": [u"no alarm yet", u"still warming up"],
    "n_X2": [u"no alarm — everything resets", u"switching the remote on", u"is what shuts it up"],
    "n_X3": [u"no alarm — it was never", u"driven, so it was never", u"left anywhere"],
    "n_LA": [u"ALARM ON", u"the output switches on"],
    "n_WA": [u"LAST WARNING", u"the wheels waggle left ↔ right"],
    "n_CP": [u"Remember exactly how the", u"car is sitting right now"],
    "n_L2": [u"ALARM ON", u"someone moved the car"],

    "p1": u"How the car knows it was really driven",
    "p1lines": [(u"All the time the remote is on and connected", 0),
                (u"is added up, starting from switch-on.", 0),
                (u"", 0),
                (u"Once that adds up to 5 minutes, the car counts", 1),
                (u"as having been driven — and it stays that way", 1),
                (u"until it is switched off.", 1),
                (u"", 0),
                (u"It is a total, not one unbroken run: losing the", 0),
                (u"signal for a moment does not wipe out the credit.", 0)],

    "p2": u"What actually reaches the output",
    "n_PB0A": [u"Was a switch found up", u"at switch-on or 5 min?"],
    "n_PB0B": [u"Has the car been on", u"less than 5 minutes?"],
    "n_PB1": [u"Is anything asking", u"for the output?"],
    "n_PB2": [u"Has it been on for", u"30 seconds already?"],
    "n_PB3": [u"output off · re-arms", u"countdown starts again"],
    "n_PLK": [u"output off", u"until switched off and on"],
    "n_PLB": [u"output off"],
    "n_PN1": [u"output off"],
    "n_PN2": [u"output on"],

    "p3": u"What happens after the remote goes off",
    "p3rows": [(u"0", u"remote off — throttle and steering go neutral", 0),
               (u"0 – 60 s", u"movement watch still settling, not awake yet", 0),
               (u"60 s", u"the car remembers how it is sitting", 0),
               (u"60 s – 30:00", u"movement watch AWAKE — moving it sets it off", 1),
               (u"29:50", u"wheels start waggling — last chance", 0),
               (u"30:00", u"the output switches on", 0),
               (u"30:30", u"output off, re-arms, countdown starts again", 0)],
    "p3foot": [u"Switching the remote on at any point above",
               u"stops everything and clears the alarm."],

    "p4": u"What the shapes mean",
    "legend": [u"start / end", u"something happens", u"a question", u"stop, no alarm",
               u"alarm goes off", u"warning only"],
}

# Plain Russian: the plain-English diagram, not the technical Russian one, so
# it drops the identifiers rather than translating around them.
STRINGS["plain-ru"] = {
    "title": u"Как машина понимает, что её оставили одну",
    "sub": u"Что машина проверяет снова и снова, пока пульт никто не держит",
    "sub_mono": False,
    "note": u"Обе выделенные области проверяются каждый раз. Контроль движения НЕ ждёт "
            u"окончания отсчёта — сработает то, что случится первым.",
    "band1": u"ОТСЧЁТ 30 МИНУТ",
    "band2": u"КОНТРОЛЬ ДВИЖЕНИЯ  —  через 60 с",
    "yes": u"да", "no": u"нет",

    "n_A": [u"Машина проверяет это много раз в секунду"],
    "n_EN": [u"Сигнализация на этой", u"машине включена?"],
    "n_B": [u"Машина включена", u"меньше 10 минут назад?"],
    "n_C": [u"Пульт включён", u"и в зоне приёма?"],
    "n_D": [u"На машине вообще ездили?", u"(5 минут связи, суммарно)"],
    "n_E": [u"Считаем, сколько пульт уже выключен"],
    "n_F": [u"Пульт выключен", u"уже 30 минут?"],
    "n_G": [u"Тревоги ещё нет, и до 30 минут", u"осталось 10 с?"],
    "n_H": [u"Пульт выключен уже 60 с?", u"(дать машине успокоиться)"],
    "n_I": [u"Датчик наклона", u"сейчас читается?"],
    "n_J": [u"Положение покоя", u"уже запомнено?"],
    "n_L": [u"Машина наклонилась или повернулась", u"больше чем на 30° с тех пор?"],
    "n_RET": [u"Конец  —  тревога включена?"],
    "n_X0_off": [u"тревоги не будет никогда —", u"и именно так машина настроена",
                 u"сегодня. Выход слушает тумблеры"],
    "n_X0_on": [u"тревоги не будет никогда.", u"Выход слушает только тумблеры.",
                u"(Сегодня машина настроена иначе)"],
    "p2note": u"От тревоги выше или от тумблеров пульта — trigger-flowchart-plain-ru.png",
    "n_X1": [u"тревоги пока нет", u"машина ещё прогревается"],
    "n_X2": [u"тревоги нет — всё сбрасывается", u"включить пульт —", u"это её и выключает"],
    "n_X3": [u"тревоги нет — на ней", u"не ездили, значит нигде", u"и не оставляли"],
    "n_LA": [u"ТРЕВОГА", u"выход включается"],
    "n_WA": [u"ПОСЛЕДНЕЕ ПРЕДУПРЕЖДЕНИЕ", u"колёса ходят влево ↔ вправо"],
    "n_CP": [u"Запоминаем, как именно", u"машина сейчас стоит"],
    "n_L2": [u"ТРЕВОГА", u"машину сдвинули"],

    "p1": u"Как машина понимает, что на ней ездили",
    "p1lines": [(u"Всё время, пока пульт включён и есть связь,", 0),
                (u"складывается, считая от включения питания.", 0),
                (u"", 0),
                (u"Как только набежит 5 минут, считается, что на", 1),
                (u"машине ездили — и так будет до самого", 1),
                (u"выключения питания.", 1),
                (u"", 0),
                (u"Это именно сумма, а не непрерывный отрезок:", 0),
                (u"короткий обрыв связи не обнуляет накопленное.", 0)],

    "p2": u"Что на самом деле доходит до выхода",
    "n_PB0A": [u"Тумблер был поднят", u"при вкл. или на 5 мин?"],
    "n_PB0B": [u"Машина включена", u"меньше 5 минут назад?"],
    "n_PB1": [u"Кто-нибудь просит", u"включить выход?"],
    "n_PB2": [u"Он уже включён", u"30 секунд?"],
    "n_PB3": [u"выход выключен · перевзвод", u"отсчёт начинается заново"],
    "n_PLK": [u"выход выключен", u"до выкл./вкл. машины"],
    "n_PLB": [u"выход выключен"],
    "n_PN1": [u"выход выключен"],
    "n_PN2": [u"выход включён"],

    "p3": u"Что происходит после выключения пульта",
    "p3rows": [(u"0", u"пульт выключен — газ и руль в нейтраль", 0),
               (u"0 – 60 с", u"контроль движения ещё не проснулся", 0),
               (u"60 с", u"машина запоминает, как она стоит", 0),
               (u"60 с – 30:00", u"контроль ДЕЙСТВУЕТ — сдвинешь, сработает", 1),
               (u"29:50", u"колёса начинают ходить — последний шанс", 0),
               (u"30:00", u"выход включается", 0),
               (u"30:30", u"выход снят, перевзвод, отсчёт заново", 0)],
    "p3foot": [u"Включить пульт в любой момент выше —",
               u"и всё останавливается, тревога снимается."],

    "p4": u"Что означают фигуры",
    "legend": [u"начало / конец", u"что-то происходит", u"вопрос", u"стоп, без тревоги",
               u"тревога", u"только предупреждение"],

    "fs_p3v": 13,
}

OUT = sys.argv[1]
LANG = sys.argv[2] if len(sys.argv) > 2 else "en"
S = STRINGS[LANG]

W, HT = 1990, 2110
DG = Diagram(S, LANG, W, HT)
YES, NO = S["yes"], S["no"]

# The values printed on this diagram are written into STRINGS by hand, in four
# registers, so they cannot be substituted automatically without rewriting
# every sentence they sit in. What CAN be done is refuse to build a diagram
# that no longer matches the firmware: every number the strings assume is
# listed here against the constant it came from, and a config.h that says
# otherwise fails the build with both values named. The trigger diagram
# (gen_trigger_flowchart.py) takes the other approach and formats its values
# from config.h directly.
V = read_config()
ASSUMED = {
    "ALARM_BOOT_DELAY_MS":       600000,   # "10 min"
    "ALARM_LINK_QUALIFY_MS":     300000,   # "5 min"
    "ALARM_SIGNAL_LOST_MS":     1800000,   # "30:00"
    "ALARM_WARNING_MS":           10000,   # "10 s", "29:50"
    "ALARM_MOTION_ARM_DELAY_MS":  60000,   # "60 s"
    "ALARM_MOVEMENT_DEG":            30,   # "30°"
    "ARM_TIMER":                 300000,   # "5 min"
    "TRIGGER_MAX_HIGH_MS":        30000,   # "30 s", "30:30"
}
for k, want in ASSUMED.items():
    have = V[k]
    if have != want:
        DG.PROBLEMS.append("CONFIG DRIFT: %s is %r in config.h but the diagram "
                           "strings assume %r -- update STRINGS in this file" % (k, have, want))

# The alarm-off branch says whether it is how this build is set, so that
# claim follows ALARM_ENABLED rather than being a sentence someone has to
# remember to flip.
S["n_X0"] = S["n_X0_on"] if V["ALARM_ENABLED"] else S["n_X0_off"]

# ===================== MAIN COLUMN =====================
# RC sits far enough right of the widest diamond to leave room for a label.
SP, RC, RAIL, ROUT = 560, 1045, 120, 1250

DG.TX(60, 66, S["title"], 31, C["ink"], weight="600")
# The subtitle is monospaced where it names a source file, and proportional
# where it is a plain sentence -- mono on prose reads as a code fragment.
DG.TX(60, 96, S["sub"], 16, C["muted"], font=MONO if S.get("sub_mono", True) else FONT)
DG.TX(60, 122, S["note"], 16, C["ink"])

DG.BAND(88, 952, 1182, 344, S["band1"], "#f0eade")
DG.BAND(88, 1308, 1182, 630, S["band2"], "#e6eef0")

# EN is the master switch, and it is first for a reason: with ALARM_ENABLED
# false -- which is the shipped default -- alarmUpdate() returns before it
# touches anything at all, so none of the state below is even kept up to date.
A = DG.N("A", "term", SP, 160, 470, 56, S["n_A"], 17)
EN = DG.N("EN", "dec", SP, 300, 490, 96, S["n_EN"], 17)
B = DG.N("B", "dec", SP, 456, 490, 110, S["n_B"])
Cc = DG.N("C", "dec", SP, 612, 490, 102, S["n_C"], 17)
D = DG.N("D", "dec", SP, 768, 510, 114, S["n_D"])
Ee = DG.N("E", "proc", SP, 898, 450, 54, S["n_E"])
F = DG.N("F", "dec", SP, 1036, 530, 116, S["n_F"])
G = DG.N("G", "dec", SP, 1206, 560, 126, S["n_G"])
H = DG.N("H", "dec", SP, 1382, 560, 126, S["n_H"], 14)
Ii = DG.N("I", "dec", SP, 1540, 500, 106, S["n_I"], 16)
J = DG.N("J", "dec", SP, 1692, 500, 106, S["n_J"], 16)
Ll = DG.N("L", "dec", SP, 1850, 540, 116, S["n_L"])
R = DG.N("RET", "term", SP, 2006, 470, 56, S["n_RET"], 17)

X0 = DG.N("X0", "stop", RC, 300, 310, 90, S["n_X0"], 13)
X1 = DG.N("X1", "stop", RC, 456, 310, 74, S["n_X1"], 14)
X2 = DG.N("X2", "stop", RC, 612, 310, 90, S["n_X2"], 13)
X3 = DG.N("X3", "stop", RC, 768, 310, 90, S["n_X3"], 13)
LA = DG.N("LA", "fire", RC, 1036, 310, 74, S["n_LA"], 14)
WA = DG.N("WA", "warn", RC, 1206, 310, 82, S["n_WA"], 13)
CP = DG.N("CP", "proc", RC, 1692, 310, 74, S["n_CP"], 13)
L2 = DG.N("L2", "fire", RC, 1850, 310, 74, S["n_L2"], 14)

for a, b in [(A, EN), (EN, B), (B, Cc), (Cc, D), (D, Ee), (Ee, F), (F, G)]:
    DG.E([a.B(), b.T()])
for a, b in [(H, Ii), (Ii, J), (J, Ll)]:
    DG.E([a.B(), b.T()])
DG.E([Ll.B(), R.T()])

DG.E([EN.R(), X0.L()], NO, 6, -12)
DG.E([B.R(), X1.L()], YES, 6, -12)
DG.E([Cc.R(), X2.L()], YES, 6, -12)
DG.E([D.R(), X3.L()], NO, 6, -12)
DG.E([F.R(), LA.L()], YES, 6, -12)
DG.E([G.R(), WA.L()], YES, 6, -12)
DG.E([J.R(), CP.L()], NO, 6, -12)
DG.E([Ll.R(), L2.L()], YES, 6, -12)

# One label per downward spine branch, in node order: EN B C D F G H I J.
# J's is YES and not NO: the sideways branch out of J is the one that means
# "no reference yet, go and capture one", so the branch that carries on down
# to the movement comparison is the case where a reference already exists.
for y, lab in [(366, YES), (522, NO), (678, NO), (832, YES), (1104, NO),
               (1284, NO), (1476, YES), (1606, YES), (1758, YES)]:
    DG.TX(SP + 14, y, lab, 14, C["muted"])

MERGE = 1296
DG.E([LA.R(), (ROUT, 1036), (ROUT, MERGE), (SP, MERGE), (SP, H.T()[1])])
DG.E([WA.B(), (RC, MERGE), (SP, MERGE), (SP, H.T()[1])])
DG.E([G.B(), (SP, H.T()[1])])

YR = 2006
DG.E([H.L(), (RAIL, 1382), (RAIL, YR), R.L()], NO, -40, -12)
DG.E([Ii.L(), (RAIL, 1540)], NO, -40, -12)
DG.E([Ll.L(), (RAIL, 1850)], NO, -40, -12)
DG.E([CP.B(), (RC, 1758), (ROUT, 1758), (ROUT, YR), R.R()])
DG.E([L2.B(), (RC, YR), R.R()])

# ===================== SIDEBAR =====================
SX, SW = 1330, 600

DG.PANEL(SX, 130, SW, 272, S["p1"])
for i, (l, strong) in enumerate(S["p1lines"]):
    DG.TX(SX + 26, 200 + i * 22, l, 14, C["ink"] if strong else C["muted"])

# PB0A and PB0B are the two blanket interlocks from config.h section 7. They
# are drawn here, ahead of everything, because they gate the OUTPUT rather than
# either path into it -- so they apply to the alarm exactly as they apply to
# the arm/fire switches, and neither the main column above nor the switches can
# reach the pin without passing them first.
DG.PANEL(SX, 424, SW, 666, S["p2"])
# PB1's "anything asking" has two possible askers, and only one of them is
# drawn on this sheet. The other -- the arm/fire switches -- has its own
# diagram, and this is the line that says so.
DG.TX(SX + 26, 1076, S["p2note"], 13, C["muted"])
PB0A = DG.N("PB0A", "dec", SX + 165, 530, 300, 80, S["n_PB0A"], 14)
PB0B = DG.N("PB0B", "dec", SX + 165, 652, 300, 80, S["n_PB0B"], 14)
PB1 = DG.N("PB1", "dec", SX + 165, 774, 300, 80, S["n_PB1"], 14)
PB2 = DG.N("PB2", "dec", SX + 165, 896, 300, 84, S["n_PB2"], 14)
PB3 = DG.N("PB3", "term", SX + 165, 1020, 290, 58, S["n_PB3"], 14)
PLK = DG.N("PLK", "stop", SX + 478, 530, 210, 52, S["n_PLK"], 13)
PLB = DG.N("PLB", "stop", SX + 478, 652, 210, 48, S["n_PLB"], 15)
PN1 = DG.N("PN1", "stop", SX + 478, 774, 210, 48, S["n_PN1"], 15)
PN2 = DG.N("PN2", "fire", SX + 478, 896, 210, 48, S["n_PN2"], 15)
DG.E([PB0A.R(), PLK.L()], YES, 20, -8)
DG.E([PB0B.R(), PLB.L()], YES, 20, -8)
DG.E([PB1.R(), PN1.L()], NO, 20, -8)
DG.E([PB2.R(), PN2.L()], NO, 20, -8)
DG.E([PB0A.B(), PB0B.T()], NO, 10, 22)
DG.E([PB0B.B(), PB1.T()], NO, 10, 22)
DG.E([PB1.B(), PB2.T()], YES, 10, 22)
DG.E([PB2.B(), PB3.T()], YES, 10, 22)

DG.PANEL(SX, 1096, SW, 424, S["p3"])
for i, (t, d, strong) in enumerate(S["p3rows"]):
    y = 1168 + i * 42
    DG.TX(SX + 26, y, t, 14, C["ink"], weight="600", font=MONO)
    DG.TX(SX + 172, y, d, S.get("fs_p3v", 14), C["ink"] if strong else C["muted"],
       weight="600" if strong else "400")
for i, l in enumerate(S["p3foot"]):
    DG.TX(SX + 26, 1464 + i * 22, l, 14, C["ink"])

DG.PANEL(SX, 1544, SW, 176, S["p4"])
for i, (k, lab) in enumerate(zip(["term", "proc", "dec", "stop", "fire", "warn"], S["legend"])):
    lx = SX + 34 + (i % 2) * 292
    ly = 1618 + (i // 2) * 40
    DG.LEGEND(lx, ly, k)
    DG.TX(lx + 60, ly + 5, lab, 14, C["ink"])

# Which band each grouped node must sit inside; checked by the library.
BAND_MEMBERS = {"F": 0, "G": 0, "LA": 0, "WA": 0,
                "H": 1, "I": 1, "J": 1, "L": 1, "CP": 1, "L2": 1}

DG.finish(OUT, SX, BAND_MEMBERS)
