"""Qt-free policy checks, never a Windows build or copier acceptance.

The synthetic WIN32 flag below exercises only CMake decision logic. Native
compiler arguments, SDK ABI and source-file integration remain Windows gates.
"""
import argparse
import hashlib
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

    def test_explicit_gate(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "probe.cpp"
            source.write_text('#include "' + GATE.as_posix() + '"\nint main() {}\n')
            candidate, fixture = "STSYNC_WINDOWS_FLAT_COPY_CANDIDATE=1", "STSYNC_BOOTSTRAP_TEST_BUILD=1"
            positive = [candidate, fixture, "_WIN32=1"]
            for defines in ([], [candidate], [candidate, fixture], [candidate, "_WIN32=1"],
                            positive + ["STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1"], positive):
                msvc = Path(args.compiler).stem.lower() in ("cl", "clang-cl")
                flags = ["/nologo", "/std:c++20", "/Zs", "/utf-8"] if msvc else ["-std=c++20", "-fsyntax-only"]
                prefix = "/D" if msvc else "-D"
                result = run([args.compiler] + flags + [str(source)] + [prefix + x for x in defines])
                self.assertEqual(result.returncode == 0, defines == positive, result.stderr)

    def test_disabled_source_bytes_match_27f79f2(self):
        expected = {
            "apps/desktop/src/runtime/native_bootstrap.cpp": "1d38cceaf882261b7bc325ba7a5645c90af72d68d2741e470d28601fb496cc6e",
            "apps/desktop/src/runtime/native_bootstrap.hpp": "b2110c5d039a30130193759b43b211866ae58ba2998b3f3102700561f697d35e",
            "apps/desktop/tests/bootstrap_test_access.hpp": "bb6d339b7cbed74718261daf908516e46d5773e8425f35230ceaf2db15f1e7e9",
        }
        for path, digest in expected.items():
            restored = without_flat_candidate((ROOT / path).read_text())
            self.assertEqual(hashlib.sha256(restored.encode()).hexdigest(), digest, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake", required=True)
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    unittest.main(argv=[__file__])
