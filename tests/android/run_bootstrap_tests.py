#!/usr/bin/env python3
"""Compile actual bootstrap + NativeNode sources and run bounded pure JVM checks.

STSYNC_KOTLIN_TEST_CLASSPATH must include Kotlin stdlib, Android API (with a
working org.json implementation), and kotlinx-coroutines. This does NOT execute
Android SQLite, TLS/NSD, APK, or device acceptance tests.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
compiler = shutil.which("kotlinc")
classpath = os.environ.get("STSYNC_KOTLIN_TEST_CLASSPATH", "")
if not compiler or not classpath:
    raise SystemExit("BLOCKED: kotlinc and STSYNC_KOTLIN_TEST_CLASSPATH are required")
android = root / "apps/android/app/src/main/kotlin/stsync/android"
names = ["BootstrapFiles", "BootstrapProtocol", "InstanceBootstrapStore", "BootstrapAuthority", "BootstrapJobOwnership", "BootstrapRecoveryCoordinator", "BootstrapReceiveStore", "InstanceBootstrapReceiver",
         "BootstrapImportAdapter", "InstanceSetup", "SetupSafAccess", "SetupSwitchFiles", "RuntimeLease", "NativeNode", "NativePush", "NativeInbox", "NativeShares", "RuntimeStore", "TavernMaterial"]
sources = [android / (name + ".kt") for name in names]
sources += [android.parent / "bridge/StsyncBridge.kt",
            root / "apps/android/app/src/main/java/stsync/android/NativeCertificateFailure.java",
            Path(__file__).with_name("BootstrapFilesTest.kt"),
            Path(__file__).with_name("BootstrapProtocolTest.kt"),
            Path(__file__).with_name("BootstrapReceiverTest.kt"),
            Path(__file__).with_name("BootstrapNativeCodecTest.kt"),
            Path(__file__).with_name("BootstrapSetupHostStub.kt"),
            Path(__file__).with_name("SetupSafAccessTest.kt"),
            Path(__file__).with_name("SetupSafRecoveryTest.kt"),
            Path(__file__).with_name("SetupTaskRetentionTest.kt"),
            Path(__file__).with_name("SetupTaskStoreReadTest.kt"),
            Path(__file__).with_name("BootstrapImportAdapterTest.kt")]
with tempfile.TemporaryDirectory(prefix="stsync-bootstrap-test-") as temporary:
    subprocess.run([compiler, "-no-stdlib", "-no-reflect", "-classpath", classpath,
                    "-d", temporary, *map(str, sources)], check=True)
    for main in ("BootstrapFilesTestKt", "BootstrapProtocolTestKt", "BootstrapReceiverTestKt", "BootstrapImportAdapterTestKt", "SetupSafAccessTestKt", "SetupSafRecoveryTestKt", "SetupTaskRetentionTestKt", "SetupTaskStoreReadTestKt"):
        subprocess.run(["java", "-Xmx64m", "-cp", temporary + os.pathsep + classpath,
                        "stsync.android." + main, str(root / "tests/fixtures/bootstrap/v1.json")], check=True)

    native_dir = os.environ.get("STSYNC_JNI_LIBRARY_DIR")
    if native_dir:
        subprocess.run(["java", "-Xmx64m", "-Djava.library.path=" + native_dir,
                        "-cp", temporary + os.pathsep + classpath, "stsync.android.BootstrapNativeCodecTestKt",
                        str(root / "tests/fixtures/bootstrap/messages")], check=True)
    else:
        print("NOT RUN: Kotlin/JNI roundtrip (set STSYNC_JNI_LIBRARY_DIR)")
