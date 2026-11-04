#!/usr/bin/env bash
# Test production SAF enumeration using JVM cursor doubles, never a device/provider.
# STSYNC_KOTLIN_TEST_CLASSPATH: Kotlin stdlib and executable Android API classes.
set -euo pipefail
: "${STSYNC_KOTLIN_TEST_CLASSPATH:?Set the Kotlin stdlib and executable Android API JAR classpath}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compiler="${KOTLINC:-kotlinc}"
output="$(mktemp -d "${TMPDIR:-/tmp}/stsync-setup-saf.XXXXXX")"
trap 'rm -rf "$output"' EXIT
"$compiler" -no-stdlib -no-reflect -classpath "$STSYNC_KOTLIN_TEST_CLASSPATH" \
    "$root/apps/android/app/src/main/kotlin/stsync/android/SetupSafAccess.kt" \
    "$root/apps/android/app/src/main/kotlin/stsync/android/SetupSwitchFiles.kt" \
    "$root/tests/android/SetupSafAccessTest.kt" \
    "$root/tests/android/SetupSafRecoveryTest.kt" \
    "$root/tests/android/SetupTaskRetentionTest.kt" -d "$output/tests.jar"
java -Xmx64m -cp "$output/tests.jar:$STSYNC_KOTLIN_TEST_CLASSPATH" stsync.android.SetupSafAccessTestKt
java -Xmx64m -cp "$output/tests.jar:$STSYNC_KOTLIN_TEST_CLASSPATH" stsync.android.SetupSafRecoveryTestKt
java -Xmx64m -cp "$output/tests.jar:$STSYNC_KOTLIN_TEST_CLASSPATH" stsync.android.SetupTaskRetentionTestKt
