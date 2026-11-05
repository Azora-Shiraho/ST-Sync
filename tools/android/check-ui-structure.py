#!/usr/bin/env python3
"""Source-level UI regression checks; does not replace an Android build or device QA."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UI = ROOT / "apps/android/app/src/main/kotlin/stsync/android/ui"
page = (UI / "EmbeddedSettingsPage.kt").read_text(encoding="utf-8")
main = (UI.parent / "MainActivity.kt").read_text(encoding="utf-8")
receive = (UI / "ReceivePage.kt").read_text(encoding="utf-8")
nav = (UI / "GlassComponents.kt").read_text(encoding="utf-8")
work = (UI / "TavernOperationModel.kt").read_text(encoding="utf-8")
computer = (UI / "ComputerInitializationContent.kt").read_text(encoding="utf-8")
jobs = (UI / "BootstrapJobsSection.kt").read_text(encoding="utf-8")
motion = (UI / "NavigationMotion.kt").read_text(encoding="utf-8")
policy = (UI / "NavigationMotionPolicy.kt").read_text(encoding="utf-8")
checks = {
    "bootstrap history remains reachable for existing instances": 'if (visiblePage == "history") {\n            BootstrapJobsSection(node)' in page,
    "bootstrap status reads are bounded and not per-chunk": 'it.readRecentJobsPreserving(16)' in jobs and 'remember(live.jobId, live.phase, refresh)' in jobs,
    "bootstrap refresh cannot mutate receiver or grant authority": all(token not in jobs for token in ('node.bootstrap.start(', 'node.bootstrap.resume(', '.authorize(', '.finish(', 'createBootstrapImport')),
    "bootstrap permit display binds to current observed phase": 'val readStatus = observation.status(currentKey)' in jobs and jobs.count('if (readingKey == latestKey)') == 2 and 'rememberUpdatedState(currentKey)' in jobs,
    "bootstrap read failure clears old summaries": 'jobs = emptyList() // A failed current read' in jobs and 'observation.complete(readingKey, latestKey, failed = true, issue = issue)' in jobs,
    "business work belongs to the activity ViewModel": 'class TavernOperationModel : ViewModel()' in work and 'get() = viewModelScope' in work,
    "page disposal cannot cancel installation scope": 'val scope = operations.scope' in page and 'rememberCoroutineScope' not in page,
    "both runtime entry points share operation state": main.count('operations = tavernOperations') == 2,
    "returning to a page cannot recover live work": 'if (!operations.recoveryChecked && !operations.busy)' in page,
    "UI imports contain no duplicates": all(len(lines := [line for line in f.read_text(encoding="utf-8").splitlines() if line.startswith("import ")]) == len(set(lines)) for f in UI.glob("*.kt")),
    "home is the first navigation destination": 'listOf("tavern" to "首页"' in nav,
    "home has an independent saveable state key": 'if (section == "tavern") "tavern"' in main and 'SaveableStateProvider("$section:$currentRoute")' in main,
    "system back returns to home": 'BackHandler(enabled = section != "tavern")' in main and 'else section = "tavern"' in main,
    "home separates setup, runtime and history": all(f'visiblePage == "{route}"' in page for route in ("home", "setup", "manage", "history")),
    "page transitions honor reduced motion": 'val reducedMotion = LocalReducedMotion.current' in motion and 'from == to || reducedMotion' in policy,
    "motion follows navigation depth rather than status updates": 'NavigationLocation("tavern", page' in page and 'to.depth.compareTo(from.depth)' in policy and 'AnimatedContent' not in motion,
    "top-level and detail pages share navigation motion": 'NavigationLocation(section, currentRoute' in main and 'currentStack.size - 1' in main,
    "rapid switches cancel prior animation": 'remember(location, reducedMotion)' in motion and 'LaunchedEffect(progress)' in motion,
    "only active page has content and semantics": '}) { content() }' in motion and 'AnimatedContent' not in page,
    "local page scroll state remains independent": 'pageStateHolder.SaveableStateProvider(visiblePage)' in page,
    "computer guide precedes optional diagnostics": computer.index('SectionHeader("1 · 来源电脑")') < computer.index('if (showJobs) BootstrapJobsSection(node)'),
    "current pane has an accessible title and heading": 'semantics { paneTitle = title }' in nav and 'semantics { heading() }' in nav,
    "device guidance does not point to first-run-only controls": '首页的“添加我的酒馆”' not in (UI / "DeviceDetailPage.kt").read_text(encoding="utf-8"),
    "ordinary receive is labeled advanced": 'title = "高级文件接收"' in receive,
    "computer setup returns to source selection": 'page = if (page == "computer") "setup" else "home"' in page,
    "bundled entry checks actual asset availability": 'EmbeddedHost.hasBundledTavern(context)' in page and 'if (hasBundledTavern)' in page,
    "source picker cannot immediately import": 'createSafImport' not in page.split('val folderPicker =', 1)[1].split('LaunchedEffect(Unit)', 1)[0],
    "all source candidates require confirmation": 'selection.tree != null && selection.candidates.isNotEmpty()' in page and '确认导入来源' in page,
    "source scan state survives page recreation": 'safSelection by mutableStateOf(SetupSafSelection())' in work and 'operations.safScanJob = scope.launch' in page,
    "source scans invalidate earlier results": 'operations.safSelection.begin(uri)' in page and 'operations.safScanJob?.cancel()' in page and page.count('operations.safSelection.generation == selection.generation') == 4,
    "source confirmation checks the current scan generation": '!operations.busy && !selection.scanning' in page and 'confirmedTree(selection.generation, candidate)' in page and 'clear(selection.generation)' in page,
    "pending recovery is visible regardless of managed state": 'if (visiblePage == "history" && sourceSwitchRecoveryNeeded)' in page and 'manager.createSourceSwitchRecovery()' in page,
    "legacy SAF reimport remains reachable beyond recent tasks": 'setupTasks.drop(5).any' in page and '重新选择来源并导入' in page and '重新选择旧导入的来源' in page,
    "reimport confirmation explains existing-instance preservation": '将停止当前酒馆、保留源码恢复点' in page,
    "source permission is read-only": 'takePersistableUriPermission(uri, readAccess)' in page and 'FLAG_GRANT_WRITE_URI_PERMISSION' not in page,
    "network download has explicit confirmation": 'if (confirmDownload)' in page and '开始下载' in page,
    "computer initialization uses categories instead of files": all(label in computer for label in ("酒馆程序", "用户资料", "插件与扩展")) and 'node.push.receive' not in computer,
    "unimplemented bootstrap remains safely disabled": 'instance.bootstrap.v1' in computer and 'text = "完整初始化暂不可用", enabled = false' in computer,
    "setup cannot fall back to legacy manifest import": 'createComputerImport' not in page and 'ComputerInitializationContent' in page,
    "runtime destination is honest": '选择来源文件夹' in page and 'embedded/tavern' in page and '当前运行目标固定为应用专属目录' in page,
    "receive is clearly separated from deployment": '应用暂存区' in receive and '接收只保存并校验文件，不会覆盖酒馆' in receive,
    "manifest and receiver quotas stay distinct": '仅凭清单失败无法判断手机磁盘不足' in receive,
}
for name, ok in checks.items():
    print(f"{'PASS' if ok else 'FAIL'} {name}")
raise SystemExit(0 if all(checks.values()) else 1)
