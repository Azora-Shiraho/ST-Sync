# Android candidate 28 identity alignment

Based on eef10f0d665cf3bfe53a3aac41920add27e154be. The repository packager still pinned candidate 27 (71 outputs), while the actual committed Android loader was older: 24 patches / 69 outputs and baseline 77b7bd1e.... Local prior workspaces were not evidence of committed Android state.

The packager and Android loader now pin 28 patches / 71 outputs and baseline SHA-256 c1aab426c64c4e2fcbba2f02c2acd0c175d7a223570eeccf922124c54ac8fc08. Shared-count usage and a host regression compare their fixed identities. Neither derives a trusted identity from untrusted asset metadata. The qualification marker stays fixed. Production is false and partial tree remains true.

Host tests: 16 passed, including prior-27 identity refusal, wrong-count refusal, Android/packager identity parity, deterministic archives, fixed hashes, missing/modified/symlink input rejection, and existing-output preservation. Candidate overlay was regenerated from the 33 fixed original input files and all 28 patches, checked against baseline outputs. This is partial candidate reproduction, not full application validation.

Reproduce from the repository root:

```
python3 tools/android/test-continuity-assets.py --input-sources /path/to/prior-candidate-sources.zip
python3 tools/android/prepare-continuity-assets.py --source-tree /path/to/pinned-original-inputs --output-dir /path/to/new-output
```

The input source archive supplies only original upstream inputs; it does not supply trusted output or override baseline identity. The repository supplies pinned patches and output hashes.

Android Kotlin regression source updated to reject old 27-count metadata and verify 71 outputs / 28 patches; NOT run on JVM or a device in this change. No APK was built, installed, published or claimed qualified.

## Deliberately unresolved

No diagnostic-runtime-manifest.bin was inspected, generated, replaced, uploaded or approved in this task. PrivateDiagnosticSource fixed diagnostic identity and diagnostic assets were NOT synchronized. Existing APK/diagnostic assets are not candidate28. The read-only tools/android/verify-candidate-asset-closure.py must pass against the exact expected baseline before calling a future APK internally consistent; diagnostic identity and all runtime tests still need independent completion. Old packaged assets will fail closed against the updated Android loader. Do not ship this intermediate source integration as a runnable Beta.
