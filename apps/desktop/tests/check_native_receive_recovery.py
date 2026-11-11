#!/usr/bin/env python3
"""Run isolated production receive recovery with ephemeral loopback TLS bytes.

The fixture seeds the authorized session boundary; it does not implement or
replace platform identity protection, pairing, source grants, or Android UI.
"""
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
    with tempfile.TemporaryDirectory(prefix="stsync-receive-tls-") as directory:
        root = Path(directory)
        cert, key = root / "fixture-cert.pem", root / "fixture-key.pem"
        subprocess.run([
            args.openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-days", "1", "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
            "-keyout", str(key), "-out", str(cert),
        ], check=True, capture_output=True, timeout=30)
        env = os.environ.copy()
        env.update(STSYNC_RECEIVE_TLS_CERT=str(cert), STSYNC_RECEIVE_TLS_KEY=str(key))
        return subprocess.run([args.test], env=env, timeout=90, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
