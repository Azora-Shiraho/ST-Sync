#!/usr/bin/env python3
"""Fail-closed source guards; not a Kotlin compiler, Android build or device QA.

The first 42 checks retain the original guard's intent across the extracted setup,
presentation and platform-access files. Tokens exclude comments, and balanced
regions exclude strings (including templates), so checks never borrow a following
function's body or mistake a default lambda for the function body.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[2]
UI_PATH = Path("apps/android/app/src/main/kotlin/stsync/android/ui")


class SourceError(ValueError):
    """Missing or malformed source anchors must produce FAIL, not a traceback."""


class Token(NamedTuple):
    value: str
    start: int
    end: int


def tokenize(text: str) -> list[Token]:
    """A small Kotlin lexer for balanced regions, not an executable-code parser."""
    size = len(text)

    def comment_end(index: int) -> int:
        if text.startswith("//", index):
            end = text.find("\n", index + 2)
            return size if end < 0 else end
        depth, index = 1, index + 2
        while index < size and depth:
            if text.startswith("/*", index):
                depth, index = depth + 1, index + 2
            elif text.startswith("*/", index):
                depth, index = depth - 1, index + 2
            else:
                index += 1
        if depth:
            raise SourceError("unterminated block comment")
        return index

    def quoted_end(index: int) -> int:
        quote = '"""' if text.startswith('"""', index) else text[index]
        index += len(quote)
        while index < size:
            if text.startswith(quote, index):
                return index + len(quote)
            if quote != '"""' and text[index] == "\\":
                index += 2
            elif quote != "'" and text.startswith("${", index):
                index = template_end(index + 2)
            else:
                index += 1
        raise SourceError("unterminated string or character literal")

    def template_end(index: int) -> int:
        depth = 1
        while index < size:
            if text.startswith(("//", "/*"), index):
                index = comment_end(index)
            elif text[index] in "\"'":
                index = quoted_end(index)
            elif text[index] == "{":
                depth, index = depth + 1, index + 1
            elif text[index] == "}":
                depth, index = depth - 1, index + 1
                if not depth:
                    return index
            else:
                index += 1
        raise SourceError("unterminated string template")

    result, index = [], 0
    while index < size:
        start = index
        if text[index].isspace():
            index += 1
            continue
        if text.startswith(("//", "/*"), index):
            index = comment_end(index)
            continue
        if text[index] in "\"'":
            index = quoted_end(index)
        elif text[index] == "`":
            index = text.find("`", index + 1)
            if index < 0:
                raise SourceError("unterminated escaped identifier")
            index += 1
        elif text[index].isalnum() or text[index] == "_":
            index += 1
            while index < size and (text[index].isalnum() or text[index] == "_"):
                index += 1
        else:
            index += 1
        result.append(Token(text[start:index], start, index))
    return result


def values(text: str) -> list[str]:
    return [token.value for token in tokenize(text)]


class Region:
    def __init__(self, source: "Source", start: int, stop: int):
        self.source, self.start, self.stop = source, start, stop

    @property
    def tokens(self) -> list[Token]:
        return self.source.tokens[self.start:self.stop]

    @property
    def text(self) -> str:
        return " ".join(token.value for token in self.tokens)

    def positions(self, snippet: str) -> list[int]:
        wanted = values(snippet)
        if not wanted:
            raise SourceError("empty anchor")
        actual = self.source.values
        return [i for i in range(self.start, self.stop - len(wanted) + 1)
                if actual[i:i + len(wanted)] == wanted]

    def has(self, *snippets: str) -> bool:
        return all(self.positions(snippet) for snippet in snippets)

    def labels(self, *labels: str) -> bool:
        strings = [token.value for token in self.tokens if token.value.startswith('"')]
        return all(any(label in string for string in strings) for label in labels)

    def one(self, snippet: str) -> int:
        found = self.positions(snippet)
        if len(found) != 1:
            raise SourceError(f"expected one anchor {snippet!r}, found {len(found)}")
        return found[0]

    def calls(self, name: str) -> list["Call"]:
        result = []
        for index in self.positions(name + "("):
            if index and self.source.values[index - 1] == "fun":
                continue
            call = self.source.call(index, index + 1)
            if call.stop <= self.stop:
                result.append(call)
        return result

    def call(self, name: str) -> "Call":
        calls = self.calls(name)
        if len(calls) != 1:
            raise SourceError(f"expected one call {name}, found {len(calls)}")
        return calls[0]

    def block(self, anchor: str) -> "Region":
        """Require the brace immediately after an exact anchor, never search ahead."""
        index = self.one(anchor) + len(values(anchor))
        if index >= self.stop or self.source.values[index] != "{":
            raise SourceError(f"missing block after {anchor!r}")
        close = self.source.pairs[index]
        if close >= self.stop:
            raise SourceError(f"block escapes anchor {anchor!r}")
        return Region(self.source, index + 1, close)

    def encloses(self, other: "Region") -> bool:
        return self.source is other.source and self.start <= other.start and other.stop <= self.stop


class Call(Region):
    def __init__(self, source: "Source", start: int, opening: int):
        closing = source.pairs[opening]
        self.args = Region(source, opening + 1, closing)
        self.body = None
        stop = closing + 1
        if stop < len(source.tokens) and source.values[stop] == "{":
            end = source.pairs[stop]
            self.body = Region(source, stop + 1, end)
            stop = end + 1
        super().__init__(source, start, stop)

    def require_body(self) -> Region:
        if self.body is None:
            raise SourceError("missing trailing lambda")
        return self.body


class Source(Region):
    def __init__(self, text: str):
        self.raw = text
        self._tokens = tokenize(text)
        self.values = [token.value for token in self._tokens]
        self.pairs: dict[int, int] = {}
        stack = []
        for index, value in enumerate(self.values):
            if value in ("{", "(", "["):
                stack.append(index)
            elif value in ("}", ")", "]"):
                if not stack or self.values[stack[-1]] != {"}": "{", ")": "(", "]": "["}[value]:
                    raise SourceError("unbalanced Kotlin delimiters")
                opening = stack.pop()
                self.pairs[opening] = index
        if stack:
            raise SourceError("unclosed Kotlin delimiter")
        super().__init__(self, 0, len(self._tokens))

    @property
    def tokens(self) -> list[Token]:
        return self._tokens

    def call(self, name: str | int, opening: int | None = None) -> Call:
        if isinstance(name, int):
            assert opening is not None
            return Call(self, name, opening)
        return super().call(name)

    def function(self, name: str) -> Region:
        index = self.one("fun " + name + "(") + 2
        index = self.pairs[index] + 1  # Skip the entire signature, including default lambdas.
        if index < self.stop and self.values[index] == ":":
            # These guarded functions use simple named return types. Unsupported
            # type syntax fails closed instead of scanning into another declaration.
            index += 1
            if index >= self.stop or not re.fullmatch(r"[A-Za-z_]\w*", self.values[index]):
                raise SourceError(f"unsupported return type for function {name}")
            index += 1
            while index + 1 < self.stop and self.values[index] == "." and re.fullmatch(r"[A-Za-z_]\w*", self.values[index + 1]):
                index += 2
            if index < self.stop and self.values[index] == "?":
                index += 1
        if index < self.stop and self.values[index] == "{":
            return Region(self, index + 1, self.pairs[index])
        raise SourceError(f"missing block body for function {name}")


def no_calls(region: Region, names: tuple[str, ...]) -> bool:
    return all(not region.positions(name + "(") and not region.positions("::" + name) for name in names)


def no_buttons(region: Region) -> bool:
    tokens = region.tokens
    return not any(re.fullmatch(r"`?\w*Button`?", token.value) and
                   i + 1 < len(tokens) and tokens[i + 1].value in ("(", "{")
                   for i, token in enumerate(tokens))


def check_structure(root: Path = ROOT) -> dict[str, tuple[bool, str]]:
    checks: dict[str, tuple[bool, str]] = {}
    ui = root / UI_PATH
    names = ("EmbeddedSettingsPage", "ReceivePage", "GlassComponents", "TavernOperationModel",
             "ComputerInitializationContent", "BootstrapJobsSection", "NavigationMotion",
             "NavigationMotionPolicy", "FirstSetupPage", "TavernPresentation", "EmbeddedSetupAccess",
             "DeviceDetailPage")
    sources = {}
    for name in (*names, "MainActivity", "BootstrapProtocol"):
        path = (ui.parent if name in ("MainActivity", "BootstrapProtocol") else ui) / (name + ".kt")
        try:
            sources[name] = Source(path.read_text(encoding="utf-8"))
        except (OSError, UnicodeError, SourceError) as error:
            checks["read and parse " + name] = (False, str(error))
    if checks:
        return checks
    page, receive, nav, work, computer, jobs, motion, policy, first, presentation, access, device, main = (
        sources[name] for name in (*names, "MainActivity"))

    def check(name, predicate):
        try:
            checks[name] = (bool(predicate()), "")
        except SourceError as error:
            checks[name] = (False, str(error))

    def scaffold():
        return nav.function("GlassScaffold")

    def scroll():
        candidates = [call for call in scaffold().calls("Column") if call.args.has(".verticalScroll(rememberScrollState())")]
        if len(candidates) != 1:
            raise SourceError(f"expected one scrolling Column, found {len(candidates)}")
        return candidates[0]

    def first_call():
        return page.function("EmbeddedSettingsPage").call("FirstSetupPage")

    def start():
        return first_call().args.block("onStart =")

    def confirmed_start():
        start().call("canStart")
        # The call closes inside if (...), so require that enclosing guard explicitly.
        index = start().one("if (setupFlow.canStart(")
        closing = page.pairs[index + 1]
        if page.values[closing + 1] != "{":
            raise SourceError("missing confirmation guard body")
        return Region(page, closing + 2, page.pairs[closing + 1])

    def picker():
        index = page.one("val folderPicker = rememberLauncherForActivityResult(") + 3
        return page.call(index, index + 1).require_body()

    def footer():
        body = main.function("onCreate")
        navigation = body.call("AppBottomNavigation")
        columns = [call for call in body.calls("Column") if call.body and call.body.encloses(navigation)]
        if not columns:
            raise SourceError("navigation is not in the activity layout Column")
        layout = min(columns, key=lambda call: call.stop - call.start)
        content = [call for call in layout.require_body().calls("Box") if call.args.has("Modifier.weight(1f).fillMaxWidth()")]
        if len(content) != 1:
            raise SourceError("missing unique weighted activity content Box")
        return layout, navigation, Region(main, content[0].stop, layout.require_body().stop)

    def footer_is_terminal():
        layout, navigation, tail = footer()
        spacer = tail.call("Spacer")
        if not spacer.args.has("Modifier.fillMaxWidth().navigationBarsPadding()"):
            return False
        if main.values[navigation.stop:spacer.start] != ["else"] or spacer.stop != tail.stop:
            return False
        # Do not allow a control just outside the layout Column, still in its background.
        backgrounds = [call for call in main.function("onCreate").calls("AuroraBackground")
                       if call.body and call.body.encloses(layout)]
        # AuroraBackground uses a bare trailing lambda, not parentheses, in this source.
        background = main.function("onCreate").block("AuroraBackground") if not backgrounds else backgrounds[0].require_body()
        return background.encloses(layout) and layout.stop == background.stop

    def receive_action_precedes_list():
        content = receive.function("ReceivePage").call("GlassScaffold").require_body()
        action = content.call("ReceiveSelectionActions")
        listing = content.one("received.entries.forEachIndexed")
        list_brace = max((opening for opening, closing in receive.pairs.items()
                          if content.start <= opening < listing < closing <= content.stop
                          and receive.values[opening] == "{"), default=-1)
        if list_brace < 1 or receive.values[list_brace - 1] != "ListGroup":
            raise SourceError("file list is not inside its expected ListGroup")
        parents = lambda position: [opening for opening, closing in receive.pairs.items()
                                    if content.start - 1 <= opening < position < closing
                                    and receive.values[opening] == "{"]
        return action.stop < list_brace and max(parents(action.start)) == max(parents(list_brace))

    def bootstrap_release_closed():
        protocol = sources["BootstrapProtocol"]
        body = protocol.block("object BootstrapProtocol")
        declaration = body.one("const val RELEASE_ENABLED =")
        if any(protocol.values[opening] == "{" and body.start <= opening < declaration < closing
               for opening, closing in protocol.pairs.items()):
            return False
        value = declaration + len(values("const val RELEASE_ENABLED ="))
        if value >= body.stop or protocol.values[value] != "false":
            return False
        # End of this constant must be explicit or followed by a new declaration,
        # never a boolean operator or another part of the initializer expression.
        if value + 1 != body.stop and protocol.values[value + 1] not in {
                ";", "val", "var", "const", "private", "internal", "public", "fun", "data", "class", "object", "@"}:
            return False
        candidate = values("val ENABLED = RELEASE_ENABLED || BuildConfig.ISOLATED_CONTINUITY_CANDIDATE")
        start = body.one("val ENABLED =")
        stop = start + len(candidate)
        return protocol.values[start:stop] == candidate and (stop == body.stop or protocol.values[stop] in {
            ";", "val", "var", "const", "private", "internal", "public", "fun", "data", "class", "object", "@"})

    def imports_unique():
        paths = list(ui.glob("*.kt"))
        if not paths:
            return False
        for path in paths:
            lines = [line.strip() for line in path.read_text(encoding="utf-8").splitlines() if line.lstrip().startswith("import ")]
            if len(lines) != len(set(lines)):
                return False
        return True

    # Original 42 semantic guards, updated to the current extracted components.
    check("bootstrap history remains reachable for existing instances", lambda: page.block('if (visiblePage == "history")').has("BootstrapJobsSection(node)"))
    check("bootstrap status reads are bounded and not per-chunk", lambda: jobs.has("it.readRecentJobsPreserving(16)", "remember(live.jobId, live.phase, refresh)"))
    check("bootstrap refresh cannot mutate receiver or grant authority", lambda: no_calls(jobs, ("start", "resume", "authorize", "finish", "createBootstrapImport", "createComputerImport")))
    check("bootstrap permit display binds to current observed phase", lambda: jobs.has("val readStatus = observation.status(currentKey)", "rememberUpdatedState(currentKey)") and len(jobs.positions("if (readingKey == latestKey)")) == 2)
    check("bootstrap read failure clears old summaries", lambda: jobs.has("jobs = emptyList()", "observation.complete(readingKey, latestKey, failed = true, issue = issue)"))
    check("business work belongs to the activity ViewModel", lambda: work.has("class TavernOperationModel : ViewModel()", "get() = viewModelScope"))
    check("page disposal cannot cancel installation scope", lambda: page.has("val scope = operations.scope") and not page.has("rememberCoroutineScope"))
    check("both runtime entry points share operation state", lambda: len(main.positions("operations = tavernOperations")) == 2)
    check("returning to a page cannot recover live work", lambda: page.block("LaunchedEffect(operations.busy)").has("if (!operations.busy && !operations.recoveryChecked && operations.recoveryError.isBlank())", "retryStartupRecovery()") and page.function("retryStartupRecovery").has("if (operations.busy || operations.recoveryChecking) return"))
    check("UI imports contain no duplicates", imports_unique)
    check("home is the first navigation destination", lambda: nav.function("AppBottomNavigation").has('listOf("tavern" to "酒馆"'))
    check("home has an independent saveable state key", lambda: main.has('if (section == "tavern") "tavern"', 'SaveableStateProvider("$section:$currentRoute")'))
    check("system back returns to home", lambda: main.block('BackHandler(enabled = section != "tavern")').has('else section = "tavern"'))
    check("home separates setup, runtime and history", lambda: all(page.has(f'visiblePage == "{route}"') for route in ("home", "setup", "manage", "history")) and page.has("FirstSetupPage("))
    check("page transitions honor reduced motion", lambda: motion.has("val reducedMotion = LocalReducedMotion.current") and policy.has("from == to || reducedMotion"))
    check("motion follows navigation depth rather than status updates", lambda: page.has('NavigationLocation("tavern", route', 'val route = if (page == "setup") "setup:${setupFlow.step.name}" else page') and policy.has("to.depth.compareTo(from.depth)") and not motion.has("AnimatedContent"))
    check("top-level and detail pages share navigation motion", lambda: main.has("NavigationLocation(section, currentRoute", "currentStack.size - 1"))
    check("rapid switches cancel prior animation", lambda: motion.has("remember(location, reducedMotion)", "LaunchedEffect(progress)"))
    check("only active page has content and semantics", lambda: motion.function("NavigationMotion").call("Box").require_body().has("content()") and no_calls(motion, ("AnimatedContent",)) and no_calls(page, ("AnimatedContent",)))
    check("local page scroll state remains independent", lambda: page.has("pageStateHolder.SaveableStateProvider(visiblePage)"))
    check("computer guide precedes optional diagnostics", lambda: computer.function("ComputerInitializationContent").call("ComputerInitializationOverview").stop <= computer.function("ComputerInitializationContent").one("if (showJobs) BootstrapJobsSection("))
    check("current pane has an accessible title and heading", lambda: scaffold().has("semantics { paneTitle = title }") and nav.function("GlassTopAppBar").has("text = title", "semantics { heading() }"))
    check("device guidance does not point to first-run-only controls", lambda: not device.labels("首页的“添加我的酒馆”"))
    check("ordinary receive is labeled advanced", lambda: receive.function("ReceivePage").call("GlassScaffold").args.has('title = "高级文件接收"'))
    check("computer setup returns to source selection", lambda: page.function("returnToParent").has('page = if (page == "computer") "setup" else "home"'))
    check("bundled entry checks actual asset availability", lambda: page.has("EmbeddedHost.hasBundledTavern(context)", "if (hasBundledTavern)"))
    check("source picker cannot immediately import", lambda: no_calls(picker(), ("createSafImport", "createGithubInstall", "createComputerImport", "launchNewTask")) and picker().has("access.scanSaf(uri)"))
    check("all source candidates require confirmation", lambda: first.has("step == FirstSetupStep.Confirm && contextReady && !busy && !recoveryNeeded", "candidateGeneration == generation && candidatePath != null && candidatePath in candidates", "enabled = state.canStart(busy, recoveryNeeded, selectionGeneration, candidates, contextReady)", "onClick = onStart") and first.labels("确认并导入") and confirmed_start().has("manager.createSafImport(uri, candidate.relativePath)"))
    check("source scan state survives page recreation", lambda: work.has("safSelection by mutableStateOf(SetupSafSelection())") and picker().has("operations.safScanJob = scope.launch"))
    check("source scans invalidate earlier results", lambda: picker().has("operations.safSelection.begin(uri)", "operations.safScanJob?.cancel()") and len(picker().positions("operations.safSelection.generation == selection.generation")) == 4)
    check("source confirmation checks the current scan generation", lambda: first.has("contextReady && !busy && !recoveryNeeded") and confirmed_start().has("currentSelection.confirmedTree(setupFlow.candidateGeneration, it)", "operations.safSelection.clear(currentSelection.generation)", "access.hasPersistedReadPermission(uri)"))
    check("pending recovery is visible regardless of managed state", lambda: page.block('if (visiblePage == "history" && sourceSwitchRecoveryNeeded)').has("manager.createSourceSwitchRecovery()"))
    check("legacy SAF reimport remains reachable beyond recent tasks", lambda: page.has("setupTasks.drop(5).any") and page.labels("重新选择来源并导入", "重新选择旧导入的来源"))
    check("reimport confirmation explains existing-instance preservation", lambda: first.labels("将停止当前酒馆，保留源码恢复点并切换运行副本", "旧资料保持保留"))
    check("source permission is read-only", lambda: access.function("acquireReadPermission").has("takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)") and access.function("persistReadPermission").has("check(hasPersistedReadPermission(uri))") and not access.has("FLAG_GRANT_WRITE_URI_PERMISSION") and not page.has("FLAG_GRANT_WRITE_URI_PERMISSION"))
    check("network download has explicit confirmation", lambda: first.has("step == FirstSetupStep.Confirm && contextReady && !busy && !recoveryNeeded", "onClick = onStart") and first.labels("确认并开始下载") and confirmed_start().has("manager.createGithubInstall(githubMirror, npmRegistry)") and len(page.positions("createGithubInstall(")) == 1)
    check("computer initialization uses categories instead of files", lambda: presentation.function("ComputerInitializationOverview").labels("程序与依赖", "资料与扩展", "插件") and no_calls(computer, ("receive",)) and no_calls(presentation.function("ComputerInitializationOverview"), ("receive",)))
    check("bootstrap workflow retains release gate and explicit v2 scope", lambda: computer.block("if (!BootstrapProtocol.ENABLED)").has("ComputerInitializationOverview(") and no_calls(computer.block("if (!BootstrapProtocol.ENABLED)"), ("start", "resume", "authorize", "createComputerImport")) and computer.has("version = 2", "BootstrapProtocol.categories", "expected != selected", "scopeConfirmed = true") and no_calls(computer, ("receive", "createComputerImport")))
    check("setup cannot fall back to legacy manifest import", lambda: no_calls(page, ("createComputerImport",)) and page.has("ComputerInitializationContent("))
    check("runtime destination is honest", lambda: page.labels("embedded/tavern") and first.labels("文件夹是读取来源", "应用专属运行副本", "自选目标暂不可用", "不会修改来源文件"))
    check("receive is clearly separated from deployment", lambda: receive.labels("应用暂存区", "接收只保存并校验文件，不会覆盖酒馆"))
    check("manifest and receiver quotas stay distinct", lambda: receive.labels("仅凭清单失败无法判断手机磁盘不足"))

    # Layout boundaries and extracted components must be tested, not just copy.
    check("scaffold content stays inside the scrolling column", lambda: len(scaffold().calls("content")) == 1 and scroll().require_body().encloses(scaffold().call("content")))
    check("page actions stay inside the same scrolling column", lambda: len(scaffold().calls("pageActions")) == 1 and scroll().require_body().encloses(scaffold().call("pageActions")))
    check("legacy bottom action slots are absent", lambda: all(not source.has("bottomActions") for source in sources.values()) and all(not Source(path.read_text(encoding="utf-8")).has("bottomActions") for path in ui.glob("*.kt")))
    check("bottom navigation contains no business buttons", lambda: no_buttons(nav.function("AppBottomNavigation")))
    check("bottom navigation only calls navigation and decoration", lambda: all(
        token.value in {"Badge", "BadgedBox", "Column", "HorizontalDivider", "NavigationBar", "NavigationBarItem",
                        "Surface", "TabGlyph", "Text", "colors", "copy", "else", "forEach", "if", "listOf", "onSelect", "toString"}
        for i, token in enumerate(nav.function("AppBottomNavigation").tokens[:-1])
        if token.value.isidentifier() and nav.function("AppBottomNavigation").tokens[i + 1].value in ("(", "{")))
    check("activity footer contains only navigation or wizard spacing", lambda: no_buttons(footer()[2]) and all(token.value in ("AppBottomNavigation", "Spacer", "Modifier") for i, token in enumerate(footer()[2].tokens[:-1]) if token.value[:1].isupper() and footer()[2].tokens[i + 1].value in ("(", "{")))
    check("navigation and wizard spacing are terminal layout children", footer_is_terminal)
    check("top app bar stays above scrolling semantics", lambda: scaffold().call("GlassTopAppBar").args.has(".zIndex(1f)") and scaffold().call("GlassTopAppBar").stop <= scroll().start)
    check("receive selection action precedes the long file list", receive_action_precedes_list)
    check("receive action has a working guarded handler", lambda: receive.function("ReceivePage").call("GlassScaffold").require_body().call("ReceiveSelectionActions").args.has("selectedCount = selected.size", "onReceive =", "node.push.retryFailed()", "node.push.receive(selected.toList())") and presentation.function("ReceiveSelectionActions").call("GlassPrimaryButton").args.has("enabled = enabled && !receiving", "onClick = onReceive"))
    check("wizard confirmation and result actions use the scrollable slot", lambda: first.function("FirstSetupPage").call("GlassScaffold").args.has("pageActions = if (state.step == FirstSetupStep.Source) null else", "FirstSetupStep.Confirm", "onClick = onStart", "onClick = if (successful) onManage else onHistory"))
    check("wizard navigation is hidden and visibility is reset on disposal", lambda: main.has('if (section != "tavern" || !tavernWizardVisible) AppBottomNavigation(', "else Spacer(Modifier.fillMaxWidth().navigationBarsPadding())") and page.has('SideEffect { onWizardVisibilityChanged(page == "setup" || page == "computer") }', "DisposableEffect(Unit) { onDispose { onWizardVisibilityChanged(false) } }"))
    check("setup progress is bound to the durable selected task", lambda: page.has("val setupTask = setupTasks.firstOrNull { it.id == setupFlow.taskId }", "progress = setupTask?.let { FirstSetupProgress(it.state, it.stage, it.detail, it.cancelRequested) }") and first.has('val successful = progress?.state == "succeeded"'))
    check("setup confirmation waits for context and recovery", lambda: first.has("step == FirstSetupStep.Confirm && contextReady && !busy && !recoveryNeeded") and first_call().args.has("contextReady = instance != null && setupHistoryLoaded && operations.recoveryChecked"))
    check("presentation helpers do not submit computer initialization", lambda: no_calls(presentation, ("start", "resume", "authorize", "createComputerImport", "createBootstrapImport", "finish")))
    check("bootstrap release capability remains closed", bootstrap_release_closed)
    return checks


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root (also used by isolated mutation tests)")
    args = parser.parse_args(argv)
    try:
        checks = check_structure(args.root)
    except (OSError, UnicodeError, SourceError) as error:
        checks = {"read source inputs": (False, str(error))}
    for name, (ok, detail) in checks.items():
        print(f"{'PASS' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""))
    passed = sum(ok for ok, _ in checks.values())
    print(f"{passed}/{len(checks)} structure checks passed")
    return 0 if checks and passed == len(checks) else 1


if __name__ == "__main__":
    raise SystemExit(main())
