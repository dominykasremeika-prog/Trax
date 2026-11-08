# -*- coding: utf-8 -*-
"""Generates the armed-trigger flowchart SVG: how the arm and fire switches on
the transmitter reach the trigger output, over the RC link.

    python tools/gen_trigger_flowchart.py DOCUMENTATION/trigger-flowchart.svg [en|ru|plain|plain-ru]

This is the companion to gen_alarm_flowchart.py. That sheet draws the ONE
asker of the output that does not need the transmitter -- the unattended
alarm. This one draws the other: the arm switch and the fire switch, read
over CRSF, and every gate between a flipped switch and the pin. The two share
the "What reaches the output pin" panel on the right, drawn identically on
both, because it is the same code: triggerOutputPermitted() and
triggerDrivePin() sit between EVERY request and the pin, whichever path made
it.

Unlike the alarm sheet, every number on this one is read out of
include/config.h at build time and formatted into the text, so a changed
threshold or timer shows up here without anyone editing a string. The four
registers (en / ru / plain / plain-ru) share one geometry and one set of
checks, exactly as the alarm sheet's do -- see the docstring there for what
the registers are for.

The three arming gates (E, G, H) are the arm-state machine linearised. That is
exact, not a simplification: ARMED holds if and only if safe-start has been
passed since the link came up AND the arm channel has read firmly ON without
a break for TRIGGER_CONFIRM_MS -- the two timestamps trigger.cpp keeps are
precisely those two facts. Drawing them as three questions asked in turn on
every pass is the same predicate, in the order a person works the switch.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from flowchart_lib import Diagram, C, FONT, MONO, read_config, fmt_ms, fmt_clock  # noqa: E402

OUT = sys.argv[1]
LANG = sys.argv[2] if len(sys.argv) > 2 else "en"
RU = LANG.endswith("ru")
L = "ru" if RU else "en"

# ======================= VALUES FROM config.h =======================
V = read_config()


def _pol(which):
    """(ON threshold, OFF threshold) as text, honouring the switch's polarity."""
    hi, lo = V["TRIGGER_SWITCH_HIGH_THRESHOLD_US"], V["TRIGGER_SWITCH_LOW_THRESHOLD_US"]
    us = u"мкс" if RU else u"µs"
    active_high = (V["TRIGGER_%s_POLARITY" % which] == "spActiveHigh")
    on = (u"≥ %d %s" % (hi, us)) if active_high else (u"≤ %d %s" % (lo, us))
    off = (u"≤ %d %s" % (lo, us)) if active_high else (u"≥ %d %s" % (hi, us))
    return on, off


ARM_ON, ARM_OFF = _pol("ARM")
FIRE_ON, FIRE_OFF = _pol("FIRE")
K = dict(
    ARM_CH=u"CH%d" % V["CH_TRIGGER_ARM"],
    FIRE_CH=u"CH%d" % V["CH_TRIGGER_FIRE"],
    ARM_ON=ARM_ON, ARM_OFF=ARM_OFF, FIRE_ON=FIRE_ON, FIRE_OFF=FIRE_OFF,
    HI=V["TRIGGER_SWITCH_HIGH_THRESHOLD_US"], LO=V["TRIGGER_SWITCH_LOW_THRESHOLD_US"],
    VMIN=V["TRIGGER_CHANNEL_VALID_MIN_US"], VMAX=V["TRIGGER_CHANNEL_VALID_MAX_US"],
    US=u"мкс" if RU else u"µs",
    CONF=fmt_ms(V["TRIGGER_CONFIRM_MS"], L),
    CONFL=fmt_ms(V["TRIGGER_CONFIRM_MS"], L, True),
    MAXH=fmt_ms(V["TRIGGER_MAX_HIGH_MS"], L),
    MAXHL=fmt_ms(V["TRIGGER_MAX_HIGH_MS"], L, True),
    ARMT=fmt_ms(V["ARM_TIMER"], L),
    ARMTL=fmt_ms(V["ARM_TIMER"], L, True),
    ARMTC=fmt_clock(V["ARM_TIMER"]),
    CHK=fmt_ms(V["ARM_TIMER_CHECK_MS"], L),
    CHKL=fmt_ms(V["ARM_TIMER_CHECK_MS"], L, True),
    AFTER=fmt_clock(V["ARM_TIMER"] + V["ARM_TIMER_CHECK_MS"]),
)

# ======================= STRINGS =======================
STRINGS = {}

STRINGS["en"] = {
    "title": u"Armed trigger — the arm and fire switches",
    "sub": u"src/trigger.cpp   triggerUpdate()  —  evaluated every loop() iteration",
    "note": u"Every gate below is re-tested on every pass. A link drop forgets everything "
            u"except the session lockout.",
    "yes": u"YES", "no": u"NO",

    "band1": u"SESSION LOCKOUT  —  two moments, either switch",
    "band2": u"ARMING  —  {ARM_CH}, the arm switch",
    "band3": u"FIRING  —  {FIRE_CH}, the fire switch",

    "n_A": [u"triggerUpdate()  —  every loop() pass"],
    "n_B": [u"Link up, and {ARM_CH} and {FIRE_CH}", u"both inside {VMIN}–{VMAX} {US}?"],
    "n_X1": [u"NOLINK — RC path reset to", u"SAFESTART, arm/fire timers", u"cleared. The alarm still asks →"],
    "n_C": [u"First usable frame since power-up,", u"and ARM or FIRE reads ON?"],
    "n_LK1": [u"LOCKOUT", u"pin dead until power cycle"],
    "n_D": [u"Inside the {CHK} after ARM_TIMER", u"({ARMT}) expired, and ARM or FIRE ON?"],
    "n_LK2": [u"LOCKOUT", u"pin dead until power cycle"],
    "n_E": [u"ARM seen OFF ({ARM_OFF}) for", u"TRIGGER_CONFIRM_MS since link-up?  {CONF}"],
    "n_X2": [u"SAFESTART — not armed.", u"ARM must be seen OFF first"],
    "n_G": [u"ARM firmly ON?", u"{ARM_ON}"],
    "n_X3": [u"DISARMED — instantly,", u"no delay on the way down"],
    "n_H": [u"…and has been, unbroken, for", u"TRIGGER_CONFIRM_MS?   {CONF}"],
    "n_X4": [u"confirming — pin LOW"],
    "n_I": [u"FIRE firmly ON ({FIRE_ON}), unbroken,", u"for TRIGGER_CONFIRM_MS?   {CONF}"],
    "n_X5": [u"ARMED, not firing", u"pin LOW"],
    "n_FIRE": [u"ASKING FOR THE OUTPUT", u"→ What reaches the output pin"],
    "n_RET": [u"next pass"],

    "p1": u"The two switches, as the firmware reads them",
    "p1lines": [
        (u"{ARM_CH}  arm    ON {ARM_ON}   OFF {ARM_OFF}", 1),
        (u"{FIRE_CH}  fire   ON {FIRE_ON}   OFF {FIRE_OFF}", 1),
        (u"Between the two thresholds is a dead band: neither", 0),
        (u"ON nor OFF. It disarms an armed switch, but never", 0),
        (u"satisfies SAFESTART and never latches a lockout.", 0),
        (u"Outside {VMIN}–{VMAX} {US} the channel is not data at all.", 0),
        (u"Console TRIG= reads, highest priority first: LOCKOUT,", 0),
        (u"NOLINK, FIRING, BOOTWAIT, SAFESTART, DISARMED, ARMED", 1),
    ],

    "p2": u"What reaches the output pin",
    "n_PB0A": [u"Session locked out?", u"a switch was found up"],
    "n_PB0B": [u"Less than ARM_TIMER", u"since power-up?  {ARMT}"],
    "n_PB1": [u"Anything asking", u"for the output?"],
    "n_PB2": [u"Held HIGH for {MAXH}", u"already?"],
    "n_PB3": [u"pin LOW · re-arm", u"until the request stops"],
    "n_PLK": [u"pin LOW", u"until power cycle"],
    "n_PLB": [u"pin LOW"],
    "n_PN1": [u"pin LOW"],
    "n_PN2": [u"pin HIGH"],
    "p2note": u"Asked by these switches, or by the unattended alarm (alarm-flowchart.png)",

    "p3": u"Timeline — a normal firing, from power-up",
    "p3rows": [(u"0:00", u"power-up: pin driven LOW before anything else", 0),
               (u"0:00 – {ARMTC}", u"BOOTWAIT: pin cannot go HIGH, whoever asks", 1),
               (u"1st frame", u"either switch ON → LOCKOUT for the session", 1),
               (u"{ARMTC}", u"ARM_TIMER out; {CHK} check: either ON → LOCKOUT", 1),
               (u"link up", u"SAFESTART until ARM is seen OFF for {CONF}", 0),
               (u"ARM on", u"ARMED {CONF} later", 0),
               (u"FIRE on", u"pin HIGH {CONF} later", 0),
               (u"+{MAXH}", u"pin drops; stays LOW until FIRE is released", 0)],
    "p3foot": [u"Drop the link at any point and the RC path resets to",
               u"SAFESTART. The lockout alone survives a reconnect."],

    "p4": u"What the shapes mean",
    "legend": [u"start / end", u"something happens", u"a question", u"not firing",
               u"output ON", u"locked out"],
}

STRINGS["ru"] = {
    "title": u"Триггер — тумблеры взвода и пуска",
    "sub": u"src/trigger.cpp   triggerUpdate()  —  на каждой итерации loop()",
    "note": u"Каждый вопрос ниже проверяется заново на каждом проходе. Обрыв связи забывает "
            u"всё, кроме блокировки сеанса.",
    "yes": u"ДА", "no": u"НЕТ",

    "band1": u"БЛОКИРОВКА СЕАНСА  —  два момента, любой тумблер",
    "band2": u"ВЗВОД  —  {ARM_CH}, тумблер взвода",
    "band3": u"ПУСК  —  {FIRE_CH}, тумблер пуска",

    "n_A": [u"triggerUpdate()  —  каждый проход loop()"],
    "n_B": [u"Связь есть, и {ARM_CH} и {FIRE_CH}", u"оба в пределах {VMIN}–{VMAX} {US}?"],
    "n_X1": [u"NOLINK — RC-путь сброшен в", u"SAFESTART, таймеры обнулены.", u"Тревога всё равно спросит →"],
    "n_C": [u"Первый пригодный кадр после", u"включения, и ARM или FIRE ВКЛ?"],
    "n_LK1": [u"LOCKOUT", u"вывод мёртв до передёргивания питания"],
    "n_D": [u"В течение {CHK} после истечения", u"ARM_TIMER ({ARMT}), и ARM или FIRE ВКЛ?"],
    "n_LK2": [u"LOCKOUT", u"вывод мёртв до передёргивания питания"],
    "n_E": [u"ARM был ВЫКЛ ({ARM_OFF}) в течение", u"TRIGGER_CONFIRM_MS после связи?  {CONF}"],
    "n_X2": [u"SAFESTART — не взведён.", u"ARM сначала должен быть ВЫКЛ"],
    "n_G": [u"ARM уверенно ВКЛ?", u"{ARM_ON}"],
    "n_X3": [u"DISARMED — мгновенно,", u"без задержки на снятие"],
    "n_H": [u"…и держится без перерыва", u"TRIGGER_CONFIRM_MS?   {CONF}"],
    "n_X4": [u"подтверждение — вывод LOW"],
    "n_I": [u"FIRE уверенно ВКЛ ({FIRE_ON}) без перерыва", u"в течение TRIGGER_CONFIRM_MS?  {CONF}"],
    "n_X5": [u"ARMED, но не стреляет", u"вывод LOW"],
    "n_FIRE": [u"ЗАПРОС ВЫХОДА", u"→ Что доходит до выходного вывода"],
    "n_RET": [u"следующий проход"],

    "p1": u"Два тумблера, как их читает прошивка",
    "p1lines": [
        (u"{ARM_CH}  взвод   ВКЛ {ARM_ON}   ВЫКЛ {ARM_OFF}", 1),
        (u"{FIRE_CH}  пуск    ВКЛ {FIRE_ON}   ВЫКЛ {FIRE_OFF}", 1),
        (u"Между порогами — мёртвая зона: ни ВКЛ, ни ВЫКЛ.", 0),
        (u"Она снимает взвод, но никогда не проходит", 0),
        (u"SAFESTART и никогда не ставит блокировку.", 0),
        (u"Вне {VMIN}–{VMAX} {US} канал вообще не данные.", 0),
        (u"Консоль TRIG= показывает, по старшинству: LOCKOUT,", 0),
        (u"NOLINK, FIRING, BOOTWAIT, SAFESTART, DISARMED, ARMED", 1),
    ],

    "p2": u"Что доходит до выходного вывода",
    "n_PB0A": [u"Сеанс заблокирован?", u"тумблер был поднят"],
    "n_PB0B": [u"Прошло менее ARM_TIMER", u"с включения?    {ARMT}"],
    "n_PB1": [u"Кто-нибудь запрашивает", u"выход?"],
    "n_PB2": [u"Уже держится {MAXH}", u"во включённом?"],
    "n_PB3": [u"вывод LOW · перевзвод", u"пока запрос не снят"],
    "n_PLK": [u"вывод LOW", u"до передёргивания питания"],
    "n_PLB": [u"вывод LOW"],
    "n_PN1": [u"вывод LOW"],
    "n_PN2": [u"вывод HIGH"],
    "p2note": u"Запрос идёт от этих тумблеров или от тревоги (alarm-flowchart-ru.png)",

    "p3": u"Хронология — обычный пуск с момента включения",
    "p3rows": [(u"0:00", u"включение: вывод сразу прижат к LOW", 0),
               (u"0:00 – {ARMTC}", u"BOOTWAIT: вывод не поднимется, кто бы ни просил", 1),
               (u"1-й кадр", u"любой тумблер ВКЛ → LOCKOUT на весь сеанс", 1),
               (u"{ARMTC}", u"ARM_TIMER истёк; {CHK} проверки: ВКЛ → LOCKOUT", 1),
               (u"связь", u"SAFESTART, пока ARM не будет ВЫКЛ {CONF}", 0),
               (u"ARM ВКЛ", u"ARMED через {CONF}", 0),
               (u"FIRE ВКЛ", u"вывод HIGH через {CONF}", 0),
               (u"+{MAXH}", u"вывод снят; LOW, пока FIRE не отпустят", 0)],
    "p3foot": [u"Обрыв связи в любой точке сбрасывает RC-путь в",
               u"SAFESTART. Переживает переподключение только блокировка."],

    "p4": u"Что означают фигуры",
    "legend": [u"начало / конец", u"что-то происходит", u"вопрос", u"не стреляет",
               u"выход ВКЛ", u"заблокировано"],

    "fs_p3v": 13,
    "fs_LK1": 13, "fs_LK2": 13,
}

STRINGS["plain"] = {
    "title": u"The trigger — how the two switches on the remote fire it",
    "sub": u"How the car decides that the output should come on",
    "sub_mono": False,
    "note": u"Every question below is asked again many times a second. Losing the remote "
            u"forgets everything except a lockout.",
    "yes": u"YES", "no": u"NO",

    "band1": u"LOCKOUT  —  two moments when a raised switch locks the car",
    "band2": u"ARMING  —  the first switch",
    "band3": u"FIRING  —  the second switch",

    "n_A": [u"Many times a second, the car checks:"],
    "n_B": [u"Is the remote connected, and are", u"both switches reading sensibly?"],
    "n_X1": [u"No remote — everything resets.", u"It has to be armed from scratch.", u"(The alarm may still fire →)"],
    "n_C": [u"Is this the first thing heard since", u"switch-on — and is a switch flipped on?"],
    "n_LK1": [u"LOCKED OUT", u"until the car is switched off and on"],
    "n_D": [u"Is it the {CHKL} right after the", u"{ARMTL} wait — and a switch flipped on?"],
    "n_LK2": [u"LOCKED OUT", u"until the car is switched off and on"],
    "n_E": [u"Has the arm switch been seen OFF", u"for {CONF} since connecting?"],
    "n_X2": [u"Not armed yet — the arm switch", u"must be seen off first"],
    "n_G": [u"Is the arm switch firmly ON?"],
    "n_X3": [u"Disarmed — instantly,", u"no delay on the way down"],
    "n_H": [u"…and has it been on,", u"without a break, for {CONF}?"],
    "n_X4": [u"still confirming — output off"],
    "n_I": [u"Is the fire switch firmly ON, and", u"has it been for {CONF} without a break?"],
    "n_X5": [u"Armed, not firing", u"output off"],
    "n_FIRE": [u"ASKING FOR THE OUTPUT", u"→ What actually reaches the output"],
    "n_RET": [u"check again"],

    "p1": u"The two switches",
    "p1lines": [
        (u"The first switch arms. The second fires. Both must", 1),
        (u"be flipped firmly on: a switch part-way is neither", 0),
        (u"on nor off. Part-way disarms, but never arms and", 0),
        (u"never locks the car out.", 0),
        (u"If the remote's signal for either switch is garbage,", 0),
        (u"the car treats it as no remote at all.", 0),
        (u"The output cannot come on unless BOTH switches are", 1),
        (u"on, in that order, each held for {CONF}.", 1),
    ],

    "p2": u"What actually reaches the output",
    "n_PB0A": [u"Was a switch found up", u"at switch-on or {ARMT}?"],
    "n_PB0B": [u"Has the car been on", u"less than {ARMTL}?"],
    "n_PB1": [u"Is anything asking", u"for the output?"],
    "n_PB2": [u"Has it been on for", u"{MAXHL} already?"],
    "n_PB3": [u"output off · re-arms", u"once nothing is asking"],
    "n_PLK": [u"output off", u"until switched off and on"],
    "n_PLB": [u"output off"],
    "n_PN1": [u"output off"],
    "n_PN2": [u"output on"],
    "p2note": u"By these switches, or by the alarm — see alarm-flowchart-plain.png",

    "p3": u"What a normal firing looks like, from switch-on",
    "p3rows": [(u"0:00", u"car switched on: output held off straight away", 0),
               (u"0:00 – {ARMTC}", u"waiting: the output cannot come on, whoever asks", 1),
               (u"first heard", u"a switch already on → locked out until restart", 1),
               (u"{ARMTC}", u"wait over; for {CHKL}, a switch on → locked out", 1),
               (u"remote on", u"not armed until the arm switch is seen off {CONF}", 0),
               (u"arm on", u"armed {CONF} later", 0),
               (u"fire on", u"output on {CONF} later", 0),
               (u"+{MAXH}", u"output drops; stays off until fire is released", 0)],
    "p3foot": [u"Lose the remote at any point and it all resets — the car",
               u"must be armed from scratch. Only a lockout survives."],

    "p4": u"What the shapes mean",
    "legend": [u"start / end", u"something happens", u"a question", u"not firing",
               u"output on", u"locked out"],

    "fs_p3v": 13,
}

STRINGS["plain-ru"] = {
    "title": u"Триггер — как его запускают два тумблера на пульте",
    "sub": u"Как машина решает, что выход должен включиться",
    "sub_mono": False,
    "note": u"Каждый вопрос ниже задаётся заново много раз в секунду. Потеря пульта забывает "
            u"всё, кроме блокировки.",
    "yes": u"ДА", "no": u"НЕТ",

    "band1": u"БЛОКИРОВКА  —  два момента, когда поднятый тумблер запирает машину",
    "band2": u"ВЗВОД  —  первый тумблер",
    "band3": u"ПУСК  —  второй тумблер",

    "n_A": [u"Много раз в секунду машина проверяет:"],
    "n_B": [u"Пульт на связи, и оба тумблера", u"читаются разумно?"],
    "n_X1": [u"Пульта нет — всё сбрасывается.", u"Взводить придётся заново.", u"(Тревога всё же может сработать →)"],
    "n_C": [u"Это первое, что машина услышала", u"после включения — и тумблер включён?"],
    "n_LK1": [u"ЗАБЛОКИРОВАНО", u"пока машину не выключат и не включат"],
    "n_D": [u"Это {CHKL} сразу после", u"ожидания {ARMTL} — и тумблер включён?"],
    "n_LK2": [u"ЗАБЛОКИРОВАНО", u"пока машину не выключат и не включат"],
    "n_E": [u"Тумблер взвода был ВЫКЛЮЧЕН", u"{CONF} после подключения?"],
    "n_X2": [u"Ещё не взведено — тумблер взвода", u"сначала должен быть выключен"],
    "n_G": [u"Тумблер взвода уверенно ВКЛЮЧЁН?"],
    "n_X3": [u"Снято с взвода — мгновенно,", u"без задержки"],
    "n_H": [u"…и включён без перерыва", u"уже {CONF}?"],
    "n_X4": [u"ещё подтверждается — выход выключен"],
    "n_I": [u"Тумблер пуска уверенно ВКЛЮЧЁН,", u"и уже {CONF} без перерыва?"],
    "n_X5": [u"Взведено, но не стреляет", u"выход выключен"],
    "n_FIRE": [u"ЗАПРОС ВЫХОДА", u"→ Что на самом деле доходит до выхода"],
    "n_RET": [u"проверить снова"],

    "p1": u"Два тумблера",
    "p1lines": [
        (u"Первый взводит. Второй стреляет. Оба должны быть", 1),
        (u"включены уверенно: тумблер на полпути — ни то, ни", 0),
        (u"другое. Полпути снимает взвод, но никогда не", 0),
        (u"взводит и не блокирует машину.", 0),
        (u"Если сигнал любого тумблера — мусор, машина", 0),
        (u"считает, что пульта нет вовсе.", 0),
        (u"Выход не включится, пока ОБА тумблера не будут", 1),
        (u"включены, именно в этом порядке, каждый {CONF}.", 1),
    ],

    "p2": u"Что на самом деле доходит до выхода",
    "n_PB0A": [u"Тумблер был поднят", u"при вкл. или на {ARMT}?"],
    "n_PB0B": [u"Машина включена", u"меньше {ARMTL} назад?"],
    "n_PB1": [u"Кто-нибудь просит", u"включить выход?"],
    "n_PB2": [u"Он уже включён", u"{MAXHL}?"],
    "n_PB3": [u"выход выключен · перевзвод", u"когда просить перестанут"],
    "n_PLK": [u"выход выключен", u"до выкл./вкл. машины"],
    "n_PLB": [u"выход выключен"],
    "n_PN1": [u"выход выключен"],
    "n_PN2": [u"выход включён"],
    "p2note": u"От этих тумблеров или от тревоги — см. alarm-flowchart-plain-ru.png",

    "p3": u"Как выглядит обычный пуск с момента включения",
    "p3rows": [(u"0:00", u"машину включили: выход сразу прижат", 0),
               (u"0:00 – {ARMTC}", u"ожидание: выход не включится, кто бы ни просил", 1),
               (u"1-й сигнал", u"тумблер уже включён → блокировка до перезапуска", 1),
               (u"{ARMTC}", u"ожидание кончилось; {CHKL}: тумблер вкл → блокировка", 1),
               (u"пульт", u"не взведено, пока взвод не будет выключен {CONF}", 0),
               (u"взвод вкл", u"взведено через {CONF}", 0),
               (u"пуск вкл", u"выход включён через {CONF}", 0),
               (u"+{MAXH}", u"выход снят; выключен, пока пуск не отпустят", 0)],
    "p3foot": [u"Потеряли пульт в любой момент — всё сбрасывается, взводить",
               u"придётся заново. Переживает это только блокировка."],

    "p4": u"Что означают фигуры",
    "legend": [u"начало / конец", u"что-то происходит", u"вопрос", u"не стреляет",
               u"выход включён", u"заблокировано"],

    "fs_p3v": 13,
}


def _fmt(x):
    """Apply the config.h values to every string in the STRINGS tree."""
    if isinstance(x, dict):
        return dict((k, _fmt(v)) for k, v in x.items())
    if isinstance(x, list):
        return [_fmt(v) for v in x]
    if isinstance(x, tuple):
        return tuple(_fmt(v) for v in x)
    if isinstance(x, type(u"")):
        return x.format(**K)
    return x


S = _fmt(STRINGS[LANG])

W, HT = 1990, 1830
DG = Diagram(S, LANG, W, HT)
YES, NO = S["yes"], S["no"]

# ===================== MAIN COLUMN =====================
# Same column positions as the alarm sheet, so the two read as a pair.
SP, RC = 560, 1060

DG.TX(60, 66, S["title"], 31, C["ink"], weight="600")
DG.TX(60, 96, S["sub"], 16, C["muted"], font=MONO if S.get("sub_mono", True) else FONT)
DG.TX(60, 122, S["note"], 16, C["ink"])

DG.BAND(88, 386, 1182, 340, S["band1"], "#f0e6e6")
DG.BAND(88, 746, 1182, 470, S["band2"], "#f0eade")
DG.BAND(88, 1236, 1182, 190, S["band3"], "#e6eef0")

A = DG.N("A", "term", SP, 160, 470, 56, S["n_A"], 17)
B = DG.N("B", "dec", SP, 300, 520, 110, S["n_B"])
Cc = DG.N("C", "dec", SP, 500, 560, 116, S["n_C"], 14)
D = DG.N("D", "dec", SP, 656, 580, 116, S["n_D"], 14)
Ee = DG.N("E", "dec", SP, 830, 580, 116, S["n_E"], 14)
G = DG.N("G", "dec", SP, 990, 470, 100, S["n_G"], 15)
H = DG.N("H", "dec", SP, 1140, 520, 106, S["n_H"], 14)
Ii = DG.N("I", "dec", SP, 1330, 600, 116, S["n_I"], 14)
FIRE = DG.N("FIRE", "fire", SP, 1500, 470, 66, S["n_FIRE"], 15)
R = DG.N("RET", "term", SP, 1620, 470, 56, S["n_RET"], 17)

X1 = DG.N("X1", "stop", RC, 300, 310, 90, S["n_X1"], 13)
LK1 = DG.N("LK1", "warn", RC, 500, 310, 74, S["n_LK1"], 14)
LK2 = DG.N("LK2", "warn", RC, 656, 310, 74, S["n_LK2"], 14)
X2 = DG.N("X2", "stop", RC, 830, 310, 74, S["n_X2"], 14)
X3 = DG.N("X3", "stop", RC, 990, 310, 74, S["n_X3"], 14)
X4 = DG.N("X4", "stop", RC, 1140, 310, 50, S["n_X4"], 14)
X5 = DG.N("X5", "stop", RC, 1330, 310, 74, S["n_X5"], 14)

for a, b in [(A, B), (B, Cc), (Cc, D), (D, Ee), (Ee, G), (G, H), (H, Ii), (Ii, FIRE), (FIRE, R)]:
    DG.E([a.B(), b.T()])

DG.E([B.R(), X1.L()], NO, 6, -12)
DG.E([Cc.R(), LK1.L()], YES, 6, -12)
DG.E([D.R(), LK2.L()], YES, 6, -12)
DG.E([Ee.R(), X2.L()], NO, 6, -12)
DG.E([G.R(), X3.L()], NO, 6, -12)
DG.E([H.R(), X4.L()], NO, 6, -12)
DG.E([Ii.R(), X5.L()], NO, 6, -12)

# One label per downward spine branch, in node order: B C D E G H I.
for y, lab in [(370, YES), (574, NO), (730, NO), (904, YES), (1056, YES),
               (1210, YES), (1404, YES)]:
    DG.TX(SP + 14, y, lab, 14, C["muted"])

# ===================== SIDEBAR =====================
SX, SW = 1330, 600

PANEL1_H = 272
DG.PANEL(SX, 130, SW, PANEL1_H, S["p1"])
for i, (l, strong) in enumerate(S["p1lines"]):
    DG.TX(SX + 26, 200 + i * 22, l, 14, C["ink"] if strong else C["muted"])

# The output stage, drawn exactly as on the alarm sheet: same gates, same
# positions. It is the same code -- triggerOutputPermitted() and
# triggerDrivePin() -- and a reader holding the two sheets side by side
# should see one panel, not two similar ones.
DG.PANEL(SX, 424, SW, 666, S["p2"])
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
DG.TX(SX + 26, 1076, S["p2note"], 13, C["muted"])

DG.PANEL(SX, 1114, SW, 470, S["p3"])
for i, (t, d, strong) in enumerate(S["p3rows"]):
    y = 1186 + i * 42
    DG.TX(SX + 26, y, t, 14, C["ink"], weight="600", font=MONO)
    DG.TX(SX + 172, y, d, S.get("fs_p3v", 14), C["ink"] if strong else C["muted"],
          weight="600" if strong else "400")
for i, l in enumerate(S["p3foot"]):
    DG.TX(SX + 26, 1528 + i * 22, l, 14, C["ink"])

DG.PANEL(SX, 1608, SW, 176, S["p4"])
for i, (k, lab) in enumerate(zip(["term", "proc", "dec", "stop", "fire", "warn"], S["legend"])):
    lx = SX + 34 + (i % 2) * 292
    ly = 1682 + (i // 2) * 40
    DG.LEGEND(lx, ly, k)
    DG.TX(lx + 60, ly + 5, lab, 14, C["ink"])

BAND_MEMBERS = {"C": 0, "D": 0, "LK1": 0, "LK2": 0,
                "E": 1, "G": 1, "H": 1, "X2": 1, "X3": 1, "X4": 1,
                "I": 2, "X5": 2}

DG.finish(OUT, SX, BAND_MEMBERS)
