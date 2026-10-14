"""Objective checks on the desktop evidence screenshots.

The Lead cannot view images with its own model, so this script derives the
properties that matter for the DG9 interface check: real window size, whether
the surface is actually painted, and whether the light and dark themes differ in
luminance the way the token tables claim.
"""

import pathlib
import sys

import numpy as np
from PIL import Image

EVIDENCE = (
    pathlib.Path(__file__).resolve().parents[2] / "build" / "evidence" / "desktop"
)


def analyse(path: pathlib.Path) -> str:
    with Image.open(path) as image:
        width, height = image.size
        small = np.asarray(image.convert("RGB").resize((160, 100)), dtype=np.float64)
        colours = len(np.unique(np.asarray(image.convert("RGB").resize((320, 200))).reshape(-1, 3), axis=0))
    luminance = small @ np.array([0.299, 0.587, 0.114])
    dark = float(np.mean(luminance < 64))
    light = float(np.mean(luminance > 200))
    return (
        f"{path.name}: {width}x{height} 亮度={luminance.mean():5.1f} "
        f"暗像素={dark:5.1%} 亮像素={light:5.1%} 取色数={colours}"
    )


def main() -> int:
    shots = sorted(EVIDENCE.glob("*.png"))
    if not shots:
        print("no screenshots found", file=sys.stderr)
        return 1
    report = [analyse(shot) for shot in shots]
    if len(sys.argv) > 1:
        # Written here, in UTF-8, so a console code page cannot mangle the text.
        pathlib.Path(sys.argv[1]).write_text("\n".join(report) + "\n", encoding="utf-8")
        print(f"{len(report)} screenshot(s) analysed -> {sys.argv[1]}")
    else:
        print("\n".join(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())