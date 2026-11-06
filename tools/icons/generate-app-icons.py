#!/usr/bin/env python3
"""Generate launcher assets from the approved SVG with the Qt SVG renderer.

Run from any directory. --check regenerates in a temporary directory and compares
all outputs without modifying the checkout. Python uses only its standard library.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
from pathlib import Path
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
SOURCE = Path("assets/branding/ST-Sync-02-Relay.svg")
DESKTOP = Path("apps/desktop/resources/icons")
ANDROID = Path("apps/android/app/src/main/res")
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512)
DENSITIES = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
NS = {"svg": "http://www.w3.org/2000/svg"}
ANDROID_NS = "http://schemas.android.com/apk/res/android"


def write(root: Path, relative: Path, data: bytes) -> None:
    destination = root / relative
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)


def generate(root: Path, renderer: str) -> list[Path]:
    source = ROOT / SOURCE
    svg = ET.parse(source).getroot()
    assert svg.attrib["viewBox"] == "0 0 512 512"
    background = svg.find("svg:rect", NS)
    mark = svg.find("svg:g", NS)
    assert background is not None and mark is not None
    paths = mark.findall("svg:path", NS)
    assert len(paths) == 2
    assert "transform" not in paths[0].attrib
    assert paths[1].attrib["transform"] == "rotate(180 256 256)"
    color = background.attrib["fill"]
    ink = mark.attrib["fill"]
    outputs: list[Path] = []

    def emit(relative: Path, data: bytes | str) -> None:
        write(root, relative, data.encode() if isinstance(data, str) else data)
        outputs.append(relative)

    def raster(svg_file: Path, size: int, relative: Path) -> None:
        destination = root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([renderer, str(svg_file), str(destination), str(size)], check=True)
        outputs.append(relative)

    for size in SIZES:
        raster(source, size, DESKTOP / f"stsync-{size}.png")

    # Each entry is a native-size 32-bit PNG, supported by Windows Vista and later.
    frames = [(size, (root / DESKTOP / f"stsync-{size}.png").read_bytes())
              for size in SIZES if size <= 256]
    offset = 6 + 16 * len(frames)
    entries = bytearray(struct.pack("<HHH", 0, 1, len(frames)))
    for size, data in frames:
        entries.extend(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0,
                                   1, 32, len(data), offset))
        offset += len(data)
    emit(DESKTOP / "stsync.ico", bytes(entries) + b"".join(data for _, data in frames))

    # Round launchers get a circular background, not a round crop of a rounded tile.
    round_svg = deepcopy(svg)
    round_background = round_svg.find("svg:rect", NS)
    assert round_background is not None
    round_background.set("rx", "256")
    with tempfile.TemporaryDirectory(prefix="stsync-round-icon-") as temporary:
        round_file = Path(temporary) / "round.svg"
        ET.ElementTree(round_svg).write(round_file)
        for density, size in DENSITIES.items():
            raster(source, size, ANDROID / f"mipmap-{density}/ic_launcher.png")
            raster(round_file, size, ANDROID / f"mipmap-{density}/ic_launcher_round.png")

    # The original 512-unit tile maps to the central 72 dp of the 108 dp canvas.
    # Padding changes the platform mask only; both approved path shapes stay intact.
    def vector(fill: str) -> str:
        return f'''<?xml version="1.0" encoding="utf-8"?>
<!-- Generated from assets/branding/ST-Sync-02-Relay.svg. -->
<vector xmlns:android="{ANDROID_NS}"
    android:width="108dp" android:height="108dp"
    android:viewportWidth="768" android:viewportHeight="768">
    <group android:translateX="128" android:translateY="128">
        <path android:fillColor="{fill}" android:pathData="{paths[0].attrib['d']}" />
        <group android:rotation="180" android:pivotX="256" android:pivotY="256">
            <path android:fillColor="{fill}" android:pathData="{paths[1].attrib['d']}" />
        </group>
    </group>
</vector>
'''

    emit(ANDROID / "drawable/ic_launcher_foreground.xml", vector(ink))
    emit(ANDROID / "drawable/ic_launcher_monochrome.xml", vector("#000000"))
    emit(ANDROID / "values/ic_launcher_background.xml", f'''<?xml version="1.0" encoding="utf-8"?>
<resources>
    <color name="ic_launcher_background">{color}</color>
</resources>
''')
    for qualifier in ("v26", "v33"):
        monochrome = '\n    <monochrome android:drawable="@drawable/ic_launcher_monochrome" />' if qualifier == "v33" else ""
        adaptive = f'''<?xml version="1.0" encoding="utf-8"?>
<adaptive-icon xmlns:android="{ANDROID_NS}">
    <background android:drawable="@color/ic_launcher_background" />
    <foreground android:drawable="@drawable/ic_launcher_foreground" />{monochrome}
</adaptive-icon>
'''
        for name in ("ic_launcher", "ic_launcher_round"):
            emit(ANDROID / f"mipmap-anydpi-{qualifier}/{name}.xml", adaptive)
    return outputs


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer", required=True, help="Path to the built stsync_icon_renderer")
    parser.add_argument("--check", action="store_true", help="Verify reproducible generated assets")
    args = parser.parse_args()
    if args.check:
        with tempfile.TemporaryDirectory(prefix="stsync-icon-check-") as temporary:
            directory = Path(temporary)
            outputs = generate(directory, args.renderer)
            changed = [str(path) for path in outputs
                       if not (ROOT / path).is_file()
                       or (ROOT / path).read_bytes() != (directory / path).read_bytes()]
        if changed:
            raise SystemExit("Generated icons differ: " + ", ".join(changed))
        print(f"PASS: {len(outputs)} generated icon assets match the approved SVG")
    else:
        outputs = generate(ROOT, args.renderer)
        print(f"Generated {len(outputs)} application icon assets")


if __name__ == "__main__":
    main()
