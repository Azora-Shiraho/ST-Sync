#!/usr/bin/env bash
# Exercise the production receiver with fake metadata/transport and real private files.
# Does not run Android SQLite, Provider, TLS, installation, or device acceptance.
set -euo pipefail
: "${STSYNC_KOTLIN_TEST_CLASSPATH:?Set Kotlin stdlib, executable Android API classes, and coroutines JARs}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compiler="${KOTLINC:-kotlinc}"
repeats="${STSYNC_RECEIVER_TEST_REPEATS:-1}"
[[ "$repeats" =~ ^[1-9][0-9]*$ ]] || { echo 'STSYNC_RECEIVER_TEST_REPEATS must be a positive integer' >&2; exit 2; }
output="$(mktemp -d "${TMPDIR:-/tmp}/stsync-bootstrap-receiver.XXXXXX")"
trap 'rm -rf "$output"' EXIT
sources="$root/apps/android/app/src/main/kotlin/stsync/android"
# Standalone JVM checks have no Gradle-generated BuildConfig. Keep their gate
# closed; individual receiver tests already inject their explicit test permit.
cat > "$output/BuildConfig.kt" <<'EOF'
package stsync.android
internal object BuildConfig { const val ISOLATED_CONTINUITY_CANDIDATE = false }
EOF
"$compiler" -no-stdlib -no-reflect -classpath "$STSYNC_KOTLIN_TEST_CLASSPATH" \
    "$output/BuildConfig.kt" \
    "$sources/BootstrapFiles.kt" "$sources/BootstrapProtocol.kt" \
    "$sources/BootstrapImportAdapter.kt" "$sources/InstanceBootstrapStore.kt" \
    "$sources/BootstrapAuthority.kt" "$sources/BootstrapJobOwnership.kt" "$sources/BootstrapRecoveryCoordinator.kt" "$sources/BootstrapReceiveStore.kt" "$sources/InstanceBootstrapReceiver.kt" \
    "$root/tests/android/BootstrapReceiverTest.kt" -d "$output/tests.jar"
for ((run = 1; run <= repeats; run++)); do
    echo "Receiver fault matrix run $run/$repeats"
    java -Xmx64m -cp "$output/tests.jar:$STSYNC_KOTLIN_TEST_CLASSPATH" stsync.android.BootstrapReceiverTestKt
done
