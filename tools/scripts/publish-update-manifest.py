#!/usr/bin/env python3
"""Generate, Ed25519-sign, verify, and optionally publish ST-Sync update manifests
to the repository's orphan `updates` branch.

Private key lookup order:
  1. --private-key <path>
  2. STSYNC_UPDATE_SIGNING_KEY environment variable
  3. ~/.stsync/update-manifest-ed25519.pem
"""

from __future__ import annotations

import argparse
import base64
import datetime
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_OWNER = "Azora-Shiraho"
REPO_NAME = "ST-Sync"
OFFICIAL_PUBKEY_HEX = "8edebe6eeee59a75b44e0365fc0f479d29e5b4430d3f63f0c92bdde8fdcdace2"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def resolve_private_key(cli_path: str | None) -> Path:
    candidates = []
    if cli_path:
        candidates.append(Path(cli_path))
    env_key = os.environ.get("STSYNC_UPDATE_SIGNING_KEY")
    if env_key:
        candidates.append(Path(env_key))
    candidates.append(Path.home() / ".stsync" / "update-manifest-ed25519.pem")
    for p in candidates:
        if p.is_file():
            return p
    raise FileNotFoundError(
        "Ed25519 private key not found. Set STSYNC_UPDATE_SIGNING_KEY or place key at "
        "~/.stsync/update-manifest-ed25519.pem"
    )


def sign_bytes_ed25519(payload: bytes, priv_key: Path) -> str:
    with tempfile.TemporaryDirectory() as tmp:
        msg_path = Path(tmp) / "manifest.json"
        sig_path = Path(tmp) / "manifest.sig"
        msg_path.write_bytes(payload)
        subprocess.run(
            [
                "openssl",
                "pkeyutl",
                "-sign",
                "-inkey",
                str(priv_key),
                "-rawin",
                "-in",
                str(msg_path),
                "-out",
                str(sig_path),
            ],
            check=True,
        )
        raw_sig = sig_path.read_bytes()
        if len(raw_sig) != 64:
            raise RuntimeError(f"Expected 64-byte Ed25519 signature, got {len(raw_sig)}")
        # Verify immediately with public key derived from private key
        pub_der = Path(tmp) / "pub.der"
        subprocess.run(
            ["openssl", "pkey", "-in", str(priv_key), "-pubout", "-outform", "DER", "-out", str(pub_der)],
            check=True,
        )
        raw_pub = pub_der.read_bytes()[-32:]
        if raw_pub.hex() != OFFICIAL_PUBKEY_HEX:
            print(
                f"WARNING: signing key public hex {raw_pub.hex()} != embedded {OFFICIAL_PUBKEY_HEX}",
                file=sys.stderr,
            )
        pub_pem = Path(tmp) / "pub.pem"
        subprocess.run(
            ["openssl", "pkey", "-in", str(priv_key), "-pubout", "-out", str(pub_pem)],
            check=True,
        )
        subprocess.run(
            [
                "openssl",
                "pkeyutl",
                "-verify",
                "-pubin",
                "-inkey",
                str(pub_pem),
                "-rawin",
                "-in",
                str(msg_path),
                "-sigfile",
                str(sig_path),
            ],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        return base64.b64encode(raw_sig).decode("ascii") + "\n"


def build_manifest(
    release_dir: Path,
    version: str,
    channel: str,
    android_version_code: int,
    min_supported: str,
    requires_runtime_update: bool,
    highlights: list[str],
) -> dict:
    tag = f"v{version}"
    base_url = f"https://github.com/{REPO_OWNER}/{REPO_NAME}/releases/download/{tag}"
    mapping = {
        "android-apk": f"ST-Sync-{version}-Android-signed.apk",
        "windows-x64-without-env": f"ST-Sync-{version}-Windows-x64-without-environment.zip",
        "windows-x64-with-env": f"ST-Sync-{version}-Windows-x64-with-environment.zip",
    }
    artifacts = {}
    for key, filename in mapping.items():
        path = release_dir / filename
        if not path.is_file():
            raise FileNotFoundError(f"Expected release artifact missing: {path}")
        artifacts[key] = {
            "fileName": filename,
            "url": f"{base_url}/{filename}",
            "size": path.stat().st_size,
            "sha256": sha256_file(path),
        }

    return {
        "schemaVersion": 1,
        "channel": channel,
        "version": version,
        "androidVersionCode": android_version_code,
        "minSupportedVersion": min_supported,
        "requiresRuntimeUpdate": requires_runtime_update,
        "publishedAtUtc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "releaseNotesUrl": f"https://github.com/{REPO_OWNER}/{REPO_NAME}/releases/tag/{tag}",
        "highlights": highlights,
        "artifacts": artifacts,
    }


def publish_to_updates_branch(
    repo_root: Path,
    files: dict[str, bytes],
    version: str,
    push: bool,
    ssl_no_verify: bool,
) -> None:
    remote_url = subprocess.check_output(
        ["git", "-C", str(repo_root), "remote", "get-url", "origin"], text=True
    ).strip()

    with tempfile.TemporaryDirectory() as tmp:
        wt = Path(tmp) / "updates-worktree"
        wt.mkdir()
        git_base = ["git", "-C", str(wt)]
        if ssl_no_verify:
            git_base += ["-c", "http.sslVerify=false"]

        subprocess.run(git_base + ["init", "-b", "updates"], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(git_base + ["remote", "add", "origin", remote_url], check=True)
        # Try fetching existing updates branch if it already exists on remote
        fetch = subprocess.run(
            git_base + ["fetch", "origin", "updates"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if fetch.returncode == 0:
            subprocess.run(git_base + ["checkout", "-B", "updates", "FETCH_HEAD"], check=True, stdout=subprocess.DEVNULL)

        for name, content in files.items():
            (wt / name).write_bytes(content)

        readme = (
            "# ST-Sync Update Manifests (`updates` branch)\n\n"
            "This orphan branch hosts signed static update manifests for ST-Sync Desktop and Android.\n\n"
            "- `latest-release.json` / `latest-release.json.sig`: Stable release channel\n"
            "- `latest-beta.json` / `latest-beta.json.sig`: Beta preview channel\n"
        )
        (wt / "README.md").write_text(readme, encoding="utf-8", newline="\n")

        subprocess.run(git_base + ["add", "."], check=True)
        status = subprocess.check_output(git_base + ["status", "--porcelain"], text=True).strip()
        if not status:
            print("No manifest changes to commit on `updates` branch.")
            return

        subprocess.run(
            git_base + ["commit", "-m", f"chore(updates): publish manifest for v{version}"],
            check=True,
        )
        if push:
            subprocess.run(git_base + ["push", "-u", "origin", "updates"], check=True)
            print(f"Published signed manifests for v{version} to origin/updates.")


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate & publish signed ST-Sync update manifests")
    parser.add_argument("--release-dir", required=True, help="Directory containing built release artifacts")
    parser.add_argument("--version", required=True, help="Version string without leading v, e.g. 0.4.0")
    parser.add_argument("--channel", required=True, choices=["release", "beta"])
    parser.add_argument("--android-version-code", required=True, type=int)
    parser.add_argument("--min-supported", default="0.3.0")
    parser.add_argument("--requires-runtime-update", action="store_true")
    parser.add_argument("--highlight", action="append", default=[])
    parser.add_argument("--private-key", default=None)
    parser.add_argument("--push", action="store_true", help="Commit and push to origin/updates branch")
    parser.add_argument("--ssl-no-verify", action="store_true", help="Pass http.sslVerify=false for proxy envs")
    args = parser.parse_args()

    release_dir = Path(args.release_dir).resolve()
    priv_key = resolve_private_key(args.private_key)
    highlights = args.highlight or [
        "全新 1200×600 高清欢迎页入场与无缝待机循环动画",
        "自定义同步范围与 PC → 手机附加目录同步",
        "Windows 精简版按需环境下载与备份导入原子回滚加固",
    ]

    manifest = build_manifest(
        release_dir=release_dir,
        version=args.version,
        channel=args.channel,
        android_version_code=args.android_version_code,
        min_supported=args.min_supported,
        requires_runtime_update=args.requires_runtime_update,
        highlights=highlights,
    )
    payload = (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
    sig_b64 = sign_bytes_ed25519(payload, priv_key).encode("ascii")

    # Always write local copy into release_dir
    out_files: dict[str, bytes] = {}
    if args.channel == "release":
        out_files["latest-release.json"] = payload
        out_files["latest-release.json.sig"] = sig_b64
        # A formal release supersedes an older beta of the same or lower version
        out_files["latest-beta.json"] = payload
        out_files["latest-beta.json.sig"] = sig_b64
    else:
        out_files["latest-beta.json"] = payload
        out_files["latest-beta.json.sig"] = sig_b64

    for name, content in out_files.items():
        (release_dir / name).write_bytes(content)
        print(f"Wrote {release_dir / name} ({len(content)} bytes)")

    if args.push:
        repo_root = Path(__file__).resolve().parents[2]
        publish_to_updates_branch(
            repo_root=repo_root,
            files=out_files,
            version=args.version,
            push=True,
            ssl_no_verify=args.ssl_no_verify,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
