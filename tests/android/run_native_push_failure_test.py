#!/usr/bin/env python3
"""Run pure formatter/selection checks; optionally compile the full engine.

Set STSYNC_KOTLIN_TEST_CLASSPATH to Android API, Kotlin stdlib and coroutines
JARs to also run the real engine's JVM operation-state regressions.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source_file = ROOT / "apps/android/app/src/main/kotlin/stsync/android/NativePush.kt"
catalog = source_file.with_name("UserErrors.kt")
source = source_file.read_text(encoding="utf-8")
assert catalog.is_file(), "Generate the production UserErrors.kt catalog first"
marker = "internal fun nativeRemoteFailureMessage("
assert source.count(marker) == 1
assert "val requestingManifest = mode == Mode.MANIFEST" in source
assert "val friendly = nativeRemoteFailureMessage(categoryName, requestingManifest, detail)" in source
assert 'manifestState = if (requestingManifest)' in source
compiler = shutil.which("kotlinc")
if not compiler:
    raise SystemExit("BLOCKED: kotlinc is required; source wiring checks passed, Kotlin behavior tests were not run")
classpath = os.environ.get("STSYNC_KOTLIN_TEST_CLASSPATH", "")
with tempfile.TemporaryDirectory(prefix="stsync-native-push-test-") as work:
    regression = Path(__file__).with_name("native_push_failure_test.kt")
    if classpath:
        classes = Path(work) / "classes"
        sources = [source_file, catalog, source_file.with_name("NativeInbox.kt"),
                   source_file.parent.parent / "bridge/StsyncBridge.kt", regression,
                   Path(__file__).with_name("native_push_state_test.kt")]
        subprocess.run([compiler, "-no-stdlib", "-no-reflect", "-classpath", classpath,
                        "-d", str(classes), *map(str, sources)], check=True)
        for main in ("Native_push_failure_testKt", "Native_push_state_testKt"):
            subprocess.run(["java", "-cp", str(classes) + os.pathsep + classpath,
                            "stsync.android." + main], check=True)
    else:
        # Compile the actual production helpers, not reimplementations.
        helper = Path(work) / "RemoteFailureMessage.kt"
        helper.write_text("package stsync.android\n\n" + source[source.index(marker):], encoding="utf-8")
        jar = Path(work) / "test.jar"
        subprocess.run([compiler, str(helper), str(catalog), str(regression), "-include-runtime", "-d", str(jar)], check=True)
        subprocess.run(["java", "-jar", str(jar)], check=True)
