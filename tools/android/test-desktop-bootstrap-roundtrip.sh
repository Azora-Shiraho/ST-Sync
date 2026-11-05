#!/usr/bin/env bash
# Opt-in host-only cross-language integration; no user data or network transport.
# Build stsync_bootstrap_fixture with STSYNC_BUILD_TESTS=ON first. It is absent
# from production builds and generates its own synthetic source in new directories.
# STSYNC_BOOTSTRAP_FIXTURE must name that executable. Other JDK/SDK/Gradle/cache
# environment requirements are identical to test-bootstrap-store-robolectric.sh.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
fixture="${STSYNC_BOOTSTRAP_FIXTURE:?Set STSYNC_BOOTSTRAP_FIXTURE to the test-only desktop fixture executable}"
if [[ "$fixture" != /* || ! -f "$fixture" || ! -x "$fixture" ]]; then
    printf '%s\n' 'STSYNC_BOOTSTRAP_FIXTURE must be an existing absolute executable path.' >&2
    exit 2
fi
exec bash "$root/tools/android/test-bootstrap-store-robolectric.sh" "$@" --rerun-tasks \
    -Pstsync.bootstrap.desktopRoundTrip=true -Pstsync.bootstrap.fixtureExecutable="$fixture"
