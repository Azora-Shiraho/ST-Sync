#!/usr/bin/env python3
"""
Generate platform-native color preset tables from design/themes/presets.json.

Single source of truth:
  design/themes/presets.json

Outputs:
  - Desktop (Qt C++):  apps/desktop/src/app/generated_color_presets.hpp
  - Android (Compose): apps/android/app/src/main/kotlin/stsync/android/ui/GeneratedColorPresets.kt

Usage:
  python tools/scripts/gen_themes.py              # generate both
  python tools/scripts/gen_themes.py --desktop    # desktop only
  python tools/scripts/gen_themes.py --android    # android only
  python tools/scripts/gen_themes.py --check      # fail if outputs are stale
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
MANIFEST = REPO_ROOT / "design" / "themes" / "presets.json"
DESKTOP_OUT = REPO_ROOT / "apps" / "desktop" / "src" / "app" / "generated_color_presets.hpp"
ANDROID_OUT = (
    REPO_ROOT
    / "apps"
    / "android"
    / "app"
    / "src"
    / "main"
    / "kotlin"
    / "stsync"
    / "android"
    / "ui"
    / "GeneratedColorPresets.kt"
)


def parse_hex(color: str) -> tuple[int, int, int, int]:
    """Parse #RRGGBB or #AARRGGBB into (r, g, b, a)."""
    s = color.strip().lstrip("#")
    if len(s) == 6:
        r, g, b = int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16)
        return (r, g, b, 255)
    if len(s) == 8:
        a, r, g, b = int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16), int(s[6:8], 16)
        return (r, g, b, a)
    raise ValueError(f"Unsupported color format: {color!r} (expected #RRGGBB or #AARRGGBB)")


def qt_color(color: str) -> str:
    r, g, b, a = parse_hex(color)
    if a == 255:
        return f"QColor(0x{r:02X}, 0x{g:02X}, 0x{b:02X})"
    return f"QColor(0x{r:02X}, 0x{g:02X}, 0x{b:02X}, {a})"


def kt_color(color: str) -> str:
    r, g, b, a = parse_hex(color)
    return f"Color(0x{a:02X}{r:02X}{g:02X}{b:02X})"


def adjust_rgb(color: str, factor: float) -> str:
    r, g, b, _ = parse_hex(color)
    if factor >= 1.0:
        f = factor - 1.0
        r = min(255, round(r + (255 - r) * f))
        g = min(255, round(g + (255 - g) * f))
        b = min(255, round(b + (255 - b) * f))
    else:
        r = max(0, round(r * factor))
        g = max(0, round(g * factor))
        b = max(0, round(b * factor))
    return f"#{r:02X}{g:02X}{b:02X}"


def with_alpha(color: str, alpha: int) -> str:
    r, g, b, _ = parse_hex(color)
    return f"#{alpha:02X}{r:02X}{g:02X}{b:02X}"


def c_str(text: str) -> str:
    escaped = text.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


DESKTOP_TOKEN_FIELDS = [
    "window",
    "sidebar",
    "toolbar",
    "surface",
    "surfaceRaised",
    "surfaceSunken",
    "border",
    "borderStrong",
    "textPrimary",
    "textSecondary",
    "textDisabled",
    "textOnAccent",
    "accent",
    "accentHover",
    "accentPressed",
    "accentSoft",
    "selection",
    "success",
    "successSoft",
    "warning",
    "warningSoft",
    "danger",
    "dangerSoft",
    "info",
    "infoSoft",
]


def resolve_desktop_mode(mode: dict, dark: bool) -> dict[str, str]:
    out = dict(mode)
    accent = out.get("accent")
    if accent:
        out.setdefault("accentHover", adjust_rgb(accent, 1.18 if dark else 0.85))
        out.setdefault("accentPressed", adjust_rgb(accent, 0.85 if dark else 0.72))
        out.setdefault("accentSoft", with_alpha(accent, 44 if dark else 28))
        if not dark:
            out.setdefault("selection", with_alpha(accent, 36))
    return out


def generate_desktop(data: dict) -> str:
    presets = data["presets"]
    lines: list[str] = [
        "// GENERATED FILE - DO NOT EDIT BY HAND.",
        "// Source of truth: design/themes/presets.json",
        "// Regenerate via: python tools/scripts/gen_themes.py --desktop",
        "#pragma once",
        "",
        "#include <QColor>",
        "#include <array>",
        "#include <cstddef>",
        "",
        '#include "app/tokens.hpp"',
        "",
        "namespace stsync::desktop {",
        "",
        "enum class ColorPreset {",
    ]
    for p in presets:
        lines.append(f"    k{p['id']},")
    lines.extend([
        "};",
        "",
        f"inline constexpr int kColorPresetCount = {len(presets)};",
        "",
        "struct ColorPresetMeta {",
        "    ColorPreset preset;",
        "    const char* key;",
        "    const char* label;",
        "    QColor swatchBgLight;",
        "    QColor swatchBgDark;",
        "    QColor swatchAccentLight;",
        "    QColor swatchAccentDark;",
        "    const char* trayBgTop;",
        "    const char* trayBgBottom;",
        "    const char* trayFg;",
        "    const char* trayBorder;",
        "};",
        "",
        "inline const std::array<ColorPresetMeta, kColorPresetCount>& colorPresetCatalog() {",
        "    static const std::array<ColorPresetMeta, kColorPresetCount> kCatalog = {{",
    ])
    for p in presets:
        sw = p.get("swatch", {})
        bg_l = sw.get("bgLight", p["light"]["window"])
        bg_d = sw.get("bgDark", p["dark"]["window"])
        ac_l = sw.get("accentLight", p["light"]["accent"])
        ac_d = sw.get("accentDark", p["dark"]["accent"])
        tray = p.get("tray", {})
        tray_top = tray.get("bgTop", adjust_rgb(p["light"]["accent"], 1.15))
        tray_bot = tray.get("bgBottom", p["light"]["accent"])
        tray_fg = tray.get("fg", p["light"].get("textOnAccent", "#FFFFFF"))
        tray_border = tray.get("border", "")
        lines.append(
            f"        {{ColorPreset::k{p['id']}, {c_str(p['key'])}, {c_str(p['label'])}, "
            f"{qt_color(bg_l)}, {qt_color(bg_d)}, {qt_color(ac_l)}, {qt_color(ac_d)}, "
            f"{c_str(tray_top)}, {c_str(tray_bot)}, {c_str(tray_fg)}, {c_str(tray_border)}}},"
        )
    lines.extend([
        "    }};",
        "    return kCatalog;",
        "}",
        "",
        "inline const ColorPresetMeta& colorPresetMeta(ColorPreset preset) {",
        "    const auto& catalog = colorPresetCatalog();",
        "    const int idx = static_cast<int>(preset);",
        "    if (idx >= 0 && idx < kColorPresetCount) {",
        "        return catalog[static_cast<std::size_t>(idx)];",
        "    }",
        "    return catalog[0];",
        "}",
        "",
        "inline void applyGeneratedPresetColors(ThemeTokens& t, ColorPreset preset, bool dark) {",
        "    switch (preset) {",
    ])
    for p in presets:
        lines.append(f"        case ColorPreset::k{p['id']}:")
        lines.append("            if (!dark) {")
        light = resolve_desktop_mode(p["light"], dark=False)
        for field in DESKTOP_TOKEN_FIELDS:
            if field in light:
                lines.append(f"                t.{field} = {qt_color(light[field])};")
        if "accent" in light:
            lines.append("                t.focus = t.accentHover;" if light.get("focusHover") else "                t.focus = t.accent;")
        lines.append("            } else {")
        dark_m = resolve_desktop_mode(p["dark"], dark=True)
        for field in DESKTOP_TOKEN_FIELDS:
            if field in dark_m:
                lines.append(f"                t.{field} = {qt_color(dark_m[field])};")
        if "accent" in dark_m:
            lines.append("                t.focus = t.accentHover;" if dark_m.get("focusHover") else "                t.focus = t.accent;")
        lines.append("            }")
        lines.append("            break;")
    lines.extend([
        "    }",
        "}",
        "",
        "}  // namespace stsync::desktop",
        "",
    ])
    return "\n".join(lines)


def generate_android(data: dict) -> str:
    presets = data["presets"]
    lines: list[str] = [
        "// GENERATED FILE - DO NOT EDIT BY HAND.",
        "// Source of truth: design/themes/presets.json",
        "// Regenerate via: python tools/scripts/gen_themes.py --android",
        "package stsync.android.ui",
        "",
        "import androidx.compose.ui.graphics.Color",
        "",
        "enum class ColorPreset(",
        "    val key: String,",
        "    val label: String,",
        "    val previewLight: Color,",
        "    val previewDark: Color,",
        ") {",
    ]
    for i, p in enumerate(presets):
        sep = ";" if i == len(presets) - 1 else ","
        lines.append(
            f'    {p["id"]}({c_str(p["key"])}, {c_str(p["label"])}, '
            f'{kt_color(p["light"]["accent"])}, {kt_color(p["dark"]["accent"])}){sep}'
        )
    lines.extend([
        "",
        "    companion object {",
        f'        fun fromKey(key: String): ColorPreset = entries.firstOrNull {{ it.key == key }} ?: {presets[0]["id"]}',
        "    }",
        "}",
        "",
        "fun paletteForPreset(preset: ColorPreset, dark: Boolean): GlassPalette = when (preset) {",
    ])

    def emit_kt_copy(mode: dict, dark: bool) -> list[str]:
        base = "GlassPalette.Dark" if dark else "GlassPalette.Light"
        args: list[str] = []
        win = mode.get("window")
        if win:
            args.append(f"backgroundTop = {kt_color(win)}")
            args.append(f"backgroundBottom = {kt_color(win)}")
            args.append(f"solidBackground = {kt_color(win)}")
        if "surface" in mode:
            args.append(f"solidSurface = {kt_color(mode['surface'])}")
        if "border" in mode:
            args.append(f"hairline = {kt_color(mode['border'])}")
        if "textPrimary" in mode:
            args.append(f"textPrimary = {kt_color(mode['textPrimary'])}")
        if "textSecondary" in mode:
            args.append(f"textSecondary = {kt_color(mode['textSecondary'])}")
        if "accent" in mode:
            args.append(f"accent = {kt_color(mode['accent'])}")
        if "textOnAccent" in mode:
            args.append(f"onAccent = {kt_color(mode['textOnAccent'])}")
        for k in ("success", "warning", "danger", "disabledBg", "disabledText"):
            if k in mode:
                args.append(f"{k} = {kt_color(mode[k])}")
        sw_on = mode.get("switchOnTrack", mode.get("accent"))
        if sw_on:
            args.append(f"switchOnTrack = {kt_color(sw_on)}")
        if "switchOffTrack" in mode:
            args.append(f"switchOffTrack = {kt_color(mode['switchOffTrack'])}")
        sw_thumb = mode.get("switchThumb", mode.get("textOnAccent"))
        if sw_thumb:
            args.append(f"switchThumb = {kt_color(sw_thumb)}")
        out = [f"{base}.copy("]
        for a in args:
            out.append(f"        {a},")
        out.append("    )")
        return out

    for p in presets:
        light_block = emit_kt_copy(p["light"], dark=False)
        dark_block = emit_kt_copy(p["dark"], dark=True)
        lines.append(f"    ColorPreset.{p['id']} -> if (!dark) {light_block[0]}")
        lines.extend(light_block[1:-1])
        lines.append(f"    ) else {dark_block[0]}")
        lines.extend(dark_block[1:])
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def write_or_check(path: Path, content: str, check_only: bool, label: str, count: int) -> bool:
    existing = path.read_text(encoding="utf-8") if path.exists() else None
    if existing == content:
        print(f"[{label}] {path} ({count} presets, up-to-date)")
        return True
    if check_only:
        print(f"[{label}] OUT OF DATE: {path} (run python tools/scripts/gen_themes.py)", file=sys.stderr)
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    print(f"[{label}] {path} ({count} presets, updated)")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate cross-platform ST-Sync color presets.")
    parser.add_argument("--desktop", action="store_true", help="Generate desktop header only")
    parser.add_argument("--android", action="store_true", help="Generate android kotlin only")
    parser.add_argument("--check", action="store_true", help="Check if generated files are up-to-date")
    args = parser.parse_args()

    do_desktop = args.desktop or (not args.desktop and not args.android)
    do_android = args.android or (not args.desktop and not args.android)

    data = json.loads(MANIFEST.read_text(encoding="utf-8"))
    count = len(data["presets"])
    ok = True
    if do_desktop:
        ok = write_or_check(DESKTOP_OUT, generate_desktop(data), args.check, "desktop", count) and ok
    if do_android:
        ok = write_or_check(ANDROID_OUT, generate_android(data), args.check, "android", count) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
