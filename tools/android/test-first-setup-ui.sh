#!/usr/bin/env bash
# Run production Compose setup screens in a host-only Android API 34 runner.
# No device, provider, network install, or real user directory is used.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
"${GRADLE:-gradle}" -p "$root/tests/android/first-setup-robolectric" testDebugUnitTest "$@"
