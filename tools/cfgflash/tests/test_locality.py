"""CFG-FLASH must stay a local desktop tool.

No server, no localhost, no network at runtime. The app talks to the local
filesystem and to two local executables, and that is all. This is easy to
regress by reflex -- reaching for `requests` to check a version, or standing up
a small HTTP server to render something -- so it is asserted rather than
assumed.

bootstrap.py is the single exception: it shells out to pip on a first run. It
still imports no networking module itself, so it is checked like the rest and
only excluded from the subprocess rule.
"""

from __future__ import annotations

import ast
import sys
from pathlib import Path

APP_DIR = Path(__file__).resolve().parent.parent

FORBIDDEN_MODULES = {
    "socket", "socketserver", "ssl", "asyncio",
    "http", "http.client", "http.server", "urllib", "urllib.request",
    "ftplib", "telnetlib", "smtplib", "xmlrpc", "webbrowser",
    "requests", "httpx", "aiohttp", "urllib3",
    "flask", "fastapi", "django", "bottle", "tornado", "uvicorn", "werkzeug",
    "websockets", "websocket",
}

FORBIDDEN_QT = {
    "PySide6.QtNetwork",
    "PySide6.QtWebEngineWidgets",
    "PySide6.QtWebEngineCore",
    "PySide6.QtWebEngineQuick",
    "PySide6.QtWebSockets",
    "PySide6.QtWebChannel",
}


def source_files() -> list[Path]:
    return [
        p for p in APP_DIR.glob("*.py")
        if p.name != "__pycache__"
    ]


def imported_modules(path: Path) -> set[str]:
    try:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    except (OSError, SyntaxError):
        return set()

    modules: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                modules.add(alias.name)
                modules.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom):
            if node.module:
                modules.add(node.module)
                modules.add(node.module.split(".")[0])
    return modules


def test_no_networking_imports_anywhere():
    offenders = []
    for path in source_files():
        for module in imported_modules(path) & FORBIDDEN_MODULES:
            offenders.append("%s imports %s" % (path.name, module))
    assert not offenders, "CFG-FLASH must not use the network: " + "; ".join(offenders)


def test_no_qt_network_or_webengine():
    offenders = []
    for path in source_files():
        for module in imported_modules(path) & FORBIDDEN_QT:
            offenders.append("%s imports %s" % (path.name, module))
    assert not offenders, "CFG-FLASH must stay native: " + "; ".join(offenders)


def test_no_localhost_literals():
    """A hard-coded localhost URL means something is listening."""
    offenders = []
    for path in source_files():
        text = path.read_text(encoding="utf-8").lower()
        for needle in ("localhost", "127.0.0.1", "0.0.0.0", "http://", "https://"):
            if needle in text:
                # A URL inside a user-facing install hint is fine; a URL used
                # by code is not. Only bootstrap prints python.org.
                if path.name == "bootstrap.py" and needle == "https://":
                    continue
                offenders.append("%s contains %r" % (path.name, needle))
    assert not offenders, "; ".join(offenders)


def test_only_bootstrap_may_install_packages():
    """pip is invoked from exactly one place, on an explicit first run.

    Matches pip as its own argv token, so that printing an instruction like
    "run pip install -r requirements.txt" in an error message does not count
    as invoking it.
    """
    import re

    pip_argument = re.compile(r"""["']pip["']""")
    offenders = []
    for path in source_files():
        if path.name == "bootstrap.py":
            continue
        if pip_argument.search(path.read_text(encoding="utf-8")):
            offenders.append(path.name)
    assert not offenders, "pip may only be used by bootstrap.py: " + ", ".join(offenders)


def test_language_catalogs_have_the_same_keys():
    """A missing Ukrainian key falls back to English, so catch it here."""
    import json

    en = json.loads((APP_DIR / "lang" / "en.json").read_text(encoding="utf-8"))
    uk = json.loads((APP_DIR / "lang" / "uk.json").read_text(encoding="utf-8"))

    missing = sorted(set(en) - set(uk))
    extra = sorted(set(uk) - set(en))
    assert not missing, "Ukrainian catalog is missing: " + ", ".join(missing)
    assert not extra, "Ukrainian catalog has unknown keys: " + ", ".join(extra)


def test_translator_falls_back_to_english():
    sys.path.insert(0, str(APP_DIR))
    import i18n

    translator = i18n.Translator("uk")
    assert translator.get("btn.save") == "ЗБЕРЕГТИ"
    assert translator.get("nonexistent.key") == "nonexistent.key"

    translator.set_language("en")
    assert translator.get("btn.save") == "SAVE"

    translator.set_language("zz")          # unknown language
    assert translator.language == "en"


def test_ukrainian_strings_are_longer_so_layout_must_adapt():
    """Guards the button-clipping bug.

    Ukrainian button labels are substantially longer than the English ones,
    which is exactly why retranslate() has to invalidate cached size hints.
    If this ratio ever stops holding the fix is still correct, but the risk
    it covers is worth stating in a test rather than a comment.
    """
    import json

    en = json.loads((APP_DIR / "lang" / "en.json").read_text(encoding="utf-8"))
    uk = json.loads((APP_DIR / "lang" / "uk.json").read_text(encoding="utf-8"))

    buttons = [k for k in en if k.startswith("btn.")]
    longer = [k for k in buttons if len(uk[k]) > len(en[k])]
    assert longer, "expected some Ukrainian labels to be longer than English"

    source = (APP_DIR / "cfgflash.py").read_text(encoding="utf-8")
    assert "_relayout_after_retranslate" in source
    assert "updateGeometry" in source


def test_placeholders_survive_translation():
    """A translated string that drops {count} would render a blank number."""
    import json
    import re

    en = json.loads((APP_DIR / "lang" / "en.json").read_text(encoding="utf-8"))
    uk = json.loads((APP_DIR / "lang" / "uk.json").read_text(encoding="utf-8"))

    pattern = re.compile(r"\{(\w+)\}")
    mismatches = []
    for key, english in en.items():
        want = set(pattern.findall(english))
        got = set(pattern.findall(uk.get(key, "")))
        if want != got:
            mismatches.append("%s: expected %s, got %s" % (key, sorted(want), sorted(got)))
    assert not mismatches, "; ".join(mismatches)
