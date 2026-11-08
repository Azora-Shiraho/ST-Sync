#!/bin/sh
set -eu
: "${STSYNC_PATCHED_TREE:?Set to verified offline patched candidate}"
: "${STSYNC_VENDOR:?Set to previously verified node-persist 4.0.4 source fixture}"
cd "$(dirname "$0")"
node --test real-auth-http.test.mjs
