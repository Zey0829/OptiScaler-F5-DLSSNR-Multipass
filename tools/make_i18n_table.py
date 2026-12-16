#!/usr/bin/env python3
"""Write OptiScaler/menu/i18n_strings.inc from translations/zh-strings.json.

The JSON is one object: English key -> Simplified Chinese. The table is written sorted, as
{ "English", u8"Chinese" } rows and UTF-8 with BOM (MSVC decodes the u8 literals the same way).
Run from the repository root:  python tools/make_i18n_table.py
Exit code 1 when an entry loses or changes a printf conversion or a "##widget-id" suffix.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "translations" / "zh-strings.json"
TABLE = ROOT / "OptiScaler" / "menu" / "i18n_strings.inc"

FMT_RE = re.compile(r"%(?:%|[-+#0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z|j|t|L)?[diuoxXfFeEgGaAcspn])")


def specifiers(text: str) -> list[str]:
    return [m.group(0) for m in FMT_RE.finditer(text)]


def id_suffix(text: str) -> str:
    idx = text.find("##")
    return "" if idx < 0 else text[idx:]


def c_escape(text: str) -> str:
    out = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        else:
            out.append(ch)
    return "".join(out)


def main() -> int:
    pairs: dict[str, str] = json.loads(SOURCE.read_text(encoding="utf-8"))
    problems = []
    for en, zh in pairs.items():
        if not isinstance(zh, str) or not zh.strip():
            problems.append(f"empty translation: {en[:70]!r}")
            continue
        if specifiers(en) != specifiers(zh):
            problems.append(f"format specifiers differ: {en[:70]!r} -> {zh[:70]!r}")
        suffix = id_suffix(en)
        if suffix and not zh.endswith(suffix):
            problems.append(f"widget id lost: {en[:70]!r} -> {zh[:70]!r}")
    if problems:
        print(f"PROBLEMS: {len(problems)}")
        for p in problems[:40]:
            print("  x", p)
        return 1

    lines = [
        "// Generated from translations/zh-strings.json. Do not edit by hand.",
        "// Each entry: { English key as ImGui passes it, Simplified Chinese shown to the player }.",
        "// UTF-8 with BOM so MSVC decodes the u8 literals correctly.",
    ]
    for en, zh in sorted(pairs.items()):
        lines.append(f'    {{ "{c_escape(en)}", u8"{c_escape(zh)}" }},')
    TABLE.write_text("\n".join(lines) + "\n", encoding="utf-8-sig")
    print(f"table : {TABLE.relative_to(ROOT)} ({len(pairs)} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
