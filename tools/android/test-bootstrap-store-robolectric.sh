#!/usr/bin/env bash
# Host-side real InstanceBootstrapStore tests, not Android-device acceptance.
# Requires JDK 17+, Gradle 8.11.1, Android SDK 35/build-tools, and cached or
# downloadable pinned Gradle/Maven dependencies. --offline works once provisioned.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
gradle="${GRADLE:-gradle}"
exec "$gradle" --no-daemon --max-workers=2 \
    -Duser.home="${STSYNC_ROBOLECTRIC_HOME:-$HOME}" \
    -p "$root/tests/android/bootstrap-store-robolectric" testDebugUnitTest "$@"
