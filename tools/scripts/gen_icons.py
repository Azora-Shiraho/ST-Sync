#!/usr/bin/env python3
"""Generate Android Jetpack Compose SharedIcons.kt from design/icons/icons.json.

Single Source of Truth: design/icons/icons.json
Run from repository root:
    python tools/scripts/gen_icons.py
"""

from __future__ import annotations

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "design" / "icons" / "icons.json"
ANDROID_OUT = ROOT / "apps" / "android" / "app" / "src" / "main" / "kotlin" / "stsync" / "android" / "ui" / "SharedIcons.kt"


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
// Regenerate via: python tools/scripts/gen_icons.py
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
    data = json.loads(MANIFEST.read_text(encoding="utf-8"))
    ANDROID_OUT.write_text(generate_android(data), encoding="utf-8")
    print(f"Generated {ANDROID_OUT} ({len(data['icons'])} icons)")


if __name__ == "__main__":
    main()
