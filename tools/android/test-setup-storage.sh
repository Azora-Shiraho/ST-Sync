#!/usr/bin/env bash
# Run production setup storage/recovery against Robolectric API 34 in private temp directories.
# Requires the repository Android SDK 35/JDK 21/Gradle 8.11.1 toolchain.
# GRADLE overrides the Gradle executable; extra arguments (for example --offline) are forwarded.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
"${GRADLE:-gradle}" -p "$root/apps/android" --no-daemon --console plain \
    :app:testDebugUnitTest --tests stsync.android.SetupStorageRecoveryTest "$@"
