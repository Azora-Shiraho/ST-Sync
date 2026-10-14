#!/usr/bin/env python3
"""Fetch a pinned Qt 6 SDK for Windows from the official Qt repository.

This script exists because the Qt maintenance tool expects an interactive
account, and because the pinned version must stay reproducible for ST-Sync
build evidence. It reads Updates.xml for the requested arch, downloads only
the listed base archives, checks each SHA-1, and extracts them so that the
layout becomes <target>/<version>/msvc2022_64.

Usage:
    python install-qt-windows.py --version 6.11.2 --arch win64_msvc2022_64 \
        --target D:\\Qt
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
import tempfile
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop"

# Archives of the Qt base package. Excluded on purpose: qtdeclarative and
# qtdoc are not used by the Qt Widgets desktop application.
ARCHIVE_ALLOWLIST = (
    "qtbase-",
    "qtsvg-",
    "qttools-",
    "qttranslations-",
    "d3dcompiler_47-",
    "opengl32sw-",
)


def repo_folder(version: str, arch: str) -> str:
    """'6.11.2', 'win64_msvc2022_64' -> 'qt6_6112/qt6_6112_msvc2022_64'."""
    major, minor, patch = version.split(".")
    folder = f"qt{major}_{major}{minor}{patch}"
    return f"{folder}/{folder}_{arch_suffix(arch)}"


def arch_suffix(arch: str) -> str:
    for prefix in ("win64_", "win32_"):
        if arch.startswith(prefix):
            return arch[len(prefix) :]
    return arch


def fetch(url: str, timeout: int = 120) -> bytes:
    with urllib.request.urlopen(url, timeout=timeout) as response:
        return response.read()


def download(url: str, destination: Path, expected_sha1: str | None) -> None:
    print(f"  download {url.rsplit('/', 1)[-1]}")
    with urllib.request.urlopen(url, timeout=600) as response, destination.open("wb") as handle:
        shutil.copyfileobj(response, handle, length=1 << 20)
    if expected_sha1:
        digest = hashlib.sha1()
        with destination.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b""):
                digest.update(chunk)
        actual = digest.hexdigest()
        if actual.lower() != expected_sha1.lower():
            raise RuntimeError(
                f"SHA-1 mismatch for {destination.name}: {actual} != {expected_sha1}"
            )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--arch", default="win64_msvc2022_64")
    parser.add_argument("--target", required=True)
    parser.add_argument("--package", default=None)
    parser.add_argument("--keep-archives", action="store_true")
    args = parser.parse_args()

    package = args.package or f"qt.qt{package_version(args.version)}.{args.arch}"
    base = f"{REPO_ROOT}/{repo_folder(args.version, args.arch)}"

    print(f"repository : {base}")
    updates = ET.fromstring(fetch(f"{base}/Updates.xml"))
    node = find_package(updates, package)
    if node is None:
        print(f"package {package} not found in Updates.xml", file=sys.stderr)
        return 2

    version_stamp = node.findtext("Version")
    archives = [
        name.strip()
        for name in (node.findtext("DownloadableArchives") or "").split(",")
        if name.strip()
    ]
    selected = [name for name in archives if name.startswith(ARCHIVE_ALLOWLIST)]
    if not selected:
        print("no allowlisted archives in package", file=sys.stderr)
        return 2

    target = Path(args.target)
    target.mkdir(parents=True, exist_ok=True)
    prefix = target / args.version / arch_suffix(args.arch)
    prefix.mkdir(parents=True, exist_ok=True)
    print(f"package    : {package}")
    print(f"stamp      : {version_stamp}")
    print(f"archives   : {len(selected)} of {len(archives)}")
    print(f"prefix     : {prefix}")

    with tempfile.TemporaryDirectory(prefix="stsync-qt-") as work:
        work_path = Path(work)
        for name in selected:
            url = f"{base}/{package}/{version_stamp}{name}"
            archive = work_path / name
            expected = fetch(f"{url}.sha1", timeout=60).decode("ascii").strip()
            download(url, archive, expected)
            extract(archive, prefix)
            if not args.keep_archives:
                archive.unlink()

    print(f"installed  : {prefix}")
    return 0


def package_version(version: str) -> str:
    """'6.11.2' -> '6.6112' as used by the Qt package identifiers."""
    major, minor, patch = version.split(".")
    return f"{major}.{major}{minor}{patch}"


def find_package(updates: ET.Element, name: str) -> ET.Element | None:
    for node in updates.iter("PackageUpdate"):
        if node.findtext("Name") == name:
            return node
    return None


def extract(archive: Path, target: Path) -> None:
    import py7zr  # imported lazily so --help works without the dependency

    with py7zr.SevenZipFile(archive, mode="r") as handle:
        handle.extractall(path=str(target))


if __name__ == "__main__":
    sys.exit(main())