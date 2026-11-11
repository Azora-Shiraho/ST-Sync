#!/usr/bin/env python3
"""Run real NativeSession peers with ephemeral test-only identity storage."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--openssl", required=True)
    parser.add_argument("--test", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="stsync-session-tls-") as directory:
        root = Path(directory)
        env = os.environ.copy()
        for name in ("READER", "SOURCE"):
            cert, key = root / f"{name}.pem", root / f"{name}.key"
            subprocess.run([
                args.openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-days", "1", "-subj", f"/CN=stsync-synthetic-{name.lower()}",
                "-keyout", str(key), "-out", str(cert),
            ], check=True, capture_output=True, timeout=30)
            env[f"STSYNC_SESSION_{name}_CERT"] = str(cert)
            env[f"STSYNC_SESSION_{name}_KEY"] = str(key)
        return subprocess.run([args.test], env=env, timeout=120, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
