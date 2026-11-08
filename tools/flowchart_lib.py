# -*- coding: utf-8 -*-
"""Shared drawing, emission and self-checks for the generated flowcharts.

gen_alarm_flowchart.py and gen_trigger_flowchart.py both build on this. The
drawing model is deliberately small -- hand-placed blocks, orthogonal
connectors, tinted bands and sidebar panels -- because the point of these
diagrams is a single readable spine, not auto-layout.

Everything a diagram script needs is on a Diagram: N/E/TX/PANEL/BAND/LEGEND
to draw, then finish() to emit the SVG, run the checks and report. The checks
are what keep four language/register variants of one geometry honest: text
that does not fit, blocks that overlap, connectors that cut through a block,
captions that land on one, and bands that no longer contain the nodes they
claim to group are all reported and fail the build.

read_config() pulls the timing and threshold constants out of include/config.h
so a diagram can print the values the firmware is actually built with, and so
one that hard-codes them can check they have not drifted.
"""
import io
import os
import re
import sys

FONT = "Segoe UI, Helvetica Neue, Arial, sans-serif"
MONO = "Consolas, Menlo, monospace"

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

FILL = {"term": (C["term"], C["term"], C["termtx"]),
        "proc": (C["proc"], C["procst"], C["ink"]),
        "dec": (C["dec"], C["decst"], C["ink"]),
        "stop": (C["stop"], C["stopst"], C["ink"]),
        "fire": (C["fire"], C["firest"], C["ink"]),
        "warn": (C["warn"], C["warnst"], C["ink"])}


def esc(t):
    return t.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def tw(s, fs):
    return len(s) * fs * 0.545


class Node(object):
    def __init__(self, diagram, nid, kind, cx, cy, w, h, lines, fs):
        S = diagram.S
        w = S.get("w_" + nid, w)
        fs = S.get("fs_" + nid, fs)
        self.id, self.kind = nid, kind
        self.cx, self.cy, self.w, self.h = cx, cy, w, h
        self.lines, self.fs = lines, fs
        avail = w * 0.58 if kind == "dec" else w - 28
        for L in lines:
            if tw(L, fs) > avail:
                diagram.PROBLEMS.append(
                    "TEXT OVERFLOW %s: %r needs %.0f, has %.0f (set w_%s)"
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


class Diagram(object):
    def __init__(self, S, lang, width, height):
        self.S, self.LANG, self.W, self.HT = S, lang, width, height
        self.nodes, self.edges, self.texts = [], [], []
        self.panels, self.legend, self.bands = [], [], []
        self.PROBLEMS = []

    # ---- drawing -------------------------------------------------------
    def N(self, nid, kind, cx, cy, w, h, lines, fs=15):
        n = Node(self, nid, kind, cx, cy, w, h, lines, fs)
        self.nodes.append(n)
        return n

    def E(self, pts, label=None, lx=0, ly=0):
        self.edges.append((pts, label, lx, ly))

    def TX(self, x, y, s, fs=15, fill=None, anchor="start", weight="400", font=FONT):
        self.texts.append((x, y, s, fs, fill or C["ink"], anchor, weight, font))

    def PANEL(self, x, y, w, h, title):
        self.panels.append((x, y, w, h, title))

    def BAND(self, x, y, w, h, title, fill):
        """A tinted region behind a group of blocks. Without these a single
        top-to-bottom column reads as one sequence, which makes a group that
        is evaluated in parallel look as though it only starts once the one
        above it has finished."""
        self.bands.append((x, y, w, h, title, fill))

    def LEGEND(self, x, y, kind):
        self.legend.append((x, y, kind))

    # ---- emission ------------------------------------------------------
    def emit(self):
        W, HT = self.W, self.HT
        o = []
        o.append('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">'
                 % (W, HT, W, HT))
        o.append('<defs><marker id="ar" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" '
                 'markerHeight="7" orient="auto-start-reverse">'
                 '<path d="M0,0 L10,5 L0,10 z" fill="%s"/></marker></defs>' % C["line"])
        o.append('<rect width="%d" height="%d" fill="%s"/>' % (W, HT, C["bg"]))

        for (bx, by, bw, bh, bt, bf) in self.bands:
            o.append('<rect x="%d" y="%d" width="%d" height="%d" rx="18" fill="%s"/>' % (bx, by, bw, bh, bf))
            o.append('<text x="%d" y="%d" font-size="16" font-weight="700" fill="%s" '
                     'font-family="%s" letter-spacing="1.2">%s</text>'
                     % (bx + 18, by + 30, C["muted"], FONT, esc(bt)))

        for (px, py, pw, ph, pt) in self.panels:
            o.append('<rect x="%d" y="%d" width="%d" height="%d" rx="14" fill="%s" stroke="%s"/>'
                     % (px, py, pw, ph, C["panel"], C["panelst"]))
            o.append('<text x="%d" y="%d" font-size="17" font-weight="600" fill="%s" font-family="%s">%s</text>'
                     % (px + 26, py + 38, C["ink"], FONT, esc(pt)))

        for n in self.nodes:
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

        for x, y, k in self.legend:
            f, s, _ = FILL[k]
            o.append('<rect x="%d" y="%d" width="46" height="24" rx="9" fill="%s" stroke="%s" '
                     'stroke-width="2"/>' % (x, y - 14, f, s))

        for pts, lab, lx, ly in self.edges:
            d = "M " + " L ".join("%.0f,%.0f" % (p[0], p[1]) for p in pts)
            o.append('<path d="%s" fill="none" stroke="%s" stroke-width="2.2" marker-end="url(#ar)"/>'
                     % (d, C["line"]))
            if lab:
                o.append('<text x="%.0f" y="%.0f" font-size="14" fill="%s" font-family="%s">%s</text>'
                         % (pts[0][0] + lx, pts[0][1] + ly, C["muted"], FONT, esc(lab)))

        for x, y, s, fs, fill, anc, wt, fnt in self.texts:
            o.append('<text x="%.0f" y="%.0f" font-size="%d" fill="%s" text-anchor="%s" font-weight="%s" '
                     'font-family="%s">%s</text>' % (x, y, fs, fill, anc, wt, fnt, esc(s)))
        o.append('</svg>')
        return "\n".join(o)

    # ---- self-checks ---------------------------------------------------
    @staticmethod
    def _hits(n, r):
        """Does rect r (x0,y0,x1,y1) touch the drawn area of node n?

        A diamond is modelled properly rather than by its bounding box: at a
        vertical distance dy from the centre its half-width is a*(1 - dy/b),
        so a caption can sit level with a diamond's tip and clear it, while
        the same caption a little lower would run underneath the sloping
        edge. An inset bounding box got this wrong in both directions.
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

    @staticmethod
    def _on_boundary(p, b, tol=5):
        """True only if p sits ON an edge of b -- a point deep inside does not
        count, which is what lets the crossing test see a connector that
        terminates inside a block rather than against it."""
        x, y = p
        x0, y0, x1, y1 = b
        if not (x0 - tol <= x <= x1 + tol and y0 - tol <= y <= y1 + tol):
            return False
        return (abs(x - x0) <= tol or abs(x - x1) <= tol
                or abs(y - y0) <= tol or abs(y - y1) <= tol)

    def check(self, sidebar_x, band_members):
        nodes, edges, texts, panels, bands = (self.nodes, self.edges, self.texts,
                                              self.panels, self.bands)
        P = self.PROBLEMS
        W, HT = self.W, self.HT

        for i in range(len(nodes)):
            for j in range(i + 1, len(nodes)):
                a, b = nodes[i].box(), nodes[j].box()
                if a[0] < b[2] - 4 and b[0] < a[2] - 4 and a[1] < b[3] - 4 and b[1] < a[3] - 4:
                    P.append("OVERLAP %s / %s" % (nodes[i].id, nodes[j].id))

        for pts, lab, lx, ly in edges:
            for i in range(len(pts) - 1):
                p, q = pts[i], pts[i + 1]
                if p[0] != q[0] and p[1] != q[1]:
                    P.append("NON-ORTHOGONAL segment %s -> %s" % (p, q))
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
                    if hit and not (self._on_boundary(p, b) or self._on_boundary(q, b)):
                        P.append("LINE THROUGH %s: %s -> %s" % (n.id, p, q))

        for pts, lab, lx, ly in edges:
            if not lab:
                continue
            px, py = pts[0][0] + lx, pts[0][1] + ly
            lb = (px, py - 13, px + tw(lab, 14), py + 4)
            for n in nodes:
                if self._hits(n, lb):
                    P.append("LABEL %r sits on %s" % (lab, n.id))

        for (tx, ty, ts, tfs, _f, _a, _w, _fn) in texts:
            if not ts.strip():
                continue
            # A line belongs to the last panel that starts above it -- matching
            # on the x range alone put every sidebar line in all panels at once.
            owner = None
            for p in panels:
                if p[0] <= tx <= p[0] + p[2] and p[1] <= ty:
                    if owner is None or p[1] > owner[1]:
                        owner = p
            if owner is None:
                if tx + tw(ts, tfs) > sidebar_x - 20:
                    P.append("HEADER text %r runs into the sidebar" % ts[:40])
                continue
            px, py, pw, ph, pt = owner
            if ty > py + ph - 8:
                P.append("PANEL %r: text %r sits %.0fpx below the panel"
                         % (pt[:24], ts[:34], ty - (py + ph)))
            if tx + tw(ts, tfs) > px + pw - 12:
                P.append("PANEL %r: text %r overruns the right edge" % (pt[:24], ts[:34]))

        by_id = dict((n.id, n) for n in nodes)
        for bi, (bx, by, bw, bh, bt, bf) in enumerate(bands):
            for mid, want in band_members.items():
                if want != bi:
                    continue
                b = by_id[mid].box()
                if not (bx <= b[0] and b[2] <= bx + bw and by <= b[1] and b[3] <= by + bh):
                    P.append("BAND %r does not contain %s" % (bt[:24], mid))
            tb = (bx + 18, by + 16, bx + 18 + tw(bt, 16) * 1.08, by + 36)
            for n in nodes:
                if self._hits(n, tb):
                    P.append("BAND title %r sits on %s" % (bt[:24], n.id))

        mx = max(n.box()[2] for n in nodes)
        my = max(n.box()[3] for n in nodes)
        if mx > W - 20 or my > HT - 20:
            P.append("content %.0fx%.0f exceeds canvas %dx%d" % (mx, my, W, HT))
        return mx, my

    def finish(self, out_path, sidebar_x, band_members):
        """Emit, check, write, report. Exits non-zero on any problem so a
        broken diagram cannot be committed by accident."""
        svg = self.emit()
        mx, my = self.check(sidebar_x, band_members)
        for p in self.PROBLEMS:
            print("  !! " + p)
        print("lang=%s nodes=%d edges=%d panels=%d  extent=%.0fx%.0f  canvas=%dx%d  problems=%d"
              % (self.LANG, len(self.nodes), len(self.edges), len(self.panels),
                 mx, my, self.W, self.HT, len(self.PROBLEMS)))
        io.open(out_path, "w", encoding="utf-8").write(svg)
        if self.PROBLEMS:
            sys.exit(1)


# ======================= config.h values =======================

_CONFIG_H = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "include", "config.h")

_CONSTEXPR = re.compile(r"^\s*constexpr\s+[\w:]+\s+(\w+)\s*=\s*([^;]+);", re.M)


def read_config(path=_CONFIG_H):
    """The constexpr values in config.h, evaluated.

    Handles what the timing and threshold constants actually use -- integer
    and float literals, the UL/f suffixes, * and + arithmetic, the CHn channel
    names, the true/false keywords and the sp*/as*/rp* enumerators, which come
    back as their own name as a string. Anything it cannot evaluate is simply
    absent, so a diagram asking for it fails with a KeyError naming the
    constant rather than drawing a wrong number.
    """
    src = io.open(path, encoding="utf-8").read()
    env = {"true": True, "false": False}
    for i in range(1, 17):
        env["CH%d" % i] = i
    values = {}
    for name, expr in _CONSTEXPR.findall(src):
        e = expr.strip()
        e = re.sub(r"//.*$", "", e).strip()
        e = re.sub(r"(\d)(?:UL|ul|U|L|f|F)\b", r"\1", e)
        if re.match(r"^[A-Za-z_]\w*$", e) and e not in env:
            values[name] = e          # an enumerator: keep the name
            env[name] = e
            continue
        try:
            v = eval(e, {"__builtins__": {}}, dict(env, **values))
        except Exception:
            continue
        values[name] = v
        env[name] = v
    return values


# ---- human-readable durations, in both languages -----------------------

def _ru_plural(n, one, few, many):
    n = int(n)
    if n % 10 == 1 and n % 100 != 11:
        return one
    if 2 <= n % 10 <= 4 and not (12 <= n % 100 <= 14):
        return few
    return many


def fmt_ms(ms, lang="en", long=False):
    """250 -> '250 ms', 30000 -> '30 s', 300000 -> '5 min'; long=True spells
    the unit out ('5 minutes'), with the correct Russian plural."""
    ms = int(ms)
    if ms % 60000 == 0 and ms >= 60000:
        n, u = ms // 60000, "min"
    elif ms % 1000 == 0 and ms >= 1000:
        n, u = ms // 1000, "s"
    else:
        n, u = ms, "ms"
    if lang == "ru":
        if u == "min":
            unit = _ru_plural(n, u"минута", u"минуты", u"минут") if long else u"мин"
        elif u == "s":
            unit = _ru_plural(n, u"секунда", u"секунды", u"секунд") if long else u"с"
        else:
            unit = u"мс"
    else:
        if u == "min":
            unit = ("minute" if n == 1 else "minutes") if long else "min"
        elif u == "s":
            unit = ("second" if n == 1 else "seconds") if long else "s"
        else:
            unit = "ms"
    return u"%d %s" % (n, unit)


def fmt_clock(ms):
    """300000 -> '5:00', 1800000 -> '30:00'. For timelines."""
    s = int(ms) // 1000
    return "%d:%02d" % (s // 60, s % 60)
