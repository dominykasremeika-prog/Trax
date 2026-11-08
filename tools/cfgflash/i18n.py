"""English/Ukrainian string lookup.

Strings live in lang/*.json keyed by a stable slug, so a missing translation
degrades to the English text rather than to a blank label or a raw key. The
active language is switched at runtime; widgets re-read their text through
retranslate() rather than being rebuilt, so the table keeps its selection and
any unsaved edits across a language change.
"""

from __future__ import annotations

import json
from pathlib import Path

LANG_DIR = Path(__file__).resolve().parent / "lang"

LANGUAGES = [("en", "ENGLISH"), ("uk", "УКРАЇНСЬКА")]


class Translator:
    def __init__(self, language: str = "en"):
        self._cache: dict[str, dict] = {}
        self.language = "en"
        self.set_language(language)

    def _load(self, language: str) -> dict:
        if language in self._cache:
            return self._cache[language]
        path = LANG_DIR / ("%s.json" % language)
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            data = {}
        self._cache[language] = data
        return data

    def set_language(self, language: str) -> None:
        codes = [c for c, _ in LANGUAGES]
        self.language = language if language in codes else "en"
        self._load(self.language)
        self._load("en")

    def __call__(self, key: str, **kwargs) -> str:
        return self.get(key, **kwargs)

    def get(self, key: str, **kwargs) -> str:
        text = self._load(self.language).get(key)
        if text is None:
            text = self._load("en").get(key, key)
        if kwargs:
            try:
                return text.format(**kwargs)
            except (KeyError, IndexError, ValueError):
                return text
        return text

    def missing_keys(self) -> list[str]:
        """Keys present in English but absent from the active language."""
        if self.language == "en":
            return []
        english = set(self._load("en"))
        current = set(self._load(self.language))
        return sorted(english - current)


_translator = Translator()


def translator() -> Translator:
    return _translator


def tr(key: str, **kwargs) -> str:
    return _translator.get(key, **kwargs)


def set_language(language: str) -> None:
    _translator.set_language(language)
