#!/usr/bin/env bash
# Bounded-memory disk index and transaction tests. No phone or real SAF provider is accessed.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compiler="${KOTLINC:-kotlinc}"
output="$(mktemp -d "${TMPDIR:-/tmp}/stsync-disk-storage.XXXXXX")"
trap 'rm -rf "$output"' EXIT
source="$root/apps/android/app/src/main/kotlin/stsync/android/storage"
files=("$source/StorageTargetModel.kt" "$source/StorageTargetTransaction.kt" "$source/DiskManifestIndex.kt" "$source/DiskStorageTransaction.kt" "$source/DiskStorageJournal.kt" "$root/tests/android/DiskStorageTargetTest.kt")
if [[ -n "${KOTLIN_STDLIB_JAR:-}" ]]; then
    "$compiler" "${files[@]}" -d "$output/tests.jar"
    java -Xmx64m -cp "$output/tests.jar:$KOTLIN_STDLIB_JAR" stsync.android.storage.DiskStorageTargetTestKt
else
    "$compiler" "${files[@]}" -include-runtime -d "$output/tests.jar"
    java -Xmx64m -jar "$output/tests.jar"
fi
