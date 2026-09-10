# -*- coding: utf-8 -*-
"""Generates the alarm flowchart SVG.

    python tools/gen_alarm_flowchart.py alarm-flowchart.svg [en|ru|plain|plain-ru]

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
import io
import sys

FONT = "Segoe UI, Helvetica Neue, Arial, sans-serif"
MONO = "Consolas, Menlo, monospace"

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
    "n_B": [u"Within ALARM_BOOT_DELAY_MS", u"of power-up?     10 min"],
    "n_C": [u"Link up?"],
    "n_D": [u"QUALIFIED?", u"5 min of link time earned"],
    "n_E": [u"downMs = time since link last up"],
    "n_F": [u"downMs ≥ ALARM_SIGNAL_LOST_MS?", u"30 min"],
    "n_G": [u"Not latched, and inside the", u"final ALARM_WARNING_MS?   10 s"],
    "n_H": [u"downMs ≥ ALARM_MOTION_ARM_DELAY_MS?", u"60 s — let the car settle first"],
    "n_I": [u"MPU6050 readings usable?"],
    "n_J": [u"Reference pose captured?"],
    "n_L": [u"Any axis moved more than", u"ALARM_MOVEMENT_DEG?    30°"],
    "n_RET": [u"return  —  latched?"],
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
    "n_PB1": [u"Anything asking", u"for the output?"],
    "n_PB2": [u"Held HIGH for 30 s", u"already?"],
    "n_PB3": [u"pin LOW · re-arm", u"countdown restarts"],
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
    "n_B": [u"Прошло менее ALARM_BOOT_DELAY_MS", u"с момента включения?     10 мин"],
    "n_C": [u"Связь есть?"],
    "n_D": [u"QUALIFIED?", u"набрано 5 мин связи"],
    "n_E": [u"downMs = время с последней связи"],
    "n_F": [u"downMs ≥ ALARM_SIGNAL_LOST_MS?", u"30 мин"],
    "n_G": [u"Не защёлкнуто, и идут последние", u"ALARM_WARNING_MS?   10 с"],
    "n_H": [u"downMs ≥ ALARM_MOTION_ARM_DELAY_MS?", u"60 с — дать машине успокоиться"],
    "n_I": [u"Данные MPU6050 пригодны?"],
    "n_J": [u"Опорное положение снято?"],
    "n_L": [u"Любая ось отклонилась больше", u"ALARM_MOVEMENT_DEG?    30°"],
    "n_RET": [u"возврат  —  защёлкнуто?"],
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
    "n_PB1": [u"Кто-нибудь запрашивает", u"выход?"],
    "n_PB2": [u"Уже держится 30 с", u"во включённом?"],
    "n_PB3": [u"вывод LOW · перевзвод", u"отсчёт начинается заново"],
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
    "n_PB1": [u"Is anything asking", u"for the output?"],
    "n_PB2": [u"Has it been on for", u"30 seconds already?"],
    "n_PB3": [u"output off · re-arms", u"countdown starts again"],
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
    "n_PB1": [u"Кто-нибудь просит", u"включить выход?"],
    "n_PB2": [u"Он уже включён", u"30 секунд?"],
    "n_PB3": [u"выход выключен · перевзвод", u"отсчёт начинается заново"],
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

C = dict(
    bg="#f7f7f5", ink="#16110c", muted="#6b625a", line="#4a423b",
    term="#2f2a24", termtx="#ffffff",
    proc="#e6edf5", procst="#5b7ea6",
    dec="#fdf0d5", decst="#c2913c",
    stop="#e2ece2", stopst="#6f9070",
    fire="#f8dbd6", firest="#b04b3a",
    warn="#fbe4c4", warnst="#c9822f",
    panel="#ffffff", panelst="#dcd6ce",
)

OUT = sys.argv[1]
LANG = sys.argv[2] if len(sys.argv) > 2 else "en"
S = STRINGS[LANG]

nodes, edges, texts, panels, legend, bands = [], [], [], [], [], []
PROBLEMS = []


def esc(t):
    return t.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def tw(s, fs):
    return len(s) * fs * 0.545


def BAND(x, y, w, h, title, fill):
    """A tinted region behind a group of blocks. Without these the single
    top-to-bottom column reads as one sequence, which makes the movement watch
    look as though it only starts once the signal-loss countdown has expired.
    It does not: both groups are evaluated on every pass."""
    bands.append((x, y, w, h, title, fill))


class N(object):
    def __init__(self, nid, kind, cx, cy, w, h, lines, fs=15):
        w = S.get("w_" + nid, w)
        fs = S.get("fs_" + nid, fs)
        self.id, self.kind = nid, kind
        self.cx, self.cy, self.w, self.h = cx, cy, w, h
        self.lines, self.fs = lines, fs
        nodes.append(self)
        avail = w * 0.58 if kind == "dec" else w - 28
        for L in lines:
            if tw(L, fs) > avail:
                PROBLEMS.append("TEXT OVERFLOW %s: %r needs %.0f, has %.0f (set w_%s)"
                                % (nid, L, tw(L, fs), avail, nid))

    def box(self):
        return (self.cx - self.w / 2.0, self.cy - self.h / 2.0,
                self.cx + self.w / 2.0, self.cy + self.h / 2.0)

    def T(self):
        return (self.cx, self.cy - self.h / 2.0)

    def B(self):
        return (self.cx, self.cy + self.h / 2.0)

    def L(self):
        return (self.cx - self.w / 2.0, self.cy)

    def R(self):
        return (self.cx + self.w / 2.0, self.cy)


def E(pts, label=None, lx=0, ly=0):
    edges.append((pts, label, lx, ly))


def TX(x, y, s, fs=15, fill=None, anchor="start", weight="400", font=FONT):
    texts.append((x, y, s, fs, fill or C["ink"], anchor, weight, font))


def PANEL(x, y, w, h, title):
    panels.append((x, y, w, h, title))


YES, NO = S["yes"], S["no"]

# ===================== MAIN COLUMN =====================
# RC sits far enough right of the widest diamond to leave room for a label.
SP, RC, RAIL, ROUT = 560, 1045, 120, 1250

TX(60, 66, S["title"], 31, C["ink"], weight="600")
# The subtitle is monospaced where it names a source file, and proportional
# where it is a plain sentence -- mono on prose reads as a code fragment.
TX(60, 96, S["sub"], 16, C["muted"], font=MONO if S.get("sub_mono", True) else FONT)
TX(60, 122, S["note"], 16, C["ink"])

BAND(88, 796, 1182, 344, S["band1"], "#f0eade")
BAND(88, 1152, 1182, 630, S["band2"], "#e6eef0")

A = N("A", "term", SP, 160, 470, 56, S["n_A"], 17)
B = N("B", "dec", SP, 300, 490, 110, S["n_B"])
Cc = N("C", "dec", SP, 456, 490, 102, S["n_C"], 17)
D = N("D", "dec", SP, 612, 510, 114, S["n_D"])
Ee = N("E", "proc", SP, 742, 450, 54, S["n_E"])
F = N("F", "dec", SP, 880, 530, 116, S["n_F"])
G = N("G", "dec", SP, 1050, 560, 126, S["n_G"])
H = N("H", "dec", SP, 1226, 560, 126, S["n_H"], 14)
Ii = N("I", "dec", SP, 1384, 500, 106, S["n_I"], 16)
J = N("J", "dec", SP, 1536, 500, 106, S["n_J"], 16)
Ll = N("L", "dec", SP, 1694, 540, 116, S["n_L"])
R = N("RET", "term", SP, 1850, 470, 56, S["n_RET"], 17)

X1 = N("X1", "stop", RC, 300, 310, 74, S["n_X1"], 14)
X2 = N("X2", "stop", RC, 456, 310, 90, S["n_X2"], 13)
X3 = N("X3", "stop", RC, 612, 310, 90, S["n_X3"], 13)
LA = N("LA", "fire", RC, 880, 310, 74, S["n_LA"], 14)
WA = N("WA", "warn", RC, 1050, 310, 82, S["n_WA"], 13)
CP = N("CP", "proc", RC, 1536, 310, 74, S["n_CP"], 13)
L2 = N("L2", "fire", RC, 1694, 310, 74, S["n_L2"], 14)

for a, b in [(A, B), (B, Cc), (Cc, D), (D, Ee), (Ee, F), (F, G)]:
    E([a.B(), b.T()])
for a, b in [(H, Ii), (Ii, J), (J, Ll)]:
    E([a.B(), b.T()])
E([Ll.B(), R.T()])

E([B.R(), X1.L()], YES, 6, -12)
E([Cc.R(), X2.L()], YES, 6, -12)
E([D.R(), X3.L()], NO, 6, -12)
E([F.R(), LA.L()], YES, 6, -12)
E([G.R(), WA.L()], YES, 6, -12)
E([J.R(), CP.L()], NO, 6, -12)
E([Ll.R(), L2.L()], YES, 6, -12)

# One label per downward spine branch, in node order: B C D F G H I J.
# J's is YES and not NO: the sideways branch out of J is the one that means
# "no reference yet, go and capture one", so the branch that carries on down
# to the movement comparison is the case where a reference already exists.
for y, lab in [(366, NO), (522, NO), (676, YES), (948, NO),
               (1128, NO), (1320, YES), (1450, YES), (1602, YES)]:
    TX(SP + 14, y, lab, 14, C["muted"])

MERGE = 1140
E([LA.R(), (ROUT, 880), (ROUT, MERGE), (SP, MERGE), (SP, H.T()[1])])
E([WA.B(), (RC, MERGE), (SP, MERGE), (SP, H.T()[1])])
E([G.B(), (SP, H.T()[1])])

YR = 1850
E([H.L(), (RAIL, 1226), (RAIL, YR), R.L()], NO, -40, -12)
E([Ii.L(), (RAIL, 1384)], NO, -40, -12)
E([Ll.L(), (RAIL, 1694)], NO, -40, -12)
E([CP.B(), (RC, 1602), (ROUT, 1602), (ROUT, YR), R.R()])
E([L2.B(), (RC, YR), R.R()])

# ===================== SIDEBAR =====================
SX, SW = 1330, 600

PANEL(SX, 130, SW, 272, S["p1"])
for i, (l, strong) in enumerate(S["p1lines"]):
    TX(SX + 26, 200 + i * 22, l, 14, C["ink"] if strong else C["muted"])

PANEL(SX, 424, SW, 404, S["p2"])
PB1 = N("PB1", "dec", SX + 160, 530, 280, 80, S["n_PB1"], 14)
PB2 = N("PB2", "dec", SX + 160, 652, 280, 84, S["n_PB2"], 14)
PB3 = N("PB3", "term", SX + 160, 776, 290, 58, S["n_PB3"], 14)
PN1 = N("PN1", "stop", SX + 480, 530, 170, 48, S["n_PN1"], 15)
PN2 = N("PN2", "fire", SX + 480, 652, 170, 48, S["n_PN2"], 15)
E([PB1.R(), PN1.L()], NO, 34, -8)
E([PB2.R(), PN2.L()], NO, 34, -8)
E([PB1.B(), PB2.T()], YES, 10, 22)
E([PB2.B(), PB3.T()], YES, 10, 22)

PANEL(SX, 852, SW, 424, S["p3"])
for i, (t, d, strong) in enumerate(S["p3rows"]):
    y = 924 + i * 42
    TX(SX + 26, y, t, 14, C["ink"], weight="600", font=MONO)
    TX(SX + 172, y, d, S.get("fs_p3v", 14), C["ink"] if strong else C["muted"],
       weight="600" if strong else "400")
for i, l in enumerate(S["p3foot"]):
    TX(SX + 26, 1220 + i * 22, l, 14, C["ink"])

PANEL(SX, 1300, SW, 176, S["p4"])
for i, (k, lab) in enumerate(zip(["term", "proc", "dec", "stop", "fire", "warn"], S["legend"])):
    lx = SX + 34 + (i % 2) * 292
    ly = 1374 + (i // 2) * 40
    legend.append((lx, ly, k))
    TX(lx + 60, ly + 5, lab, 14, C["ink"])

# ===================== EMIT =====================
W, HT = 1990, 1950
o = []
o.append('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">'
         % (W, HT, W, HT))
o.append('<defs><marker id="ar" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" '
         'markerHeight="7" orient="auto-start-reverse">'
         '<path d="M0,0 L10,5 L0,10 z" fill="%s"/></marker></defs>' % C["line"])
o.append('<rect width="%d" height="%d" fill="%s"/>' % (W, HT, C["bg"]))

for (bx, by, bw, bh, bt, bf) in bands:
    o.append('<rect x="%d" y="%d" width="%d" height="%d" rx="18" fill="%s"/>' % (bx, by, bw, bh, bf))
    o.append('<text x="%d" y="%d" font-size="16" font-weight="700" fill="%s" '
             'font-family="%s" letter-spacing="1.2">%s</text>'
             % (bx + 18, by + 30, C["muted"], FONT, esc(bt)))

for (px, py, pw, ph, pt) in panels:
    o.append('<rect x="%d" y="%d" width="%d" height="%d" rx="14" fill="%s" stroke="%s"/>'
             % (px, py, pw, ph, C["panel"], C["panelst"]))
    o.append('<text x="%d" y="%d" font-size="17" font-weight="600" fill="%s" font-family="%s">%s</text>'
             % (px + 26, py + 38, C["ink"], FONT, esc(pt)))

FILL = {"term": (C["term"], C["term"], C["termtx"]),
        "proc": (C["proc"], C["procst"], C["ink"]),
        "dec": (C["dec"], C["decst"], C["ink"]),
        "stop": (C["stop"], C["stopst"], C["ink"]),
        "fire": (C["fire"], C["firest"], C["ink"]),
        "warn": (C["warn"], C["warnst"], C["ink"])}

for n in nodes:
    f, s, tc = FILL[n.kind]
    x0, y0, x1, y1 = n.box()
    if n.kind == "dec":
        o.append('<polygon points="%.0f,%.0f %.0f,%.0f %.0f,%.0f %.0f,%.0f" fill="%s" '
                 'stroke="%s" stroke-width="2"/>'
                 % (n.cx, y0, x1, n.cy, n.cx, y1, x0, n.cy, f, s))
    else:
        rx = n.h / 2.0 if n.kind == "term" else 10
        o.append('<rect x="%.0f" y="%.0f" width="%.0f" height="%.0f" rx="%.0f" fill="%s" '
                 'stroke="%s" stroke-width="2"/>' % (x0, y0, n.w, n.h, rx, f, s))
    k = len(n.lines)
    for i, L in enumerate(n.lines):
        y = n.cy + (i - (k - 1) / 2.0) * (n.fs + 5) + n.fs * 0.35
        wt = "600" if (i == 0 and n.kind in ("fire", "warn", "term")) else "400"
        o.append('<text x="%.0f" y="%.0f" font-size="%d" fill="%s" text-anchor="middle" '
                 'font-weight="%s" font-family="%s">%s</text>'
                 % (n.cx, y, n.fs, tc, wt, FONT, esc(L)))

for x, y, k in legend:
    f, s, _ = FILL[k]
    o.append('<rect x="%d" y="%d" width="46" height="24" rx="9" fill="%s" stroke="%s" '
             'stroke-width="2"/>' % (x, y - 14, f, s))

for pts, lab, lx, ly in edges:
    d = "M " + " L ".join("%.0f,%.0f" % (p[0], p[1]) for p in pts)
    o.append('<path d="%s" fill="none" stroke="%s" stroke-width="2.2" marker-end="url(#ar)"/>'
             % (d, C["line"]))
    if lab:
        o.append('<text x="%.0f" y="%.0f" font-size="14" fill="%s" font-family="%s">%s</text>'
                 % (pts[0][0] + lx, pts[0][1] + ly, C["muted"], FONT, esc(lab)))

for x, y, s, fs, fill, anc, wt, fnt in texts:
    o.append('<text x="%.0f" y="%.0f" font-size="%d" fill="%s" text-anchor="%s" font-weight="%s" '
             'font-family="%s">%s</text>' % (x, y, fs, fill, anc, wt, fnt, esc(s)))
o.append('</svg>')

# ===================== SELF-CHECKS =====================
for i in range(len(nodes)):
    for j in range(i + 1, len(nodes)):
        a, b = nodes[i].box(), nodes[j].box()
        if a[0] < b[2] - 4 and b[0] < a[2] - 4 and a[1] < b[3] - 4 and b[1] < a[3] - 4:
            PROBLEMS.append("OVERLAP %s / %s" % (nodes[i].id, nodes[j].id))


def hits(n, r):
    """Does rect r (x0,y0,x1,y1) touch the drawn area of node n?

    A diamond is modelled properly rather than by its bounding box: at a
    vertical distance dy from the centre its half-width is a*(1 - dy/b), so a
    caption can sit level with a diamond's tip and clear it, while the same
    caption a little lower would run underneath the sloping edge. An inset
    bounding box got this wrong in both directions.
    """
    cx, cy, a, b = n.cx, n.cy, n.w / 2.0, n.h / 2.0
    if r[1] > cy + b or r[3] < cy - b:
        return False
    if r[1] <= cy <= r[3]:
        dy = 0.0
    else:
        dy = min(abs(r[1] - cy), abs(r[3] - cy))
    half = a * (1.0 - dy / b) if n.kind == "dec" else a
    return r[0] < cx + half and cx - half < r[2]


def on_boundary(p, b, tol=5):
    """True only if p sits ON an edge of b -- a point deep inside does not
    count, which is what lets the crossing test see a connector that
    terminates inside a block rather than against it."""
    x, y = p
    x0, y0, x1, y1 = b
    if not (x0 - tol <= x <= x1 + tol and y0 - tol <= y <= y1 + tol):
        return False
    return (abs(x - x0) <= tol or abs(x - x1) <= tol
            or abs(y - y0) <= tol or abs(y - y1) <= tol)


for pts, lab, lx, ly in edges:
    for i in range(len(pts) - 1):
        p, q = pts[i], pts[i + 1]
        if p[0] != q[0] and p[1] != q[1]:
            PROBLEMS.append("NON-ORTHOGONAL segment %s -> %s" % (p, q))
        for n in nodes:
            b = n.box()
            bx0, by0, bx1, by1 = b[0] + 8, b[1] + 8, b[2] - 8, b[3] - 8
            if bx1 <= bx0 or by1 <= by0:
                continue
            if p[0] == q[0]:
                hit = bx0 < p[0] < bx1 and min(p[1], q[1]) < by1 and max(p[1], q[1]) > by0
            elif p[1] == q[1]:
                hit = by0 < p[1] < by1 and min(p[0], q[0]) < bx1 and max(p[0], q[0]) > bx0
            else:
                hit = False
            if hit and not (on_boundary(p, b) or on_boundary(q, b)):
                PROBLEMS.append("LINE THROUGH %s: %s -> %s" % (n.id, p, q))

for pts, lab, lx, ly in edges:
    if not lab:
        continue
    px, py = pts[0][0] + lx, pts[0][1] + ly
    lb = (px, py - 13, px + tw(lab, 14), py + 4)
    for n in nodes:
        if hits(n, lb):
            PROBLEMS.append("LABEL %r sits on %s" % (lab, n.id))

for (tx, ty, ts, tfs, _f, _a, _w, _fn) in texts:
    if not ts.strip():
        continue
    # A line belongs to the last panel that starts above it -- matching on the
    # x range alone put every sidebar line in all four panels at once.
    owner = None
    for p in panels:
        if p[0] <= tx <= p[0] + p[2] and p[1] <= ty:
            if owner is None or p[1] > owner[1]:
                owner = p
    if owner is None:
        if tx + tw(ts, tfs) > SX - 20:
            PROBLEMS.append("HEADER text %r runs into the sidebar" % ts[:40])
        continue
    px, py, pw, ph, pt = owner
    if ty > py + ph - 8:
        PROBLEMS.append("PANEL %r: text %r sits %.0fpx below the panel"
                        % (pt[:24], ts[:34], ty - (py + ph)))
    if tx + tw(ts, tfs) > px + pw - 12:
        PROBLEMS.append("PANEL %r: text %r overruns the right edge" % (pt[:24], ts[:34]))

BAND_MEMBERS = {"F": 0, "G": 0, "LA": 0, "WA": 0,
                "H": 1, "I": 1, "J": 1, "L": 1, "CP": 1, "L2": 1}
by_id = dict((n.id, n) for n in nodes)
for bi, (bx, by, bw, bh, bt, bf) in enumerate(bands):
    for mid, want in BAND_MEMBERS.items():
        if want != bi:
            continue
        b = by_id[mid].box()
        if not (bx <= b[0] and b[2] <= bx + bw and by <= b[1] and b[3] <= by + bh):
            PROBLEMS.append("BAND %r does not contain %s" % (bt[:24], mid))
    tb = (bx + 18, by + 16, bx + 18 + tw(bt, 16) * 1.08, by + 36)
    for n in nodes:
        if hits(n, tb):
            PROBLEMS.append("BAND title %r sits on %s" % (bt[:24], n.id))

mx = max(n.box()[2] for n in nodes)
my = max(n.box()[3] for n in nodes)
if mx > W - 20 or my > HT - 20:
    PROBLEMS.append("content %.0fx%.0f exceeds canvas %dx%d" % (mx, my, W, HT))

for p in PROBLEMS:
    print("  !! " + p)
print("lang=%s nodes=%d edges=%d panels=%d  extent=%.0fx%.0f  canvas=%dx%d  problems=%d"
      % (LANG, len(nodes), len(edges), len(panels), mx, my, W, HT, len(PROBLEMS)))
io.open(OUT, "w", encoding="utf-8").write("\n".join(o))
if PROBLEMS:
    sys.exit(1)
