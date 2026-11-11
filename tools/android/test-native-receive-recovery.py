#!/usr/bin/env python3
"""Compile production receive code and exercise real host files/process death.

Requires Kotlin 2.0.21, Kotlin stdlib, executable Android API + coroutines JARs,
and the production JNI bridge. Only Android manifest AtomicFile is substituted
by the explicit host adapter; no transport sockets, device or APK is involved.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("evidence", type=Path, help="New isolated evidence directory")
args = parser.parse_args()
compiler = os.environ.get("KOTLINC", "kotlinc")
classpath = os.environ.get("STSYNC_KOTLIN_TEST_CLASSPATH", "")
native = os.environ.get("STSYNC_JNI_LIBRARY_DIR", "")
if not shutil.which(compiler) or not classpath or not native:
    raise SystemExit("BLOCKED: set KOTLINC, STSYNC_KOTLIN_TEST_CLASSPATH and STSYNC_JNI_LIBRARY_DIR")
output = args.evidence.resolve()
output.mkdir(parents=True, exist_ok=False)
android = root / "apps/android/app/src/main/kotlin/stsync/android"
sources = [android / "NativeInbox.kt", android / "NativePush.kt",
           android.parent / "bridge/StsyncBridge.kt",
           root / "tests/android/native-receive-host/AtomicFile.kt",
           root / "tests/android/NativeReceiveRecoveryTest.kt",
           root / "tests/android/native_push_failure_test.kt",
           root / "tests/android/native_push_state_test.kt"]
classes = output / "classes"
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
manifest = {
    "sources": {str(path.relative_to(root)): digest(path) for path in sources},
    "runtime_dependencies": {Path(path).name: digest(Path(path)) for path in classpath.split(os.pathsep)
                             if Path(path).is_file()},
    "jni_libraries": {path.name: digest(path) for path in Path(native).glob("*stsync_jni*") if path.is_file()},
    "java": subprocess.run(["java", "-version"], text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, check=True).stdout,
    "boundary": "Production receiver/inbox/JNI; host manifest AtomicFile adapter; no TLS, APK or device",
}
(output / "inputs.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
def run(name, command):
    result = subprocess.run(command, cwd=root, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=240)
    (output / (name + ".log")).write_text(result.stdout, encoding="utf-8")
    print(result.stdout, end="", flush=True)
    return result.returncode
if run("compile", [compiler, "-no-stdlib", "-no-reflect", "-jvm-target", "17",
                   "-classpath", classpath, "-d", str(classes), *map(str, sources)]):
    raise SystemExit(1)
command = ["java", "-Xmx128m", "-Djava.library.path=" + native, "-cp",
           str(classes) + os.pathsep + classpath]
failed = False
for main in ("NativeReceiveRecoveryTestKt", "Native_push_failure_testKt", "Native_push_state_testKt"):
    failed |= run(main, command + ["stsync.android." + main, str(output / "fixtures")]) != 0
raise SystemExit(1 if failed else 0)
