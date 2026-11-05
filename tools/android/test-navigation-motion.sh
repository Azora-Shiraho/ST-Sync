#!/usr/bin/env bash
# Pure Kotlin presentation contract; not Android UI, SQLite or transfer acceptance.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compiler="${KOTLINC:-kotlinc}"
output="$(mktemp -d "${TMPDIR:-/tmp}/stsync-navigation-motion.XXXXXX")"
trap 'rm -rf "$output"' EXIT
if [[ -n "${STSYNC_KOTLIN_TEST_CLASSPATH:-}" ]]; then
    "$compiler" -no-stdlib -no-reflect -classpath "$STSYNC_KOTLIN_TEST_CLASSPATH" \
        "$root/apps/android/app/src/main/kotlin/stsync/android/ui/NavigationMotionPolicy.kt" \
        "$root/tests/android/NavigationMotionPolicyTest.kt" -d "$output/tests.jar"
    java -cp "$output/tests.jar:$STSYNC_KOTLIN_TEST_CLASSPATH" stsync.android.ui.NavigationMotionPolicyTestKt
else
    "$compiler" "$root/apps/android/app/src/main/kotlin/stsync/android/ui/NavigationMotionPolicy.kt" \
        "$root/tests/android/NavigationMotionPolicyTest.kt" -include-runtime -d "$output/tests.jar"
    java -jar "$output/tests.jar"
fi
