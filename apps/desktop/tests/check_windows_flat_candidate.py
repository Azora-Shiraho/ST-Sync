"""Qt-free policy checks, never a Windows build or copier acceptance.

The synthetic WIN32 flag exercises only CMake decision logic. Header probes
check an SDK-free guard with synthetic and compiler-predefined _WIN32 states.
Native compiler/SDK integration, ABI and copier acceptance remain Windows gates.
"""
import argparse
import hashlib
from itertools import product
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
MODULE = ROOT / "cmake/stsync_windows_flat_candidate.cmake"
GATE = ROOT / "apps/desktop/tests/windows_flat_candidate_gate.hpp"


def without_flat_candidate(text):
    """Select only the disabled arm of the exact candidate preprocessor guard."""
    output = []
    stack = []
    for line in text.splitlines(keepends=True):
        directive = line.strip()
        if directive == "#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)":
            stack.append([True, False])
        elif re.match(r"#\s*(if|ifdef|ifndef)\b", directive):
            if all(keep for _, keep in stack):
                output.append(line)
            stack.append([False, True])
        elif re.match(r"#\s*(else|elif)\b", directive) and stack:
            if stack[-1][0]:
                if directive != "#else":
                    raise ValueError("Unsupported candidate elif")
                stack[-1][1] = not stack[-1][1]
            elif all(keep for _, keep in stack):
                output.append(line)
        elif directive == "#endif" and stack:
            candidate, _ = stack.pop()
            if not candidate and all(keep for _, keep in stack):
                output.append(line)
        elif all(keep for _, keep in stack):
            output.append(line)
    if stack:
        raise ValueError("Unclosed preprocessor guard")
    return "".join(output)


def run(command):
    return subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)


class FlatCandidateBoundary(unittest.TestCase):
    def configure(self, windows=True, tests=True, desktop=True, enabled=True, stamp=False,
                  name="flat-copy-candidate", target="stsync_desktop_test_support", fixture=True):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            private = source / "apps/desktop/tests"
            private.mkdir(parents=True)
            for namepart in ("windows_flat_source.cpp", "windows_flat_source_native.cpp", "windows_source_inspection.cpp"):
                (private / namepart).write_text("// Configure-only placeholder.\n")
            (source / "dummy.cpp").write_text("int configure_only;\n")
            on = lambda value: "ON" if value else "OFF"
            (source / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.24)
project(STSync LANGUAGES CXX)
# This is a configure-only policy model, NOT a target-platform assertion.
set(WIN32 {on(windows)})
set(STSYNC_BUILD_TESTS {on(tests)})
set(STSYNC_BUILD_DESKTOP {on(desktop)})
set(STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE {on(enabled)})
set(STSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE {on(stamp)})
include("{MODULE.as_posix()}")
foreach(item stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
  add_library(${{item}} STATIC dummy.cpp)
endforeach()
set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD {on(fixture)})
stsync_attach_windows_flat_candidate({target})
foreach(item stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
  get_target_property(sources ${{item}} SOURCES)
  get_target_property(defines ${{item}} COMPILE_DEFINITIONS)
  get_target_property(interface_defines ${{item}} INTERFACE_COMPILE_DEFINITIONS)
  get_target_property(interface_includes ${{item}} INTERFACE_INCLUDE_DIRECTORIES)
  if(STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE AND item STREQUAL "stsync_desktop_test_support")
    list(LENGTH sources count)
    if(NOT count EQUAL 4 OR NOT defines STREQUAL "STSYNC_WINDOWS_FLAT_COPY_CANDIDATE=1" OR NOT interface_defines STREQUAL defines OR NOT interface_includes STREQUAL "${{PROJECT_SOURCE_DIR}}/apps/desktop/tests")
      message(FATAL_ERROR "Fixture sources or token-consistent marker missing")
    endif()
  elseif(NOT sources STREQUAL "dummy.cpp" OR defines MATCHES "FLAT_COPY_CANDIDATE" OR interface_defines MATCHES "FLAT_COPY_CANDIDATE")
    message(FATAL_ERROR "Candidate leaked into another target or disabled configuration")
  endif()
endforeach()
''', encoding="utf-8")
            return run([args.cmake, "-S", str(source), "-B", str(root / name), "-DCMAKE_CXX_COMPILER=" + args.compiler])

    def test_fixture_only_and_disabled(self):
        for settings in ({}, {"windows": False, "enabled": False, "name": "ordinary"}):
            result = self.configure(**settings)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_invalid_platform_and_scope(self):
        for settings in ({"windows": False}, {"tests": False}, {"desktop": False}):
            result = self.configure(**settings)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("requires Windows, desktop and tests", result.stderr)

    def test_wrong_directory_and_mixed_candidate(self):
        for settings, diagnostic in (({"name": "ordinary"}, "separate flat-copy-candidate"),
                                     ({"stamp": True}, "private-stamp candidate OFF")):
            result = self.configure(**settings)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(diagnostic, result.stderr)

    def test_production_and_unmarked_targets(self):
        for settings, diagnostic in (({"target": "stsync_desktop_support"}, "non-fixture target"),
                                     ({"target": "missing"}, "non-fixture target"),
                                     ({"fixture": False}, "lacks the fixture boundary")):
            result = self.configure(**settings)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(diagnostic, result.stderr)

    def compile_probe(self, source, text):
        source.write_text(text, encoding="utf-8")
        msvc = Path(args.compiler).stem.lower() in ("cl", "clang-cl")
        flags = (["/nologo", "/std:c++20", "/Zs", "/utf-8", "/W4", "/WX"] if msvc else
                 ["-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", "-Werror"])
        return run([args.compiler] + flags + [str(source)])

    def check_gate(self, source, candidate, fixture, production, windows, expected):
        states = [("STSYNC_WINDOWS_FLAT_COPY_CANDIDATE", candidate),
                  ("STSYNC_BOOTSTRAP_TEST_BUILD", fixture),
                  ("STSYNC_BOOTSTRAP_PRODUCTION_BUILD", production)]
        if windows is not None:
            # Only this SDK-free policy fixture overrides the target macro.
            # Undefine first: Windows-target compilers already define _WIN32.
            states.append(("_WIN32", windows))
        text = ""
        for name, enabled in states:
            text += f"#undef {name}\n"
            if enabled:
                text += f"#define {name} 1\n"
        text += '#include "' + GATE.as_posix() + '"\nint main() {}\n'
        result = self.compile_probe(source, text)
        diagnostic = result.stdout + result.stderr
        self.assertEqual(result.returncode == 0, expected, diagnostic)
        if not expected:
            self.assertIn("explicit candidate definition" if not candidate else
                          "isolated Windows fixture build", diagnostic)

    def test_explicit_gate(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "probe.cpp"
            for windows, candidate, fixture, production in product((False, True), repeat=4):
                with self.subTest(windows=windows, candidate=candidate, fixture=fixture,
                                  production=production):
                    self.check_gate(source, candidate, fixture, production, windows,
                                    windows and candidate and fixture and not production)

    def test_compiler_predefined_platform_gate(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "probe.cpp"
            platform_results = []
            # Probe the compiler target, not Python's host or its executable name.
            # Complementary controls distinguish a missing macro from tool failure.
            for windows in (False, True):
                condition = "!defined(_WIN32)" if windows else "defined(_WIN32)"
                result = self.compile_probe(source, f'''#if {condition}
#error "Compiler _WIN32 state differs from this control."
#endif
int main() {{}}
''')
                platform_results.append(result)
            self.assertEqual(sum(result.returncode == 0 for result in platform_results), 1,
                             "\n".join(result.stdout + result.stderr for result in platform_results))
            windows = platform_results[1].returncode == 0
            failed_control = platform_results[0 if windows else 1]
            self.assertIn("Compiler _WIN32 state differs", failed_control.stdout + failed_control.stderr)
            for candidate, fixture, production in product((False, True), repeat=3):
                with self.subTest(windows=windows, candidate=candidate, fixture=fixture,
                                  production=production):
                    # None preserves the compiler's unmodified _WIN32 state.
                    self.check_gate(source, candidate, fixture, production, None,
                                    windows and candidate and fixture and not production)

    def test_disabled_source_bytes_match_27f79f2_except_reviewed_diagnostics(self):
        expected = {
            "apps/desktop/src/runtime/native_bootstrap.cpp": "1d38cceaf882261b7bc325ba7a5645c90af72d68d2741e470d28601fb496cc6e",
            "apps/desktop/src/runtime/native_bootstrap.hpp": "b2110c5d039a30130193759b43b211866ae58ba2998b3f3102700561f697d35e",
            "apps/desktop/tests/bootstrap_test_access.hpp": "bb6d339b7cbed74718261daf908516e46d5773e8425f35230ceaf2db15f1e7e9",
        }
        for path, digest in expected.items():
            restored = without_flat_candidate((ROOT / path).read_text(encoding="utf-8"))
            if path.endswith("native_bootstrap.cpp"):
                # Keep the historical executable baseline pinned. Allow only
                # these reviewed diagnostic/comment replacements, exactly once.
                # This is a source boundary check, not a Qt compile or test.
                changes = (
                    ("    // A system snapshot alone does not establish application consistency.\n", ""),
                    ("外部写入影响尚未排除，应用资料保存一致性也未验证。停止酒馆或创建系统快照都不能单独证明全部资料已保存；未创建或发布初始化副本。",
                     "外部写入尚未排除，缺少完整源端停写或系统快照证明；未创建或发布初始化副本。"),
                )
                for current, previous in changes:
                    self.assertEqual(restored.count(current), 1, path)
                    restored = restored.replace(current, previous)
            self.assertEqual(hashlib.sha256(restored.encode()).hexdigest(), digest, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake", required=True)
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    unittest.main(argv=[__file__])
