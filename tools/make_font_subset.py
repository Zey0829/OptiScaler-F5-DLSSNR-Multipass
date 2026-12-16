#!/usr/bin/env python3
"""Rebuild the menu's Chinese subset font (OptiScaler/menu/font/Zh-Regular.ttf) from a Noto Sans SC
variable font.

Characters taken:
  * everything non-ASCII in translations/zh-strings.json (keys and values);
  * ASCII printable (the subset is the fallback face next to the Latin UI faces);
  * GB2312 in full plus the CJK punctuation a Chinese UI writes, so a translation added later
    cannot outrun the font.

The source is not distributed with the repository; point --source at a Noto Sans SC variable
TTF (for example C:\\Windows\\Fonts\\NotoSansSC-VF.ttf when installed from the Microsoft Store).

Usage: python tools/make_font_subset.py [--check] [--source PATH] [--weight 400]
  --check reports codepoints the table needs and the current font lacks, and fails when the
  shipped font's OS/2 weight does not match --weight or, at the shipped weight 400, when the
  outline's 一 stroke height changed.
  --weight picks the variable-weight instance; the menu ships at 400.
Requires: pip install fonttools
"""
from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TABLE = ROOT / "translations" / "zh-strings.json"
SUBSET = ROOT / "OptiScaler" / "menu" / "font" / "Zh-Regular.ttf"
DEFAULT_SOURCE = Path(r"C:\Windows\Fonts\NotoSansSC-VF.ttf")

SHIPPED_WEIGHT = 400
# Height of the 一 glyph at weight 400, in 1000 font units; its stroke is the outline weight.
SHIPPED_STROKE_UNITS = 82
WEIGHT_STYLES = {
    100: "Thin",
    200: "ExtraLight",
    300: "Light",
    400: "Regular",
    500: "Medium",
    600: "SemiBold",
    700: "Bold",
    800: "ExtraBold",
    900: "Black",
}

# Punctuation a Chinese UI uses, whether or not the current table contains it: the next sentence
# must not outrun the font. Includes the full-width ASCII block and the lenticular brackets.
PUNCTUATION = (
    "·～…—–、。，；：！？（）【】《》「」『』〈〉〔〕〖〗‥※€™°±×÷≈≠≤≥∞′″←→↑↓‰"
    "／＼｜　“”‘’＂＇％＆＃＠＄＋－＊．０１２３４５６７８９＜＝＞＾＿｀｛｝［］"
)


def gb2312_chars() -> set[int]:
    """Every character GB2312 can encode (7,445 of them)."""
    chars: set[int] = set()
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                chars.add(ord(bytes([hi, lo]).decode("gb2312")))
            except UnicodeDecodeError:
                pass
    return chars


def font_codepoints(path: Path) -> set[int]:
    from fontTools.ttLib import TTFont

    with TTFont(path, fontNumber=0) as font:
        return set(font.getBestCmap().keys())


def needed_codepoints() -> set[int]:
    table = json.loads(TABLE.read_text(encoding="utf-8"))
    chars: set[int] = set(range(0x20, 0x7F))
    for text in list(table.values()) + list(table.keys()):
        for ch in text:
            if ord(ch) >= 0x80:
                chars.add(ord(ch))
    for ch in PUNCTUATION:
        chars.add(ord(ch))
    chars |= gb2312_chars()
    return chars


def probe_bounds(path: Path, chars: str = "一二十口") -> list[tuple[str, int, int]]:
    """Bounding boxes of a few probe glyphs; the stroke height of 一 is the stroke weight."""
    from fontTools.pens.boundsPen import BoundsPen
    from fontTools.ttLib import TTFont

    with TTFont(path, fontNumber=0) as font:
        cmap = font.getBestCmap()
        glyphs = font.getGlyphSet()
        out = []
        for ch in chars:
            name = cmap.get(ord(ch))
            if not name:
                out.append((ch, 0, 0))
                continue
            pen = BoundsPen(glyphs)
            glyphs[name].draw(pen)
            box = pen.bounds
            out.append((ch, int(box[2] - box[0]), int(box[3] - box[1])) if box else (ch, 0, 0))
        return out


def style_for(weight: int) -> str:
    if weight in WEIGHT_STYLES:
        return WEIGHT_STYLES[weight]
    return WEIGHT_STYLES[min(WEIGHT_STYLES, key=lambda known: abs(known - weight))]


def set_static_names(font, weight: int) -> None:
    """Replace the stale variable-font names ("NotoSansSC-Thin") with the instanced style."""
    style = style_for(weight)
    family = "Noto Sans SC"
    postscript = f"NotoSansSC-{style}"
    names = {
        1: family,
        2: style,
        3: f"2.004;ADBO;{postscript};ADOBE",
        4: f"{family} {style}",
        6: postscript,
        17: style,
    }
    name_table = font["name"]
    for record in list(name_table.names):
        if record.nameID in names:
            name_table.setName(names[record.nameID], record.nameID, record.platformID, record.platEncID,
                               record.langID)
    # A static instance has no variation axes; a leftover STAT table still describes the variable font.
    if "STAT" in font:
        del font["STAT"]


def check_font(weight: int) -> list[str]:
    from fontTools.ttLib import TTFont

    problems: list[str] = []
    probes = probe_bounds(SUBSET)
    print("weight:", "  ".join(f"{ch} {w}x{h}" for ch, w, h in probes))

    with TTFont(SUBSET, fontNumber=0) as font:
        weight_class = font["OS/2"].usWeightClass if "OS/2" in font else 0
        units_per_em = font["head"].unitsPerEm

    print(f"OS/2 weight: {weight_class}, expected {weight} ({units_per_em} units per em)")
    if weight_class != weight:
        problems.append(f"OS/2 usWeightClass is {weight_class}, expected {weight}")

    if weight == SHIPPED_WEIGHT:
        stroke = next((height for ch, _width, height in probes if ch == "一"), 0)
        expected = round(SHIPPED_STROKE_UNITS * units_per_em / 1000)
        if abs(stroke - expected) > 4:
            problems.append(f"the 一 stroke height is {stroke}, expected about {expected} at weight {weight}")

    return problems


def main() -> int:
    source = DEFAULT_SOURCE
    weight = 400
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--source" and i + 1 < len(args):
            source = Path(args[i + 1])
        elif arg == "--weight" and i + 1 < len(args):
            weight = int(args[i + 1])

    needed = needed_codepoints()
    have = font_codepoints(SUBSET)
    missing = sorted(needed - have)

    if "--check" in args:
        print(f"needed {len(needed)}, font {len(have)}, missing {len(missing)}")
        for code in missing:
            print(f"  U+{code:04X} {chr(code)!r}")
        problems = check_font(weight)
        for problem in problems:
            print("  !", problem)
        return 1 if missing or problems else 0

    if not source.exists():
        print(f"source font not found: {source} (pass --source)")
        return 2

    from fontTools import subset as font_subset
    from fontTools.ttLib import TTFont
    from fontTools.varLib.instancer import instantiateVariableFont

    with tempfile.TemporaryDirectory(prefix="optiscaler-font-") as work:
        instance = Path(work) / f"NotoSansSC-wght{weight}.ttf"

        # The menu draws one weight; pinning it keeps the subset small and renders identically.
        with TTFont(source, fontNumber=0) as font:
            if "fvar" in font:
                axes = {axis.axisTag: axis.defaultValue for axis in font["fvar"].axes}
                axes["wght"] = weight
                instantiateVariableFont(font, axes, inplace=True)
            set_static_names(font, weight)
            font.save(instance)

        options = font_subset.Options()
        options.name_IDs = ["*"]
        options.name_legacy = True
        options.layout_features = ["*"]
        options.notdef_outline = True
        options.recalc_bounds = True
        options.recalc_timestamp = False
        options.drop_tables += ["DSIG"]

        subsetter = font_subset.Subsetter(options=options)
        with TTFont(instance, fontNumber=0) as font:
            subsetter.populate(unicodes=sorted(needed))
            subsetter.subset(font)
            font.save(SUBSET)

    result = font_codepoints(SUBSET)
    still = sorted(needed - result)
    print(f"written: {SUBSET} ({SUBSET.stat().st_size:,} bytes, {len(result)} codepoints)")
    if still:
        print(f"STILL MISSING: {[hex(c) for c in still]}")
        return 1
    print("coverage: complete")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
