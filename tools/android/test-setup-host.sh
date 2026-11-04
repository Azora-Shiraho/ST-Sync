#!/usr/bin/env bash
# Run filesystem recovery regressions without an Android SDK/device.
# KOTLIN_COMPILER_CLASSPATH: compiler-embeddable and its official Maven dependencies.
# KOTLIN_STDLIB: matching kotlin-stdlib JAR.
set -euo pipefail
: "${KOTLIN_COMPILER_CLASSPATH:?Set the Kotlin compiler/dependency JAR classpath}"
: "${KOTLIN_STDLIB:?Set the matching Kotlin standard library JAR path}"
repo="$(cd "$(dirname "$0")/../.." && pwd)"
output="$(mktemp -d)"
trap 'rm -rf "$output"' EXIT
java -cp "$KOTLIN_COMPILER_CLASSPATH" org.jetbrains.kotlin.cli.jvm.K2JVMCompiler \
  -no-stdlib -no-reflect -classpath "$KOTLIN_STDLIB" -d "$output/tests.jar" \
  "$repo/apps/android/app/src/main/kotlin/stsync/android/SetupSwitchFiles.kt" \
  "$repo/tests/android/SetupSwitchFilesTest.kt"
java -cp "$output/tests.jar:$KOTLIN_STDLIB" stsync.android.SetupSwitchFilesTestKt
