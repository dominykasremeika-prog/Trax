"""Parse and surgically rewrite include/config.h.

The firmware's config.h is 981 lines of which perhaps 200 are declarations and
the rest is prose that documents them. That prose is the manual, so the one
rule this module obeys above all others: a write changes the value token and
nothing else. Every other byte in the file -- comments, blank lines, alignment
spaces, the trailing newline -- comes through untouched.

That is enforced structurally rather than by care. Parsing records the character
span of each value inside the whole-file text; writing splices new text into
those spans, last span first so earlier offsets stay valid, and re-encodes. Byte
identity when nothing changed is therefore a property of the design, not
something the tests have to keep catching.

Declarations come in two forms. `constexpr <type> NAME = <value>;` is what
config.h actually uses -- deliberately, see the note at the foot of target.h --
and `#define NAME <value>` is supported for the leaf headers like
crsf_protocol.h whose macros config.h refers to.
"""

from __future__ import annotations

import ast
import datetime as _dt
import hashlib
import os
import re
from dataclasses import dataclass, field
from pathlib import Path


# --------------------------------------------------------------------------
# Value kinds
# --------------------------------------------------------------------------

KIND_INT = "int"
KIND_HEX = "hex"
KIND_FLOAT = "float"
KIND_BOOL = "bool"
KIND_STRING = "string"
KIND_ENUM = "enum"
KIND_CHANNEL = "channel"       # CH_THROTTLE = CH2
KIND_EXPR = "expr"             # 10UL * 60UL * 1000UL
KIND_SYMBOL = "symbol"         # RECEIVER_BAUD = CRSF_BAUDRATE_ELRS
KIND_UNKNOWN = "unknown"


# Integer limits per C type, used as the only *hard* range we are willing to
# assert. Anything narrower would be a guess -- see derive_soft_range.
_TYPE_RANGES = {
    "int8_t": (-128, 127),
    "uint8_t": (0, 255),
    "int16_t": (-32768, 32767),
    "uint16_t": (0, 65535),
    "int32_t": (-2147483648, 2147483647),
    "uint32_t": (0, 4294967295),
    "int64_t": (-(2**63), 2**63 - 1),
    "uint64_t": (0, 2**64 - 1),
    "int": (-2147483648, 2147483647),
    "short": (-32768, 32767),
    "long": (-2147483648, 2147483647),
    "unsigned": (0, 4294967295),
    "unsigned int": (0, 4294967295),
    "unsigned char": (0, 255),
    "unsigned short": (0, 65535),
    "unsigned long": (0, 4294967295),
    "size_t": (0, 2**64 - 1),
    "char": (-128, 127),
}

# Units inferred from the name suffix. config.h is rigorously consistent about
# these, which is what makes the inference safe.
_UNIT_SUFFIXES = [
    # Before _MS, and the only reason the order matters: a name ending
    # _MINUTES does not end _MS, but the longer suffix is the more specific
    # claim and belongs first regardless.
    ("_MINUTES", "min"),
    ("_MS", "ms"),
    ("_US", "us"),
    ("_DEG", "deg"),
    ("_PCT", "%"),
    ("_HZ", "Hz"),
    ("_BAUD", "baud"),
    ("_G", "g"),
    ("_BITS", "bits"),
]

# Advisory limits only. A `_US` suffix means a servo pulse width on one line and
# a travel *span* on the next, so these warn and never block. See
# Parameter.validate.
# Advisory ranges derived from the naming convention, used for the slider
# beside each numeric editor and to warn on an implausible value. They do NOT
# block a save -- only a declared @range or the declared type's own limits do
# that -- so a value outside one is still accepted.
#
# Each entry has to be true of EVERY parameter carrying that suffix, which is
# why there is no _MS: those run from 1ms to half an hour in this file, and one
# slider cannot usefully span that. Checked against the real config.h:
#   _US       19 parameters, 500..2400     -- all servo pulse widths or spans
#   _G         4 parameters, 0.25..3.0     -- the accelerometer is set to +/-4g
#   _SAMPLES   2 parameters, 5..40         -- saturating uint8 counters
_SOFT_RANGES = [
    ("_PCT", 0.0, 100.0),
    ("_DEG", -360.0, 360.0),
    ("_HZ", 1.0, 10000.0),
    ("_US", 0.0, 2500.0),
    ("_G", 0.0, 4.0),
    ("_SAMPLES", 1.0, 255.0),
]


# --------------------------------------------------------------------------
# Data model
# --------------------------------------------------------------------------


@dataclass
class Parameter:
    """One editable (or displayable) setting found in the file."""

    name: str
    raw_value: str                 # exactly the text occupying value_span
    kind: str
    value_span: tuple[int, int]    # char offsets into ConfigFile.text
    line_no: int                   # 1-based, for display and diffing
    decl_type: str = ""            # "uint32_t", "eAuxServoFunction", ""
    group: str = "UNGROUPED"
    subgroup: str = ""             # from a "// --- Title ---" divider above it
    description: str = ""
    unit: str = ""
    enum_options: list[str] = field(default_factory=list)
    hard_range: tuple[float, float] | None = None
    soft_range: tuple[float, float] | None = None
    declared_range: tuple[float, float] | None = None   # from an @range tag
    editable: bool = True
    readonly_reason: str = ""
    resolved: str = ""             # display-only: what a symbol/expr evaluates to

    # ---- value access ----------------------------------------------------

    def python_value(self):
        """The value as a Python object, for widgets to bind to."""
        return _to_python(self.raw_value, self.kind)

    def effective_range(self) -> tuple[float, float] | None:
        """The range that actually blocks a save."""
        return self.declared_range or self.hard_range

    def format_value(self, value) -> str:
        """Render a Python value back into this parameter's source style."""
        return _to_source(value, self.kind, self.raw_value)

    def validate(self, value) -> tuple[bool, str]:
        """Check a candidate value.

        Returns (ok, message). ok=False blocks saving and paints the row red;
        ok=True with a non-empty message is an advisory shown in amber.
        """
        if value is None:
            return False, "empty value"

        if self.kind in (KIND_INT, KIND_HEX):
            try:
                num = int(value)
            except (TypeError, ValueError):
                return False, "not an integer"
        elif self.kind in (KIND_FLOAT, KIND_EXPR):
            try:
                num = float(value)
            except (TypeError, ValueError):
                return False, "not a number"
            if self.kind == KIND_EXPR and num != int(num):
                return False, "must be a whole number"
        elif self.kind == KIND_ENUM:
            if str(value) not in self.enum_options:
                return False, "not a member of %s" % (self.decl_type or "enum")
            return True, ""
        elif self.kind == KIND_CHANNEL:
            token = str(value).lstrip("-")
            if token not in self.enum_options:
                return False, "unknown channel"
            return True, ""
        elif self.kind == KIND_SYMBOL:
            token = str(value).strip()
            if _RE_IDENT_ONLY.match(token):
                return True, ""
            try:
                int(token, 0)
            except ValueError:
                return False, "not an identifier or integer"
            return True, ""
        else:
            return True, ""

        hard = self.effective_range()
        if hard is not None and not (hard[0] <= num <= hard[1]):
            return False, "outside %g..%g" % hard

        if self.soft_range is not None and not (
            self.soft_range[0] <= num <= self.soft_range[1]
        ):
            return True, "unusual for %s (typically %g..%g)" % (
                self.unit or self.name,
                self.soft_range[0],
                self.soft_range[1],
            )
        return True, ""


# --------------------------------------------------------------------------
# Regexes
# --------------------------------------------------------------------------

_RE_IDENT_ONLY = re.compile(r"^[A-Za-z_]\w*$")

# constexpr [const] <type...> NAME = value ;
# The type is greedy across words so "unsigned int" and "const uint32_t" work.
_RE_CONSTEXPR = re.compile(
    r"^[ \t]*constexpr[ \t]+"
    r"(?P<type>(?:[A-Za-z_]\w*[ \t]+)*?[A-Za-z_]\w*)[ \t]+"
    r"(?P<name>[A-Za-z_]\w*)"
    r"(?P<array>[ \t]*\[[^\]]*\])?"
    r"[ \t]*=[ \t]*"
    r"(?P<value>.*?)"
    r"[ \t]*;",
    re.MULTILINE | re.DOTALL,
)

# Object-like #define only: a '(' straight after the name makes it function-like
# and we skip it.
_RE_DEFINE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+(?P<name>[A-Za-z_]\w*)(?![\w(])[ \t]+(?P<value>[^\r\n]*?)[ \t]*$",
    re.MULTILINE,
)

_RE_ENUM = re.compile(
    r"\benum\s+(?P<name>[A-Za-z_]\w*)\s*\{(?P<body>[^}]*)\}\s*;", re.DOTALL
)

# // ===== 5. OUTPUTS, FAILSAFE AND LED =====  (the banner itself is the ==== line
# above and below; the title is the middle line)
_RE_SECTION_RULE = re.compile(r"^[ \t]*//[ \t]*=====+[ \t]*$", re.MULTILINE)

_RE_METADATA = {
    "range": re.compile(r"@range\s+(-?[\d.]+)\s+(-?[\d.]+)"),
    "unit": re.compile(r"@unit\s+(\S+)"),
    "desc": re.compile(r"@desc\s+(.+?)(?=\s+@\w|$)"),
    "group": re.compile(r"@group\s+(.+?)(?=\s+@\w|$)"),
    "type": re.compile(r"@type\s+(\S+)"),
    "enum": re.compile(r"@enum\s+(.+?)(?=\s+@\w|$)"),
}

_RE_FLOAT_LIT = re.compile(r"^[+-]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?[fF]?$")
_RE_INT_LIT = re.compile(r"^[+-]?\d+(?:[uUlL]*)$")
_RE_HEX_LIT = re.compile(r"^[+-]?0[xX][0-9a-fA-F]+(?:[uUlL]*)$")
_RE_CHANNEL_REF = re.compile(r"^-?(?:CH\d{1,2}|CH_NONE)$")
_RE_EXPR_OK = re.compile(r"^[0-9xXa-fA-F+\-*/() \t\r\nuUlL]+$")

# A value computed from other settings, e.g. ARM_TIMER_MINUTES * 60UL * 1000UL.
# Not a setting in its own right -- editing it would only break the
# derivation -- so the tool resolves it, shows the number, and says where it
# came from rather than reporting a value it could not read.
_RE_DERIVED_OK = re.compile("^[0-9A-Za-z_+*/() -]+$")
_RE_IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


# --------------------------------------------------------------------------
# Preprocessor-disabled regions
# --------------------------------------------------------------------------


def _disabled_spans(text: str) -> list[tuple[int, int]]:
    """Character spans inside `#if 0` blocks, which must be ignored.

    Tracks nesting so an `#if` inside a disabled `#if 0` does not end it early.
    """
    spans: list[tuple[int, int]] = []
    stack: list[tuple[bool, int]] = []   # (is_disabled_root, start_offset)
    depth_disabled = 0

    for m in re.finditer(
        r"^[ \t]*#[ \t]*(if|ifdef|ifndef|elif|else|endif)\b[ \t]*(?P<rest>[^\r\n]*)",
        text,
        re.MULTILINE,
    ):
        directive = m.group(1)
        rest = m.group("rest").strip()

        if directive in ("if", "ifdef", "ifndef"):
            is_zero = directive == "if" and rest in ("0", "(0)")
            stack.append((is_zero, m.start()))
            if is_zero:
                depth_disabled += 1
        elif directive in ("elif", "else"):
            if stack and stack[-1][0] and depth_disabled == 1:
                # The disabled arm ends here; the other arm is live.
                spans.append((stack[-1][1], m.start()))
                stack[-1] = (False, m.start())
                depth_disabled -= 1
        elif directive == "endif":
            if stack:
                was_zero, start = stack.pop()
                if was_zero:
                    spans.append((start, m.end()))
                    depth_disabled -= 1
    return spans


def _in_spans(pos: int, spans: list[tuple[int, int]]) -> bool:
    return any(a <= pos < b for a, b in spans)


# --------------------------------------------------------------------------
# Comment / section scanning
# --------------------------------------------------------------------------


def _line_starts(text: str) -> list[int]:
    starts = [0]
    for i, ch in enumerate(text):
        if ch == "\n":
            starts.append(i + 1)
    return starts


def _section_map(text: str, lines: list[str]) -> list[tuple[int, str]]:
    """(line_index, TITLE) for each `// ==== N. TITLE ====` banner.

    config.h writes these as a rule line, a title line, then another rule line.
    The title is taken from the line following a rule when it is itself a
    comment and not another rule.
    """
    sections: list[tuple[int, str]] = []
    for idx, line in enumerate(lines):
        if not re.match(r"^[ \t]*//[ \t]*=====+[ \t]*$", line):
            continue
        if idx + 1 >= len(lines):
            continue
        title_line = lines[idx + 1].strip()
        if not title_line.startswith("//"):
            continue
        title = title_line.lstrip("/").strip()
        if not title or set(title) <= {"="}:
            continue
        # Strip a leading "5." ordinal but keep the words.
        title = re.sub(r"^\d+\.\s*", "", title).strip()
        if title:
            sections.append((idx, title.upper()))
    return sections


def _group_for_line(sections: list[tuple[int, str]], line_idx: int) -> str:
    group = "UNGROUPED"
    for start, title in sections:
        if start <= line_idx:
            group = title
        else:
            break
    return group


# config.h divides its big sections with a titled rule:
#
#     // --- Impact firing ------------------------------------------------
#     // --- Boot lockout -------------------------------------------------
#
# which names a handful of related settings inside one numbered section. The
# leading and trailing runs of dashes are what make it a rule rather than
# prose, so both are required -- a sentence that merely contains a dash, or
# the "--" this file uses mid-sentence, is left alone.
_RE_DIVIDER_TITLE = re.compile(r"^-{2,}\s+(.+?)\s+-{2,}$")


def _divider_title(body: str) -> str:
    """The title out of a `--- Title ---` rule line, or "" if it isn't one."""
    m = _RE_DIVIDER_TITLE.match(body)
    return m.group(1).strip() if m else ""


def _leading_comment_block(lines: list[str], line_idx: int) -> tuple[list[str], str]:
    """The contiguous `//` comment lines immediately above line_idx.

    Returns (paragraph, subgroup). A rule line ends the block, because the
    prose above a rule describes the section and not the setting under it --
    and when that rule carries a title, the title is the setting's subgroup.

    Getting this wrong is not cosmetic: the block above a declaration IS its
    documentation, so a rule that failed to end the block would caption every
    setting with the heading of the group it happens to sit under.
    """
    out: list[str] = []
    subgroup = ""
    i = line_idx - 1
    while i >= 0:
        stripped = lines[i].strip()
        if not stripped.startswith("//"):
            break
        body = stripped.lstrip("/").strip()
        if set(body) <= {"=", "-"} and body:
            break                       # a bare rule line ends the block
        title = _divider_title(body)
        if title:
            subgroup = title            # a titled rule ends it and names it
            break
        out.append(body)
        i -= 1
    out.reverse()
    return out, subgroup


def _first_sentence(paragraph: list[str]) -> str:
    """A one-line description from a comment block.

    config.h's comment blocks run to forty lines. Only the opening sentence is
    a summary; everything after it is rationale that belongs in the file, not
    in a table cell.
    """
    text = " ".join(p for p in paragraph if p).strip()
    if not text:
        return ""
    text = re.sub(r"\s+", " ", text)
    # Split on a sentence end, but not on a decimal point, an initial, an
    # abbreviation like "i.e."/"e.g.", or the ".." this file uses as an
    # ellipsis ("the \"C1=\" .. \"C16=\" columns").
    m = re.search(r"(?<![A-Z0-9.])(?<!\bi\.e)(?<!\be\.g)\.(?!\.)(?:\s|$)", text)
    if m:
        text = text[: m.start()]
    if len(text) > 160:
        text = text[:157].rstrip() + "..."
    return text.strip()


def _trailing_comment(line: str) -> str:
    """The `// ...` at the end of a declaration line, if any."""
    in_string = False
    i = 0
    while i < len(line) - 1:
        ch = line[i]
        if ch == '"' and (i == 0 or line[i - 1] != "\\"):
            in_string = not in_string
        elif not in_string and line[i : i + 2] == "//":
            return line[i + 2 :].strip()
        i += 1
    return ""


# --------------------------------------------------------------------------
# Value classification
# --------------------------------------------------------------------------


def classify(value: str, decl_type: str, enums: dict[str, list[str]]) -> str:
    v = value.strip()
    if not v:
        return KIND_UNKNOWN
    if v.startswith('"'):
        return KIND_STRING
    if decl_type in enums:
        return KIND_ENUM
    if v in ("true", "false"):
        return KIND_BOOL
    if decl_type == "bool":
        return KIND_BOOL
    if _RE_HEX_LIT.match(v):
        return KIND_HEX
    if _RE_CHANNEL_REF.match(v):
        return KIND_CHANNEL
    if _RE_INT_LIT.match(v):
        return KIND_INT
    if _RE_FLOAT_LIT.match(v):
        return KIND_FLOAT
    # An enum member used without its type being the declared type, e.g. an
    # eFailsafeAction inside an int array.
    for members in enums.values():
        if v in members:
            return KIND_ENUM
    if _RE_IDENT_ONLY.match(v):
        return KIND_SYMBOL
    if _RE_EXPR_OK.match(v) and any(op in v for op in "+-*/"):
        return KIND_EXPR
    return KIND_UNKNOWN


def evaluate_expr(expr: str) -> int | float | None:
    """Evaluate a C integer constant expression.

    Restricted to literals and + - * / ( ) through Python's AST -- never eval.
    `10UL * 60UL * 1000UL` is the shape that actually occurs; the UL/u/l
    suffixes are stripped before parsing.
    """
    cleaned = re.sub(r"(?<=[0-9a-fA-F])[uUlL]+", "", expr).strip()
    if not cleaned:
        return None
    try:
        tree = ast.parse(cleaned, mode="eval")
    except SyntaxError:
        return None

    allowed_bin = (ast.Add, ast.Sub, ast.Mult, ast.Div, ast.FloorDiv, ast.Mod)

    def walk(node):
        if isinstance(node, ast.Expression):
            return walk(node.body)
        if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)):
            return node.value
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.UAdd, ast.USub)):
            val = walk(node.operand)
            return +val if isinstance(node.op, ast.UAdd) else -val
        if isinstance(node, ast.BinOp) and isinstance(node.op, allowed_bin):
            left, right = walk(node.left), walk(node.right)
            if isinstance(node.op, ast.Add):
                return left + right
            if isinstance(node.op, ast.Sub):
                return left - right
            if isinstance(node.op, ast.Mult):
                return left * right
            if isinstance(node.op, ast.Div):
                if right == 0:
                    raise ValueError("division by zero")
                return left / right
            if isinstance(node.op, ast.FloorDiv):
                if right == 0:
                    raise ValueError("division by zero")
                return left // right
            if right == 0:
                raise ValueError("modulo by zero")
            return left % right
        raise ValueError("unsupported expression node %s" % type(node).__name__)

    try:
        result = walk(tree)
    except (ValueError, TypeError, ZeroDivisionError, RecursionError):
        return None
    if isinstance(result, float) and result.is_integer():
        return int(result)
    return result


def _to_python(raw: str, kind: str):
    v = raw.strip()
    if kind == KIND_BOOL:
        return v in ("true", "1", "TRUE", "True")
    if kind == KIND_HEX:
        return int(re.sub(r"[uUlL]+$", "", v), 16)
    if kind == KIND_INT:
        return int(re.sub(r"[uUlL]+$", "", v))
    if kind == KIND_FLOAT:
        return float(v.rstrip("fF"))
    if kind == KIND_STRING:
        return v[1:-1] if len(v) >= 2 and v.startswith('"') else v
    if kind == KIND_EXPR:
        return evaluate_expr(v)
    return v


def _to_source(value, kind: str, previous_raw: str) -> str:
    """Render a Python value in the same style as the text it replaces."""
    prev = previous_raw.strip()

    if kind == KIND_BOOL:
        if prev in ("0", "1"):
            return "1" if value else "0"
        return "true" if value else "false"

    if kind == KIND_HEX:
        suffix = re.search(r"[uUlL]+$", prev)
        digits = len(re.sub(r"^[+-]?0[xX]|[uUlL]+$", "", prev))
        body = format(int(value), "x")
        if len(body) < digits:
            body = body.rjust(digits, "0")
        prefix = "0X" if prev.startswith(("0X", "-0X", "+0X")) else "0x"
        return prefix + body + (suffix.group(0) if suffix else "")

    if kind == KIND_INT:
        suffix = re.search(r"[uUlL]+$", prev)
        return str(int(value)) + (suffix.group(0) if suffix else "")

    if kind == KIND_FLOAT:
        text = repr(float(value))
        if text.endswith(".0") and "." in prev and prev.rstrip("fF").endswith(".0"):
            pass                       # keep the .0, matching 100.0f
        elif text.endswith(".0"):
            text = text[:-2] + ".0"
        if prev.rstrip("fF").startswith("+") and float(value) >= 0:
            text = "+" + text          # FLIP_UP_AXIS_SIGN is written +1.0f
        if prev.endswith("f"):
            text += "f"
        elif prev.endswith("F"):
            text += "F"
        return text

    if kind == KIND_EXPR:
        # The arithmetic form cannot survive an edit; collapse to one literal
        # and keep whatever integer suffix the original used.
        suffix = "UL" if re.search(r"[uU][lL]", prev) else ""
        if not suffix and re.search(r"[lL]", prev):
            suffix = "L"
        return str(int(value)) + suffix

    if kind == KIND_STRING:
        escaped = str(value).replace("\\", "\\\\").replace('"', '\\"')
        return '"%s"' % escaped

    return str(value)


# --------------------------------------------------------------------------
# Metadata derivation
# --------------------------------------------------------------------------


def derive_unit(name: str) -> str:
    for suffix, unit in _UNIT_SUFFIXES:
        if name.endswith(suffix):
            return unit
    return ""


def derive_soft_range(name: str) -> tuple[float, float] | None:
    for suffix, lo, hi in _SOFT_RANGES:
        if name.endswith(suffix):
            return (lo, hi)
    return None


def derive_hard_range(decl_type: str, kind: str) -> tuple[float, float] | None:
    if kind in (KIND_INT, KIND_HEX, KIND_EXPR):
        return _TYPE_RANGES.get(decl_type.replace("const ", "").strip())
    return None


def _parse_metadata(comment: str) -> dict:
    """Pull @range/@unit/@desc/@group/@type/@enum out of a trailing comment.

    None of these appear in config.h today; they are honoured so that adding
    one later immediately takes effect, and so an @range overrides the
    type-derived limits with something that actually blocks.
    """
    meta: dict = {}
    if "@" not in comment:
        return meta

    m = _RE_METADATA["range"].search(comment)
    if m:
        try:
            meta["range"] = (float(m.group(1)), float(m.group(2)))
        except ValueError:
            pass
    for key in ("unit", "desc", "group", "type"):
        m = _RE_METADATA[key].search(comment)
        if m:
            meta[key] = m.group(1).strip()
    m = _RE_METADATA["enum"].search(comment)
    if m:
        options = []
        for token in m.group(1).split():
            options.append(token.split(":", 1)[1] if ":" in token else token)
        if options:
            meta["enum"] = options
    return meta


# --------------------------------------------------------------------------
# The file
# --------------------------------------------------------------------------


class ConfigFile:
    """A parsed config.h that can be edited and written back byte-exactly."""

    def __init__(self, path: str | os.PathLike, text: str, raw: bytes):
        self.path = Path(path)
        self.text = text
        self.raw = raw
        self.parameters: list[Parameter] = []
        self.enums: dict[str, list[str]] = {}
        self.groups: list[str] = []
        self._by_name: dict[str, Parameter] = {}
        self._pending: dict[str, str] = {}     # name -> new raw source text
        self.mtime: float = 0.0
        self.size: int = 0
        self.sha256: str = ""

    # ---- loading ---------------------------------------------------------

    @classmethod
    def load(cls, path: str | os.PathLike, extra_defines: dict | None = None):
        p = Path(path)
        raw = p.read_bytes()
        text = raw.decode("utf-8")
        cf = cls(p, text, raw)
        cf._stamp()
        cf._parse(extra_defines or {})
        return cf

    def _stamp(self):
        st = self.path.stat()
        self.mtime = st.st_mtime
        self.size = st.st_size
        self.sha256 = hashlib.sha256(self.raw).hexdigest()

    def changed_on_disk(self) -> bool:
        """True if something else has written the file since we loaded it."""
        try:
            st = self.path.stat()
        except OSError:
            return False
        if st.st_mtime == self.mtime and st.st_size == self.size:
            return False
        try:
            return hashlib.sha256(self.path.read_bytes()).hexdigest() != self.sha256
        except OSError:
            return False

    # ---- parsing ---------------------------------------------------------

    def _parse(self, extra_defines: dict):
        text = self.text
        lines = text.split("\n")
        starts = _line_starts(text)
        disabled = _disabled_spans(text)
        sections = _section_map(text, lines)

        # Enum declarations, so `constexpr eAuxServoFunction X = asfKnife;`
        # can offer a real combobox with no annotation anywhere.
        for m in _RE_ENUM.finditer(text):
            if _in_spans(m.start(), disabled):
                continue
            members = []
            for chunk in m.group("body").split(","):
                chunk = re.sub(r"//[^\n]*", "", chunk)
                chunk = chunk.split("=")[0].strip()
                if chunk and _RE_IDENT_ONLY.match(chunk):
                    members.append(chunk)
            if members:
                self.enums[m.group("name")] = members

        def line_index_of(offset: int) -> int:
            lo, hi = 0, len(starts) - 1
            while lo < hi:
                mid = (lo + hi + 1) // 2
                if starts[mid] <= offset:
                    lo = mid
                else:
                    hi = mid - 1
            return lo

        seen: set[str] = set()

        for m in _RE_CONSTEXPR.finditer(text):
            if _in_spans(m.start(), disabled):
                continue
            name = m.group("name")
            decl_type = re.sub(r"\s+", " ", m.group("type")).strip()
            value_text = m.group("value")
            li = line_index_of(m.start())

            # Multi-declarator lines (`constexpr int CH1 = 1, CH2 = 2, ...`)
            # and brace initialisers are shown but not edited: splicing one
            # value out of them safely is a different problem from splicing a
            # lone token, and the file itself says the CH block needs no edits.
            #
            # The test is the brace, not the array brackets: `char NAME[] =
            # "text"` is a single ordinary value that happens to be declared
            # as an array, and editing it is no harder than any other string.
            is_brace = value_text.strip().startswith("{")
            is_multi = bool(re.search(r",\s*[A-Za-z_]\w*\s*=", value_text))

            param = Parameter(
                name=name,
                raw_value=value_text,
                kind=KIND_UNKNOWN,
                value_span=(m.start("value"), m.end("value")),
                line_no=li + 1,
                decl_type=decl_type,
            )

            if is_brace or is_multi:
                param.editable = False
                param.readonly_reason = (
                    "array initialiser" if is_brace else "several values on one line"
                )
                param.kind = KIND_UNKNOWN
            else:
                param.kind = classify(value_text, decl_type, self.enums)

            self._finish_param(param, lines, sections, li, extra_defines)

            if is_multi:
                # Surface each declarator so the names are at least visible.
                for sub in self._split_multi(m, text, lines, sections, li):
                    if sub.name not in seen:
                        seen.add(sub.name)
                        self.parameters.append(sub)
                        self._by_name[sub.name] = sub
                continue

            if name not in seen:
                seen.add(name)
                self.parameters.append(param)
                self._by_name[name] = param

        for m in _RE_DEFINE.finditer(text):
            if _in_spans(m.start(), disabled):
                continue
            name = m.group("name")
            if name in seen:
                continue
            value_text = _trailing_comment_strip(m.group("value"))
            if not value_text:
                continue
            li = line_index_of(m.start())
            param = Parameter(
                name=name,
                raw_value=value_text,
                kind=classify(value_text, "", self.enums),
                value_span=(m.start("value"), m.start("value") + len(value_text)),
                line_no=li + 1,
            )
            self._finish_param(param, lines, sections, li, extra_defines)
            seen.add(name)
            self.parameters.append(param)
            self._by_name[name] = param

        # A channel reference is an int whose value names one of the CH
        # constants declared in this same file.
        channel_names = [
            p.name for p in self.parameters if re.match(r"^CH(\d{1,2}|_NONE)$", p.name)
        ]
        channel_names.sort(key=_channel_sort_key)
        for p in self.parameters:
            if p.kind == KIND_CHANNEL:
                p.enum_options = channel_names
            if re.match(r"^CH(\d{1,2}|_NONE)$", p.name):
                p.editable = False
                p.readonly_reason = "channel number constant"

        # A comment block introduces a run of related constants -- NUM_OUTPUTS
        # and the three *_INDEX lines under it, or CH_NONE and the CH1..CH16
        # block -- and only the first of the run sits directly beneath it. The
        # rest describe the same thing, so they share the description rather
        # than showing an empty cell.
        previous: Parameter | None = None
        for p in self.parameters:
            # A gap of 0 covers CH1..CH4, which all share one source line.
            if not p.description and previous is not None \
                    and previous.description \
                    and 0 <= p.line_no - previous.line_no <= 2 \
                    and p.group == previous.group:
                p.description = previous.description
            previous = p

        self.groups = []
        for p in self.parameters:
            if p.group not in self.groups:
                self.groups.append(p.group)

    def _split_multi(self, match, text, lines, sections, li) -> list[Parameter]:
        """Break `CH1 = 1, CH2 = 2` into read-only parameters, one per name."""
        out: list[Parameter] = []
        base = match.start("value")
        decl_type = re.sub(r"\s+", " ", match.group("type")).strip()
        first = Parameter(
            name=match.group("name"),
            raw_value=match.group("value").split(",")[0].strip(),
            kind=KIND_INT,
            value_span=(base, base + len(match.group("value").split(",")[0])),
            line_no=li + 1,
            decl_type=decl_type,
            editable=False,
            readonly_reason="several values on one line",
        )
        self._finish_param(first, lines, sections, li, {})
        out.append(first)

        for m in re.finditer(r"([A-Za-z_]\w*)\s*=\s*([^,;]+)", match.group("value")):
            sub = Parameter(
                name=m.group(1),
                raw_value=m.group(2).strip(),
                kind=KIND_INT,
                value_span=(base + m.start(2), base + m.end(2)),
                line_no=li + 1,
                decl_type=decl_type,
                editable=False,
                readonly_reason="several values on one line",
            )
            self._finish_param(sub, lines, sections, li, {})
            out.append(sub)
        return out

    def _finish_param(self, param, lines, sections, li, extra_defines):
        line = lines[li] if li < len(lines) else ""
        comment = _trailing_comment(line)
        meta = _parse_metadata(comment)

        param.group = meta.get("group", _group_for_line(sections, li)).upper()
        param.unit = meta.get("unit", derive_unit(param.name))

        paragraph, subgroup = _leading_comment_block(lines, li)
        param.subgroup = meta.get("subgroup", subgroup)

        if meta.get("desc"):
            param.description = meta["desc"]
        elif comment and "@" not in comment:
            param.description = comment
        else:
            param.description = _first_sentence(paragraph)

        if meta.get("type") == "bool":
            param.kind = KIND_BOOL
        if meta.get("enum"):
            param.kind = KIND_ENUM
            param.enum_options = meta["enum"]
        elif param.kind == KIND_ENUM and param.decl_type in self.enums:
            param.enum_options = self.enums[param.decl_type]
        elif param.kind == KIND_ENUM:
            for members in self.enums.values():
                if param.raw_value.strip() in members:
                    param.enum_options = members
                    break

        if meta.get("range"):
            param.declared_range = meta["range"]
        param.hard_range = derive_hard_range(param.decl_type, param.kind)
        param.soft_range = derive_soft_range(param.name)

        if param.kind == KIND_EXPR:
            val = evaluate_expr(param.raw_value)
            param.resolved = "" if val is None else str(val)
            if val is None:
                param.editable = False
                param.readonly_reason = "expression could not be evaluated"
        elif param.kind == KIND_SYMBOL:
            token = param.raw_value.strip()
            if token in extra_defines:
                param.resolved = str(extra_defines[token])
            param.enum_options = sorted(
                k for k in extra_defines
                if _common_prefix_family(k, token)
            )
        elif param.kind == KIND_UNKNOWN and param.editable:
            param.editable = False
            sources, value = self._resolve_derived(param.raw_value)
            if value is not None:
                param.resolved = str(value)
                param.readonly_reason = "derived from " + ", ".join(sources)
            else:
                param.readonly_reason = (
                    param.readonly_reason or "unrecognised value form")

    # ---- editing ---------------------------------------------------------

    def get(self, name: str) -> Parameter | None:
        return self._by_name.get(name)

    def _resolve_derived(self, raw: str) -> tuple[list[str], int | float | None]:
        """Work out a value that is written in terms of other settings.

        Returns the settings it was built from and the number it comes to, or
        ([], None) if it is not that shape. Substitution is by name and the
        result still goes through evaluate_expr, so nothing here evaluates C.
        """
        expr = raw.strip()
        if not expr or not _RE_DERIVED_OK.match(expr):
            return [], None

        sources: list[str] = []

        def sub(m):
            token = m.group(0)
            # The UL/L suffix on a literal is an identifier to this regex.
            # Leave anything that is part of a number alone.
            if _RE_INT_LIT.match(token) or _RE_FLOAT_LIT.match(token):
                return token
            if token.strip("uUlL") == "":
                return token
            other = self._by_name.get(token)
            if other is None:
                raise KeyError(token)
            val = evaluate_expr(other.resolved or other.raw_value)
            if val is None:
                raise KeyError(token)
            if token not in sources:
                sources.append(token)
            return "(%s)" % val

        try:
            substituted = _RE_IDENTIFIER.sub(sub, expr)
        except KeyError:
            return [], None
        if not sources:
            return [], None     # literals only -- not derived from anything
        return sources, evaluate_expr(substituted)

    def set_value(self, name: str, value) -> None:
        """Stage a new value. Nothing touches disk until save()."""
        param = self._by_name.get(name)
        if param is None:
            raise KeyError(name)
        if not param.editable:
            raise ValueError("%s is read-only: %s" % (name, param.readonly_reason))
        new_raw = param.format_value(value)
        if new_raw == param.raw_value.strip():
            self._pending.pop(name, None)
        else:
            self._pending[name] = new_raw

    def clear_pending(self) -> None:
        self._pending.clear()

    @property
    def dirty(self) -> bool:
        return bool(self._pending)

    def pending_names(self) -> list[str]:
        return sorted(self._pending)

    def pending_display(self) -> list[tuple[str, str, str]]:
        """(name, old, new) for everything staged."""
        return [
            (n, self._by_name[n].raw_value.strip(), v)
            for n, v in sorted(self._pending.items())
        ]

    def render(self) -> str:
        """The file text with staged edits applied.

        Splices last span first so earlier offsets remain valid. Untouched
        regions are copied verbatim, which is what makes an unchanged render
        byte-identical to what was read.
        """
        if not self._pending:
            return self.text
        edits = sorted(
            ((self._by_name[n].value_span, v) for n, v in self._pending.items()),
            key=lambda item: item[0][0],
            reverse=True,
        )
        text = self.text
        for (start, end), new_raw in edits:
            text = text[:start] + new_raw + text[end:]
        return text

    def diff(self) -> str:
        """Unified diff of the staged result against what is on disk."""
        import difflib

        try:
            on_disk = self.path.read_text(encoding="utf-8", newline="")
        except OSError:
            on_disk = self.text
        new = self.render()
        if on_disk == new:
            return ""
        return "".join(
            difflib.unified_diff(
                on_disk.splitlines(keepends=True),
                new.splitlines(keepends=True),
                fromfile="%s (disk)" % self.path.name,
                tofile="%s (edited)" % self.path.name,
                n=3,
            )
        )

    # ---- saving ----------------------------------------------------------

    def save(self, backup_dir: str | os.PathLike | None = None, keep: int = 10) -> Path | None:
        """Write staged edits, after backing up the current file.

        newline='' is what keeps this file's LF endings intact on Windows;
        without it Python would rewrite all 980 line endings as CRLF and the
        diff would be the whole file.
        """
        backup = None
        if backup_dir is not None:
            backup = self._backup(backup_dir, keep)

        new_text = self.render()
        with open(self.path, "w", encoding="utf-8", newline="") as fh:
            fh.write(new_text)

        # Adopt the new content as the baseline, keeping spans valid by
        # re-parsing rather than trying to shift them.
        self.raw = new_text.encode("utf-8")
        self.text = new_text
        self._pending.clear()
        self.parameters.clear()
        self._by_name.clear()
        self.enums.clear()
        self._stamp()
        self._parse({})
        return backup

    def _backup(self, backup_dir, keep: int) -> Path:
        d = Path(backup_dir)
        d.mkdir(parents=True, exist_ok=True)
        stamp = _dt.datetime.now().strftime("%Y%m%d-%H%M%S")
        target = d / ("config.h.%s.bak" % stamp)
        n = 1
        while target.exists():
            target = d / ("config.h.%s-%d.bak" % (stamp, n))
            n += 1
        target.write_bytes(self.path.read_bytes())

        existing = sorted(
            d.glob("config.h.*.bak"), key=lambda p: p.stat().st_mtime, reverse=True
        )
        for old in existing[keep:]:
            try:
                old.unlink()
            except OSError:
                pass
        return target

    # ---- presets ---------------------------------------------------------

    def as_preset(self) -> dict:
        out = {}
        for p in self.parameters:
            if p.editable:
                staged = self._pending.get(p.name)
                out[p.name] = staged if staged is not None else p.raw_value.strip()
        return out

    def apply_preset(self, preset: dict) -> tuple[list[str], list[str]]:
        """Stage every value in a preset. Returns (applied, skipped)."""
        applied, skipped = [], []
        for name, raw in preset.items():
            param = self._by_name.get(name)
            if param is None or not param.editable:
                skipped.append(name)
                continue
            if str(raw).strip() == param.raw_value.strip():
                continue
            self._pending[name] = str(raw).strip()
            applied.append(name)
        return applied, skipped


# --------------------------------------------------------------------------
# Helpers
# --------------------------------------------------------------------------


def _trailing_comment_strip(value: str) -> str:
    """Drop a trailing `//` or `/* */` comment from a #define body."""
    idx = value.find("//")
    if idx >= 0:
        value = value[:idx]
    idx = value.find("/*")
    if idx >= 0:
        value = value[:idx]
    return value.strip()


def _channel_sort_key(name: str):
    if name == "CH_NONE":
        return (0, 0)
    m = re.match(r"^CH(\d+)$", name)
    return (1, int(m.group(1))) if m else (2, 0)


def _common_prefix_family(candidate: str, token: str) -> bool:
    """Whether two macro names look like alternatives of the same setting.

    CRSF_BAUDRATE_ELRS and CRSF_BAUDRATE_CROSSFIRE share two leading
    underscore-separated words, so offering one where the other is used is a
    reasonable suggestion. Anything less related is not offered.
    """
    a = candidate.split("_")
    b = token.split("_")
    if len(a) < 2 or len(b) < 2:
        return False
    return a[:2] == b[:2]


def scan_defines(path: str | os.PathLike) -> dict[str, int | float | str]:
    """Collect object-like #defines from a leaf header.

    Used so `RECEIVER_BAUD = CRSF_BAUDRATE_ELRS` can show what it resolves to
    and offer the sibling macro as an alternative.
    """
    out: dict[str, int | float | str] = {}
    try:
        text = Path(path).read_text(encoding="utf-8", errors="replace")
    except OSError:
        return out
    disabled = _disabled_spans(text)
    for m in _RE_DEFINE.finditer(text):
        if _in_spans(m.start(), disabled):
            continue
        value = _trailing_comment_strip(m.group("value"))
        if not value:
            continue
        try:
            out[m.group("name")] = int(value, 0)
            continue
        except ValueError:
            pass
        try:
            out[m.group("name")] = float(value.rstrip("fF"))
        except ValueError:
            out[m.group("name")] = value
    return out
