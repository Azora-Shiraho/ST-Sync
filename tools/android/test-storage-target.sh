#!/usr/bin/env bash
# Pure JVM storage-target state-machine checks; no device access or runtime activation.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compiler="${KOTLINC:-kotlinc}"
output="$(mktemp -d "${TMPDIR:-/tmp}/stsync-storage-target.XXXXXX")"
trap 'rm -rf "$output"' EXIT
sources="$root/apps/android/app/src/main/kotlin/stsync/android/storage"
if [[ -n "${KOTLIN_STDLIB_JAR:-}" ]]; then
    "$compiler" "$sources/StorageTargetModel.kt" "$sources/StorageTargetTransaction.kt" \
        "$root/tests/android/StorageTargetTransactionTest.kt" -d "$output/tests.jar"
    java -cp "$output/tests.jar:$KOTLIN_STDLIB_JAR" stsync.android.storage.StorageTargetTransactionTestKt
else
    "$compiler" "$sources/StorageTargetModel.kt" "$sources/StorageTargetTransaction.kt" \
        "$root/tests/android/StorageTargetTransactionTest.kt" -include-runtime -d "$output/tests.jar"
    java -jar "$output/tests.jar"
fi
