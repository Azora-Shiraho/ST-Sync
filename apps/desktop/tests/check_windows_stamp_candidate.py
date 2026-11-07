"""Qt-free configure/header/source boundary checks; never native acceptance.

Usage: python3 apps/desktop/tests/check_windows_stamp_candidate.py
       --cmake /path/to/cmake --compiler /path/to/g++
Synthetic WIN32 values below test CMake/preprocessor policy only. They never
compile or run the native adapter and must not be reported as Windows tests.
"""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

from check_windows_flat_candidate import without_flat_candidate

ROOT = Path(__file__).resolve().parents[3]
MODULE = ROOT / "cmake/stsync_windows_stamp_candidate.cmake"
GATE = ROOT / "apps/desktop/tests/windows_stamp_candidate_gate.hpp"
parser = argparse.ArgumentParser()
parser.add_argument("--cmake", required=True)
parser.add_argument("--compiler", required=True)
args = parser.parse_args()


def run(command):
    return subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=60)


class CandidateBoundary(unittest.TestCase):
    def configure(self, windows=True, tests=True, desktop=True, enabled=True,
                  name="stamp-copy-candidate", target="stsync_desktop_test_support", fixture=True):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            private = source / "apps/desktop/tests"
            private.mkdir(parents=True)
            for file in ("windows_stamp_reader.cpp", "windows_source_inspection.cpp"):
                (private / file).write_text("// Empty configure-only placeholder.\n")
            (source / "dummy.cpp").write_text("int configure_only;\n")
            on = lambda value: "ON" if value else "OFF"
            (source / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.24)
project(STSync LANGUAGES CXX)
# This is explicitly a configure-only model, NOT a target-platform assertion.
set(WIN32 {on(windows)})
set(STSYNC_BUILD_TESTS {on(tests)})
set(STSYNC_BUILD_DESKTOP {on(desktop)})
set(STSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE {on(enabled)})
include("{MODULE.as_posix()}")
foreach(item stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
  add_library(${{item}} STATIC dummy.cpp)
endforeach()
set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD {on(fixture)})
stsync_attach_windows_stamp_candidate({target})
foreach(item stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
  get_target_property(sources ${{item}} SOURCES)
  get_target_property(defines ${{item}} COMPILE_DEFINITIONS)
  if(STSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE AND item STREQUAL "stsync_desktop_test_support")
    list(LENGTH sources count)
    if(NOT count EQUAL 3 OR NOT defines STREQUAL "STSYNC_WINDOWS_STAMP_COPY_CANDIDATE=1")
      message(FATAL_ERROR "Candidate sources or marker missing")
    endif()
  elseif(NOT sources STREQUAL "dummy.cpp" OR defines MATCHES "STAMP_COPY_CANDIDATE")
    message(FATAL_ERROR "Candidate leaked to another target or disabled configuration")
  endif()
endforeach()
''', encoding="utf-8")
            return run([args.cmake, "-S", str(source), "-B", str(root / name),
                        "-DCMAKE_CXX_COMPILER=" + args.compiler])

    def test_enabled_fixture_receives_only_private_sources(self):
        result = self.configure()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled_configuration_changes_no_target(self):
        result = self.configure(windows=False, enabled=False, name="ordinary-build")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_invalid_platform_or_build_scope_fails(self):
        for settings in ({"windows": False}, {"tests": False}, {"desktop": False}):
            with self.subTest(settings=settings):
                result = self.configure(**settings)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("requires Windows, desktop and tests", result.stderr)

    def test_ordinary_build_directory_fails(self):
        result = self.configure(name="ordinary-build")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("separate stamp-copy-candidate", result.stderr)

    def test_production_and_unmarked_targets_fail(self):
        for settings, diagnostic in (({"target": "stsync_desktop_support"}, "non-fixture target"),
                                     ({"target": "missing_target"}, "non-fixture target"),
                                     ({"fixture": False}, "lacks the fixture boundary")):
            with self.subTest(settings=settings):
                result = self.configure(**settings)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(diagnostic, result.stderr)

    def test_explicit_header_boundary(self):
        # Header contains no Windows SDK declarations. Defining _WIN32 here
        # tests only the gate, never a simulated native API or ABI.
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "probe.cpp"
            source.write_text('#include "' + GATE.as_posix() + '"\nint main() {}\n')
            candidate = "STSYNC_WINDOWS_STAMP_COPY_CANDIDATE=1"
            fixture = "STSYNC_BOOTSTRAP_TEST_BUILD=1"
            positive = [candidate, fixture, "_WIN32=1"]
            for defines in ([], [candidate], [candidate, fixture], [candidate, "_WIN32=1"],
                            positive + ["STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1"], positive):
                result = run([args.compiler, "-std=c++20", "-fsyntax-only", str(source)] + ["-D" + d for d in defines])
                self.assertEqual(result.returncode == 0, defines == positive, result.stderr)

    def test_disabled_runtime_restores_exact_baseline(self):
        lines = without_flat_candidate((ROOT / "apps/desktop/src/runtime/native_bootstrap.cpp").read_text()).splitlines(keepends=True)
        result = []
        candidate = False
        keep_else = False
        blocks = 0
        for line in lines:
            if line.rstrip() == "#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)":
                self.assertFalse(candidate)
                candidate = True
                keep_else = False
                blocks += 1
            elif candidate and line.rstrip() == "#else":
                keep_else = True
            elif candidate and line.rstrip() == "#endif":
                candidate = False
                keep_else = False
            elif not candidate or keep_else:
                result.append(line)
        self.assertFalse(candidate)
        self.assertEqual(blocks, 4)
        restored = "".join(result)
        mutable = "                        std::atomic<bool>& cancelled) {\n"
        self.assertEqual(restored.count(mutable), 1)
        restored = restored.replace(mutable, "                        const std::atomic<bool>& cancelled) {\n")
        self.assertEqual(hashlib.sha256(restored.encode()).hexdigest(),
                         "803ce057dba5fa0441ea953cec86da8a10283e86b5afeb5f91541160fc433cc6")


if __name__ == "__main__":
    unittest.main(argv=[__file__])
