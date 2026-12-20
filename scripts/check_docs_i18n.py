"""Validate the public documentation inventory and navigation offline."""

import json
import re
import sys
from pathlib import Path
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[1]
PAGES = json.loads((ROOT / "docs/localization.json").read_text(encoding="utf-8"))
LANGUAGES = {"": "English", ".ru": "Русский", ".lv": "Latviešu"}
VARIANTS = {
    (ROOT / page).with_suffix(lang + ".md"): lang
    for page in PAGES
    for lang in LANGUAGES
}
FENCE = re.compile(r"(?ms)^ *```([^\n]*)\n(.*?)^ *``` *$")


def examples(text: str) -> set[str]:
    """Collect shell and Python instructions, ignoring comments and indentation."""
    return {
        line.partition("#")[0].strip()
        for syntax, body in FENCE.findall(text)
        if syntax in {"bash", "sh", "console", "python"}
        for line in body.splitlines()
        if line.partition("#")[0].strip()
    }


def links(path: Path, lang: str, prose: str) -> list[str]:
    """Check page selectors, local assets and links to other topics."""
    errors = []
    stem = path.stem.removesuffix(lang)
    for code, label in LANGUAGES.items():
        target = stem + code + ".md"
        if code == lang:
            valid = f"**{label}**" in prose
        else:
            valid = f"[{label}](./{target})" in prose or f"[{label}]({target})" in prose
        if not valid:
            errors.append(f"missing language selector for {label}")
    for href in re.findall(r"\]\(([^\s)]+)", prose):
        url = urlsplit(href)
        if url.scheme or url.netloc or not url.path:
            continue
        linked = (path.parent / unquote(url.path)).resolve()
        if not linked.is_relative_to(ROOT) or not linked.exists():
            errors.append(f"broken link {href}")
        elif linked in VARIANTS and VARIANTS[linked] != lang:
            other = VARIANTS[linked]
            if linked.parent != path.parent or linked.stem.removesuffix(other) != stem:
                errors.append(f"wrong language {href}")
    return errors


def check() -> None:
    """Collect all missing pages, navigation defects and divergent examples."""
    errors = [
        f"{translation.relative_to(ROOT)}: missing from inventory"
        for folder in {page.parent for page in VARIANTS}
        for pattern in ("*.ru.md", "*.lv.md")
        for translation in folder.glob(pattern)
        if translation not in VARIANTS
    ]
    for path, lang in VARIANTS.items():
        name = path.relative_to(ROOT)
        if not path.is_file():
            errors.append(f"{name}: missing translation")
            continue
        text = path.read_text(encoding="utf-8")
        prose = FENCE.sub("", text)
        if not re.search(r"(?m)^# .+", prose) or not re.search(
            r"(?m)^(?!.*Latviešu)[^#\s]", prose
        ):
            errors.append(f"{name}: missing title or body")
        errors.extend(f"{name}: {error}" for error in links(path, lang, prose))
        original = path.with_name(path.stem.removesuffix(lang) + ".md")
        if lang and original.exists():
            difference = examples(text) ^ examples(original.read_text(encoding="utf-8"))
            if difference:
                errors.append(
                    f"{name}: example differs from English: {min(difference)}"
                )
    if errors:
        raise SystemExit("\n".join(errors))
    sys.stdout.write(f"Checked {len(PAGES)} topics in {len(LANGUAGES)} languages.\n")


if __name__ == "__main__":
    check()
