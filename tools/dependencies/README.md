# Supported raw dependency closure

This policy installs every package in the pinned v3 package-lock, including dev,
optional and platform-labelled packages. It is not npm ci --omit=dev.
No npm lifecycle command, package script, bin shim, .bin symlink or hidden npm
lock file is generated. protobufjs's declared installation script is not run.
A byte-verified package tree does not by itself prove runtime usability.

Generate from the lock already checked against the fixed upstream Git commit:

    python tools/dependencies/build_verified_npm_closure.py --lock /verified/source/package-lock.json --cache /private/npm-archives --manifest /private/npm-closure.json --output-tree /new/empty/dependency-tree

The new output contains node_modules/; it must not already exist. The tool checks
official registry archive SRI before reading tar members and writes regular files
only, never symlinks. A single archive root prefix and redundant ./ components
are normalized. Duplicate tar records are permitted only for identical bytes.
No installer or application code is executed.

The release build embeds the reviewed generated manifest. At runtime the source
factory first verifies pinned tracked code and patched outputs; then it matches
the current lock hash and every dependency path, size and content hash against
the embedded closure. Missing/extra files or directories and symlinks refuse
dependency qualification. A failed dependency check leaves only a source-only
receipt, which is insufficient for writer qualification or publication.
