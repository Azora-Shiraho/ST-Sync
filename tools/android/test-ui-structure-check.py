#!/usr/bin/env python3
"""Run the real guard against isolated source mutations; never edit product files."""
from __future__ import annotations

import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
SCRIPT = Path(__file__).with_name("check-ui-structure.py")
spec = importlib.util.spec_from_file_location("ui_structure_guard", SCRIPT)
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)
ROOT = SCRIPT.resolve().parents[2]
UI = guard.UI_PATH
GLASS = UI / "GlassComponents.kt"
MAIN = UI.parent / "MainActivity.kt"
FIRST = UI / "FirstSetupPage.kt"
PAGE = UI / "EmbeddedSettingsPage.kt"
PRESENTATION = UI / "TavernPresentation.kt"
COMPUTER = UI / "ComputerInitializationContent.kt"
RECEIVE = UI / "ReceivePage.kt"


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise AssertionError(f"mutation anchor must be unique: {old!r}")
    return text.replace(old, new, 1)


def insert_in_function(text, name, addition):
    source = guard.Source(text)
    body = source.function(name)
    offset = source.tokens[body.stop].start
    return text[:offset] + addition + "\n" + text[offset:]


def move_out_of_scroll(text, name):
    source = guard.Source(text)
    scaffold = source.function("GlassScaffold")
    scroll = next(call for call in scaffold.calls("Column") if call.args.has(".verticalScroll(rememberScrollState())"))
    if name == "content":
        call = scaffold.call("content")
        start, stop = call.start, call.stop
    else:
        start = scaffold.one("if (pageActions != null)")
        brace = start + len(guard.values("if (pageActions != null)"))
        stop = source.pairs[brace] + 1
    begin, end = source.tokens[start].start, source.tokens[stop - 1].end
    destination = source.tokens[scroll.stop - 1].end
    chunk = text[begin:end]
    return text[:begin] + text[end:destination] + "\n" + chunk + text[destination:]


class GuardMutations(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="stsync-ui-guard-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        shutil.copytree(ROOT / UI, self.root / UI)
        for name in ("MainActivity.kt", "BootstrapProtocol.kt"):
            shutil.copy2(ROOT / UI.parent / name, self.root / UI.parent / name)

    def run_guard(self):
        result = subprocess.run([sys.executable, str(SCRIPT), "--root", str(self.root)],
                                capture_output=True, text=True, encoding="utf-8", timeout=30)
        self.assertNotIn("Traceback", result.stdout + result.stderr)
        return result

    def mutate(self, path, transform, expected):
        target = self.root / path
        original = target.read_text(encoding="utf-8")
        changed = transform(original)
        self.assertNotEqual(original, changed, "mutation must change source")
        target.write_text(changed, encoding="utf-8")
        result = self.run_guard()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("FAIL " + expected, result.stdout)

    def test_baseline(self):
        result = self.run_guard()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreaterEqual(result.stdout.count("PASS "), 51)
        self.assertNotIn("FAIL ", result.stdout)

    def test_missing_pane_title(self):
        self.mutate(GLASS, lambda text: replace_once(text, ".semantics { paneTitle = title }", ""),
                    "current pane has an accessible title and heading")

    def test_missing_top_heading(self):
        self.mutate(GLASS, lambda text: replace_once(text, ".semantics { heading() }", ""),
                    "current pane has an accessible title and heading")

    def test_fixed_page_actions(self):
        self.mutate(GLASS, lambda text: move_out_of_scroll(text, "pageActions"),
                    "page actions stay inside the same scrolling column")

    def test_fixed_content(self):
        self.mutate(GLASS, lambda text: move_out_of_scroll(text, "content"),
                    "scaffold content stays inside the scrolling column")

    def test_legacy_bottom_slot(self):
        self.mutate(GLASS, lambda text: text.replace("pageActions", "bottomActions"),
                    "legacy bottom action slots are absent")

    def test_button_in_navigation(self):
        self.mutate(GLASS, lambda text: insert_in_function(text, "AppBottomNavigation", 'Button(onClick = {}) { Text("安装") }'),
                    "bottom navigation contains no business buttons")

    def test_outlined_button_in_navigation(self):
        self.mutate(GLASS, lambda text: insert_in_function(text, "AppBottomNavigation", 'OutlinedButton(onClick = {}) { Text("安装") }'),
                    "bottom navigation contains no business buttons")

    def test_icon_button_in_navigation(self):
        self.mutate(GLASS, lambda text: insert_in_function(text, "AppBottomNavigation", 'IconButton(onClick = {}) { Text("安装") }'),
                    "bottom navigation contains no business buttons")

    def test_business_helper_in_navigation(self):
        self.mutate(GLASS, lambda text: insert_in_function(text, "AppBottomNavigation", "ReceiveSelectionActions(0, 0, false, false, true, {})"),
                    "bottom navigation only calls navigation and decoration")

    def test_button_after_wizard_spacing(self):
        self.mutate(MAIN, lambda text: replace_once(text, "else Spacer(Modifier.fillMaxWidth().navigationBarsPadding())",
                    'else Spacer(Modifier.fillMaxWidth().navigationBarsPadding())\nButton(onClick = {}) { Text("安装") }'),
                    "navigation and wizard spacing are terminal layout children")

    def test_button_after_navigation_branch(self):
        def change(text):
            source = guard.Source(text)
            call = source.function("onCreate").call("AppBottomNavigation")
            start, stop = source.tokens[call.start].start, source.tokens[call.stop - 1].end
            return text[:start] + "{ " + text[start:stop] + '\nOutlinedButton(onClick = {}) { Text("安装") }\n}' + text[stop:]
        self.mutate(MAIN, change, "navigation and wizard spacing are terminal layout children")

    def test_custom_control_after_layout_column(self):
        def change(text):
            source = guard.Source(text)
            background = source.function("onCreate").block("AuroraBackground")
            offset = source.tokens[background.stop].start
            return text[:offset] + "BusinessControl()\n" + text[offset:]
        self.mutate(MAIN, change, "navigation and wizard spacing are terminal layout children")

    def test_missing_top_z_index(self):
        self.mutate(GLASS, lambda text: replace_once(text, ".zIndex(1f)", ""),
                    "top app bar stays above scrolling semantics")

    def test_missing_receive_action(self):
        self.mutate(RECEIVE, lambda text: replace_once(text, "ReceiveSelectionActions(", "MissingSelectionActions("),
                    "receive selection action precedes the long file list")

    def test_receive_action_after_list(self):
        def change(text):
            source = guard.Source(text)
            action = source.function("ReceivePage").call("ReceiveSelectionActions")
            # ListGroup uses a bare trailing lambda in the current source.
            list_anchor = source.one("received.entries.forEachIndexed")
            opening = max(index for index, close in source.pairs.items()
                          if source.values[index] == "{" and index < list_anchor < close)
            # The innermost enclosing block at this anchor is the ListGroup lambda.
            destination = source.tokens[source.pairs[opening]].end
            start, stop = source.tokens[action.start].start, source.tokens[action.stop - 1].end
            return text[:start] + text[stop:destination] + "\n" + text[start:stop] + text[destination:]
        self.mutate(RECEIVE, change, "receive selection action precedes the long file list")

    def test_file_list_anchor_cannot_come_from_another_function(self):
        self.mutate(RECEIVE, lambda text: replace_once(text, "received.entries.forEachIndexed", "received.entries.asSequence().forEachIndexed")
                    + "\nprivate fun Decoy() { received.entries.forEachIndexed { } }\n",
                    "receive selection action precedes the long file list")

    def test_computer_diagnostics_anchor_cannot_come_from_another_function(self):
        self.mutate(COMPUTER, lambda text: replace_once(text, "if (showJobs) BootstrapJobsSection(", "if (diagnosticsVisible) BootstrapJobsSection(")
                    + "\nprivate fun Decoy() { if (showJobs) BootstrapJobsSection(node) }\n",
                    "computer guide precedes optional diagnostics")

    def test_missing_receive_callback(self):
        self.mutate(PRESENTATION, lambda text: replace_once(text, "onClick = onReceive,", "onClick = {},"),
                    "receive action has a working guarded handler")

    def test_missing_confirmation_step(self):
        self.mutate(FIRST, lambda text: replace_once(text, "step == FirstSetupStep.Confirm && contextReady", "step == FirstSetupStep.Source && contextReady"),
                    "all source candidates require confirmation")

    def test_missing_confirmation_handler_guard(self):
        self.mutate(PAGE, lambda text: replace_once(text, "if (setupFlow.canStart(", "if (uncheckedStart("),
                    "network download has explicit confirmation")

    def test_missing_confirmation_copy(self):
        self.mutate(FIRST, lambda text: replace_once(text, '"确认并导入"', '"导入"'),
                    "all source candidates require confirmation")

    def test_picker_starts_import_early(self):
        self.mutate(PAGE, lambda text: replace_once(text, "val found = access.scanSaf(uri)", "val found = access.scanSaf(uri)\nmanager.createSafImport(uri, \"\")"),
                    "source picker cannot immediately import")

    def test_missing_computer_guide_anchor(self):
        self.mutate(COMPUTER, lambda text: replace_once(text, "ComputerInitializationOverview(", "MissingOverview("),
                    "computer guide precedes optional diagnostics")

    def test_release_capability_enabled(self):
        self.mutate(UI.parent / "BootstrapProtocol.kt", lambda text: replace_once(text, "const val RELEASE_ENABLED = false", "const val RELEASE_ENABLED = true"),
                    "bootstrap release capability remains closed")

    def test_release_capability_expression_cannot_start_with_false(self):
        self.mutate(UI.parent / "BootstrapProtocol.kt", lambda text: replace_once(text, "const val RELEASE_ENABLED = false", "const val RELEASE_ENABLED = false || true"),
                    "bootstrap release capability remains closed")

    def test_candidate_gate_cannot_be_unconditional(self):
        self.mutate(UI.parent / "BootstrapProtocol.kt", lambda text: replace_once(text,
                    "val ENABLED = RELEASE_ENABLED || BuildConfig.ISOLATED_CONTINUITY_CANDIDATE",
                    "val ENABLED = RELEASE_ENABLED || true"),
                    "bootstrap release capability remains closed")

    def test_missing_input_is_failure(self):
        (self.root / FIRST).unlink()
        result = self.run_guard()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("FAIL read and parse FirstSetupPage", result.stdout)

    def test_missing_function_does_not_borrow_next_body(self):
        self.mutate(GLASS, lambda text: replace_once(text, "fun GlassScaffold(", "fun RemovedScaffold("),
                    "scaffold content stays inside the scrolling column")

    def test_unbalanced_input_is_failure(self):
        self.mutate(GLASS, lambda text: text + "\n{", "read and parse GlassComponents")

    def test_comments_do_not_supply_missing_anchor(self):
        self.mutate(GLASS, lambda text: replace_once(text, ".semantics { paneTitle = title }", "/* .semantics { paneTitle = title } */"),
                    "current pane has an accessible title and heading")

    def test_strings_comments_and_default_lambdas_do_not_change_structure(self):
        target = self.root / GLASS
        text = target.read_text(encoding="utf-8")
        text = replace_once(text, "pageActions: (@Composable () -> Unit)? = null,",
                            'pageActions: (@Composable () -> Unit)? = { Text("} default {") },')
        text = insert_in_function(text, "GlassScaffold", '''
            // } content() pageActions() Button() {
            /* } /* nested { */ OutlinedButton() */
            val guardLiteral = "} ${listOf("{", "}").joinToString("}")} {"
            val guardRaw = """} ${"{"} /* not a comment */ {"""
            val guardChar = '}'
        ''')
        target.write_text(text, encoding="utf-8")
        result = self.run_guard()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


# Verify every forbidden operation at both extracted boundaries, not just the label.
def submission_test(path, function, method):
    def test(self):
        if path == COMPUTER:
            self.mutate(path, lambda text: replace_once(text, "if (!BootstrapProtocol.ENABLED) {",
                        f"if (!BootstrapProtocol.ENABLED) {{ node.bootstrap.{method}()"),
                        "bootstrap workflow retains release gate and explicit v2 scope")
        else:
            self.mutate(path, lambda text: insert_in_function(text, function, f"node.bootstrap.{method}()"),
                        "presentation helpers do not submit computer initialization")
    return test


for location, path, function in (("computer", COMPUTER, "ComputerInitializationContent"),
                                 ("presentation", PRESENTATION, "ComputerInitializationOverview")):
    for method in ("start", "resume", "authorize", "createComputerImport"):
        setattr(GuardMutations, f"test_{location}_forbids_{method}", submission_test(path, function, method))


class RegionParsing(unittest.TestCase):
    def test_default_lambda_is_not_function_body(self):
        source = guard.Source('fun Target(callback: () -> Unit = { ignored() }) { actual() } fun Next() { wrong() }')
        body = source.function("Target")
        self.assertTrue(body.has("actual()"))
        self.assertFalse(body.has("ignored()"))
        self.assertFalse(body.has("wrong()"))

    def test_expression_body_does_not_borrow_next_function(self):
        source = guard.Source('fun Target(): Unit = run { expression() }; fun Next() { wrong() }')
        with self.assertRaises(guard.SourceError):
            source.function("Target")

    def test_missing_body_does_not_borrow_next_function(self):
        source = guard.Source('fun Target()\nfun Next() { wrong() }')
        with self.assertRaises(guard.SourceError):
            source.function("Target")

    def test_external_declaration_does_not_borrow_class_body(self):
        source = guard.Source("external fun Target()\nclass Other { borrowed() }")
        with self.assertRaises(guard.SourceError):
            source.function("Target")

    def test_abstract_declaration_does_not_borrow_init_body(self):
        source = guard.Source("abstract fun Target(): Unit\ninit { borrowed() }")
        with self.assertRaises(guard.SourceError):
            source.function("Target")

    def test_unterminated_literals_fail_closed(self):
        for text in ('fun Target() { "unfinished', '/* unfinished', 'val text = "${unfinished'):
            with self.subTest(text=text), self.assertRaises(guard.SourceError):
                guard.Source(text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
