#!/usr/bin/env python3
"""Run the real queue boundary against an ephemeral cloud loopback TLS peer.

No user identity or production source proof is created. The certificate and key
are confined to a fresh temporary directory and are never saved in the repo.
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
    with tempfile.TemporaryDirectory(prefix="stsync-queue-tls-") as directory:
        root = Path(directory)
        cert, key = root / "fixture-cert.pem", root / "fixture-key.pem"
        subprocess.run([
            args.openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-days", "1", "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
            "-keyout", str(key), "-out", str(cert),
        ], check=True, capture_output=True, timeout=30)
        env = os.environ.copy()
        env.update(STSYNC_QUEUE_TLS_CERT=str(cert), STSYNC_QUEUE_TLS_KEY=str(key))
        result = subprocess.run([args.test, "source_bridge"], env=env, timeout=90, check=False)
        return result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
