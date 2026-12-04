#!/usr/bin/env python3
"""Generate Desktop C++ and Android Jetpack Compose icon tables from design/icons/icons.json.

Single Source of Truth: design/icons/icons.json
Run from repository root:
    python tools/scripts/gen_icons.py           # regenerate both Desktop and Android
    python tools/scripts/gen_icons.py --desktop # Desktop only (CMake pre-build)
    python tools/scripts/gen_icons.py --android # Android only (Gradle pre-build)
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "design" / "icons" / "icons.json"
DESKTOP_OUT = ROOT / "apps" / "desktop" / "src" / "app" / "generated_icon_paths.hpp"
ANDROID_OUT = (
    ROOT / "apps" / "android" / "app" / "src" / "main" / "kotlin" / "stsync" / "android" / "ui" / "SharedIcons.kt"
)


def write_if_changed(path: Path, content: str) -> bool:
    if path.exists() and path.read_text(encoding="utf-8") == content:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return True


def generate_desktop(data: dict) -> str:
    icons = data["icons"]
    cases = []
    for item in icons:
        svg_markup = "".join(f'<path d="{p}"/>' for p in item["paths"])
        escaped = svg_markup.replace("\\", "\\\\").replace('"', '\\"')
        cases.append(f'        case Icon::k{item["id"]}:\n            return "{escaped}";')
    cases_body = "\n".join(cases)
    return f"""// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/icons/icons.json
// Regenerate via: python tools/scripts/gen_icons.py --desktop
#pragma once

#include "app/icons.hpp"

namespace stsync::desktop {{

inline const char* generatedIconSvgMarkup(Icon icon) {{
    switch (icon) {{
{cases_body}
    }}
    return "";
}}

}}  // namespace stsync::desktop
"""


def generate_android(data: dict) -> str:
    vb = float(data["viewBox"])
    sw = float(data["strokeWidth"])
    icons = data["icons"]

    enum_entries = ", ".join(item["id"] for item in icons)
    when_branches = []
    for item in icons:
        paths_literal = ",\n            ".join(json.dumps(p) for p in item["paths"])
        when_branches.append(
            f"        SharedIconId.{item['id']} -> listOf(\n            {paths_literal},\n        )"
        )
    when_body = "\n".join(when_branches)

    return f"""// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/icons/icons.json
// Regenerate via: python tools/scripts/gen_icons.py --android
package stsync.android.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

enum class SharedIconId {{ {enum_entries} }}

private fun sharedIconPathData(id: SharedIconId): List<String> = when (id) {{
{when_body}
}}

@Composable
fun SharedIcon(
    id: SharedIconId,
    tint: Color,
    modifier: Modifier = Modifier,
    size: Dp = 24.dp,
) {{
    val paths = remember(id) {{
        sharedIconPathData(id).map {{ data ->
            Path().also {{ target -> PathParser().parsePathString(data).toPath(target) }}
        }}
    }}
    Canvas(modifier.size(size)) {{
        val scale = this.size.minDimension / {vb}f
        val stroke = Stroke(
            width = {sw}f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        withTransform({{ scale(scaleX = scale, scaleY = scale, pivot = androidx.compose.ui.geometry.Offset.Zero) }}) {{
            paths.forEach {{ path ->
                drawPath(path = path, color = tint, style = stroke)
            }}
        }}
    }}
}}
"""


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate cross-platform icons from design/icons/icons.json")
    parser.add_argument("--desktop", action="store_true", help="Generate Desktop C++ icon paths header")
    parser.add_argument("--android", action="store_true", help="Generate Android SharedIcons.kt")
    args = parser.parse_args()

    run_desktop = args.desktop or (not args.desktop and not args.android)
    run_android = args.android or (not args.desktop and not args.android)

    data = json.loads(MANIFEST.read_text(encoding="utf-8"))
    count = len(data["icons"])
    if run_desktop:
        changed = write_if_changed(DESKTOP_OUT, generate_desktop(data))
        status = "updated" if changed else "up-to-date"
        print(f"[desktop] {DESKTOP_OUT} ({count} icons, {status})")
    if run_android:
        changed = write_if_changed(ANDROID_OUT, generate_android(data))
        status = "updated" if changed else "up-to-date"
        print(f"[android] {ANDROID_OUT} ({count} icons, {status})")


if __name__ == "__main__":
    main()
