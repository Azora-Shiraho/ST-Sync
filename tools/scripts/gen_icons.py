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


def collect_paths(item: dict) -> list[str]:
    if "parts" in item:
        out: list[str] = []
        for part in item["parts"]:
            out.extend(part.get("paths", []))
        return out
    return list(item.get("paths", []))


def generate_desktop(data: dict) -> str:
    icons = data["icons"]
    cases = []
    parts_defs = []
    parts_cases = []

    for item in icons:
        all_paths = collect_paths(item)
        svg_markup = "".join(f'<path d="{p}"/>' for p in all_paths)
        escaped = svg_markup.replace("\\", "\\\\").replace('"', '\\"')
        cases.append(f'        case Icon::k{item["id"]}:\n            return "{escaped}";')

        if "parts" in item and item["parts"]:
            arr_name = f'kParts_{item["id"]}'
            entries = []
            for part in item["parts"]:
                p_svg = "".join(f'<path d="{p}"/>' for p in part.get("paths", []))
                p_esc = p_svg.replace("\\", "\\\\").replace('"', '\\"')
                pivot = part.get("pivot", [12.0, 12.0])
                hover = part.get("hover", {})
                press = part.get("press", {})
                entries.append(
                    f'        {{"{p_esc}", '
                    f'{float(pivot[0])}f, {float(pivot[1])}f, '
                    f'{float(hover.get("dx", 0.0))}f, {float(hover.get("dy", 0.0))}f, '
                    f'{float(hover.get("rotate", 0.0))}f, {float(hover.get("scale", 1.0))}f, '
                    f'{float(press.get("dx", 0.0))}f, {float(press.get("dy", 0.0))}f, '
                    f'{float(press.get("rotate", 0.0))}f, {float(press.get("scale", 1.0))}f}}'
                )
            parts_defs.append(
                f"    static constexpr GeneratedIconPart {arr_name}[] = {{\n"
                + ",\n".join(entries)
                + "\n    };"
            )
            parts_cases.append(
                f'        case Icon::k{item["id"]}:\n'
                f'            *countOut = {len(entries)};\n'
                f'            return {arr_name};'
            )

    cases_body = "\n".join(cases)
    parts_defs_body = "\n".join(parts_defs)
    parts_cases_body = "\n".join(parts_cases)
    return f"""// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/icons/icons.json
// Regenerate via: python tools/scripts/gen_icons.py --desktop
#pragma once

#include "app/icons.hpp"

namespace stsync::desktop {{

struct GeneratedIconPart {{
    const char* svgMarkup;
    float pivotX;
    float pivotY;
    float hoverDx;
    float hoverDy;
    float hoverRotate;
    float hoverScale;
    float pressDx;
    float pressDy;
    float pressRotate;
    float pressScale;
}};

inline const char* generatedIconSvgMarkup(Icon icon) {{
    switch (icon) {{
{cases_body}
    }}
    return "";
}}

inline const GeneratedIconPart* generatedIconParts(Icon icon, int* countOut) {{
    if (countOut == nullptr) return nullptr;
{parts_defs_body}
    switch (icon) {{
{parts_cases_body}
        default:
            *countOut = 0;
            return nullptr;
    }}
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
        if "parts" in item and item["parts"]:
            part_strs = []
            for part in item["parts"]:
                p_list = ", ".join(json.dumps(p) for p in part.get("paths", []))
                pivot = part.get("pivot", [12.0, 12.0])
                hover = part.get("hover", {})
                part_strs.append(
                    f"SharedIconPart(listOf({p_list}), "
                    f"{float(pivot[0])}f, {float(pivot[1])}f, "
                    f"{float(hover.get('dx', 0.0))}f, {float(hover.get('dy', 0.0))}f, "
                    f"{float(hover.get('rotate', 0.0))}f, {float(hover.get('scale', 1.0))}f)"
                )
            parts_literal = ",\n            ".join(part_strs)
            when_branches.append(
                f"        SharedIconId.{item['id']} -> listOf(\n            {parts_literal},\n        )"
            )
        else:
            p_list = ", ".join(json.dumps(p) for p in collect_paths(item))
            when_branches.append(
                f"        SharedIconId.{item['id']} -> listOf(\n            SharedIconPart(listOf({p_list})),\n        )"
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
import androidx.compose.ui.geometry.Offset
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

private data class SharedIconPart(
    val paths: List<String>,
    val pivotX: Float = 12f,
    val pivotY: Float = 12f,
    val dx: Float = 0f,
    val dy: Float = 0f,
    val rotate: Float = 0f,
    val scale: Float = 1f,
)

private fun sharedIconParts(id: SharedIconId): List<SharedIconPart> = when (id) {{
{when_body}
}}

@Composable
fun SharedIcon(
    id: SharedIconId,
    tint: Color,
    modifier: Modifier = Modifier,
    size: Dp = 24.dp,
    motionProgress: Float = 0f,
    reduceMotion: Boolean = false,
) {{
    val parsedParts = remember(id) {{
        sharedIconParts(id).map {{ part ->
            part to part.paths.map {{ data ->
                Path().also {{ target -> PathParser().parsePathString(data).toPath(target) }}
            }}
        }}
    }}
    val t = if (reduceMotion) 0f else motionProgress.coerceIn(-0.25f, 1.25f)
    Canvas(modifier.size(size)) {{
        val scaleFactor = this.size.minDimension / {vb}f
        val stroke = Stroke(
            width = {sw}f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        withTransform({{ scale(scaleX = scaleFactor, scaleY = scaleFactor, pivot = Offset.Zero) }}) {{
            parsedParts.forEach {{ (part, paths) ->
                val partDx = part.dx * t
                val partDy = part.dy * t
                val partRot = part.rotate * t
                val partScale = 1f + (part.scale - 1f) * t
                withTransform({{
                    if (partDx != 0f || partDy != 0f) translate(left = partDx, top = partDy)
                    if (partRot != 0f) rotate(degrees = partRot, pivot = Offset(part.pivotX, part.pivotY))
                    if (partScale != 1f) scale(scaleX = partScale, scaleY = partScale, pivot = Offset(part.pivotX, part.pivotY))
                }}) {{
                    paths.forEach {{ path ->
                        drawPath(path = path, color = tint, style = stroke)
                    }}
                }}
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
