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

## 2026-11-13 构建校验声明配套修正

官方 Android 构建脚本仍固定旧候选基线 `77b7bd1e…`，与当前仓库基线、资产生成器和 Android 加载器的候选 28 身份不一致。此次将构建校验固定为上述候选 28 基线，并独立固定上游提交、资格标记、28 个补丁和 71 个输出；生成器与运行时加载器不变。

构建校验仍要求 `productionEnabled=false`、`partialTree=true`。除压缩包摘要与资产元数据一致外，现在还要求仓库基线自身匹配固定摘要，逐项核验 overlay 输出、源码补丁和原始上游输入。资产 manifest 自报的新压缩包摘要不能代替固定输出校验。

配套验证证据位于 `docs/evidence/bootstrap-v2-20261113/`：候选身份与实际包摘要见 `candidate28-identity.json`；原有生成器回归见 `candidate28-packager-tests.log`；从官方构建脚本抽取的原验证任务，在隔离资产目录中执行，见 `candidate28-gradle-guard.log`。抽取任务仅改变资产与仓库基线路径，不改变校验逻辑。故意修改隔离 overlay 内容并同步重算 manifest 的 archive 摘要，仍须被固定输出校验拒绝，结果见 `candidate28-gradle-tamper-rejected.log`。

这些结果只验证候选源码与构建校验的配套关系。共享源码目录未添加生成资产；未运行完整 Android APK 构建，未签名、安装或发布；未验证 diagnostic-runtime-manifest.bin 闭环，不代表候选已经具备运行或 Beta 发布资格。
