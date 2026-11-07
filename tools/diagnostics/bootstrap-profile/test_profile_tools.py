#!/usr/bin/env python3
"""Qt-free checks of the opt-in tooling, not of the Qt bootstrap runtime."""
import argparse
import hashlib
import json
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from summarize import PREFIX, read_text, summarize

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[2] / "apps/desktop/src/runtime/native_bootstrap.cpp"
POLICY = SOURCE.with_name("bootstrap_storage_probe.hpp")
SORT_POLICY = SOURCE.with_name("bootstrap_sort_record.hpp")
EXPECTED = "142db72b7e5f8067d912d6a86673a6e52f7f4f52ba3d38c88b2a21ea0d2e42fb"
parser = argparse.ArgumentParser()
parser.add_argument("--header-test", required=True)
parser.add_argument("--cmake", required=True)
parser.add_argument("--compiler", required=True)
args = parser.parse_args()


def run(command):
    return subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace")


class ProfileTools(unittest.TestCase):
    def test_counter_json_and_partial_log(self):
        result = run([args.header_test])
        self.assertEqual(result.returncode, 0, result.stderr)
        report = summarize(result.stderr)
        self.assertEqual(len(report["profiles"]), 1)
        profile = report["profiles"][0]
        self.assertTrue(profile["thread_finished"])
        self.assertEqual(profile["files"], 512)
        self.assertEqual(profile["storage_calls"], 1)
        self.assertEqual(profile["buckets"]["storage_construct"]["calls"], 1)
        self.assertEqual(profile["buckets"]["storage_refresh"]["calls"], 1)
        self.assertEqual(profile["buckets"]["verify"]["calls"], 2)
        self.assertEqual(profile["buckets"]["cleanup"]["calls"], 1)
        operations = profile["operations"]
        self.assertEqual(operations["scan"]["key_open"]["calls"], 1)
        self.assertEqual(operations["scan"]["iterator_open"]["calls"], 1)
        self.assertEqual(operations["scan"]["source_open"]["calls"], 1)
        self.assertEqual(operations["scan"]["blob_commit"]["calls"], 0)
        self.assertEqual(operations["scan"]["source_read"]["calls"], 1)
        self.assertEqual(operations["verify"]["source_read"]["calls"], 1)
        self.assertEqual(operations["verify"]["candidate_stamp_setup"]["calls"], 1)
        self.assertEqual(operations["verify"]["candidate_stamp_read"]["calls"], 1)
        self.assertEqual(operations["cleanup"]["iterator_next"]["calls"], 1)
        self.assertEqual(operations["setup"]["blob_commit"]["calls"], 0)
        self.assertEqual(profile["checkpoints"]["completion"]["query_ns"], 0)
        progress = [row["files"] for row in profile["events"] if row["event"] == "scan_progress"]
        self.assertEqual(progress, [1, 256, 512])
        lines = result.stderr.splitlines()
        partial = summarize("\n".join(lines[:-1]))["profiles"][0]
        self.assertFalse(partial["thread_finished"])
        self.assertEqual(partial["files"], 512)
        # Older logs remain readable; absent leaf data is never invented.
        old_rows = [json.loads(line[len(PREFIX):]) for line in lines]
        overlapping = [dict(row) for row in old_rows]
        overlapping[-1]["buckets"] = {**old_rows[-1]["buckets"], "scan": {"calls": 1, "ns": 0, "max_ns": 0}}
        with self.assertRaisesRegex(ValueError, "overlap or exceed"):
            summarize("\n".join(PREFIX + json.dumps(row) for row in overlapping))
        old_rows[-1].pop("operations")
        old_rows[-1].pop("safe_path_details")
        old = summarize("\n".join(PREFIX + json.dumps(row) for row in old_rows))["profiles"][0]
        self.assertNotIn("operations", old)
        self.assertNotIn("scan_unattributed_ns", old)
        with self.assertRaises(ValueError):
            summarize("no timing data")
        with self.assertRaises(ValueError):
            summarize("\n".join(lines[1:]))
        with self.assertRaises(ValueError):
            summarize(result.stderr + lines[-1])
        with self.assertRaises(ValueError):
            summarize(PREFIX + "{broken}")

    def test_safe_path_children_are_nested_and_legacy_logs_remain_readable(self):
        result = run([args.header_test])
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = [json.loads(line[len(PREFIX):]) for line in result.stderr.splitlines()]
        profile = summarize(result.stderr)["profiles"][0]
        details = profile["safe_path_details"]
        before = details["scan"]["scan_before"]
        self.assertEqual(before["calls"], 4)
        self.assertEqual({name: value["calls"] for name, value in before["parts"].items()},
                         {"validate": 4, "split": 3, "join": 4, "is_symlink": 4, "canonical": 3, "clean": 3})
        self.assertEqual(details["scan"]["scan_after"]["calls"], 1)
        self.assertEqual(details["scan"]["scan_after"]["parts"]["canonical"]["calls"], 1)
        self.assertEqual(details["verify"]["verify"]["calls"], 1)
        self.assertEqual(details["cleanup"]["other"]["calls"], 1)
        self.assertEqual(details["finalize"]["other"]["calls"], 1)
        for contexts in profile["safe_path_unattributed_ns"].values():
            self.assertTrue(all(value >= 0 for value in contexts.values()))
        # v3 had aggregate safe_path operations, but no child family. Never
        # invent children or change disjoint accounting when reading old logs.
        legacy = json.loads(json.dumps(rows))
        legacy[-1].pop("safe_path_details")
        old = summarize("\n".join(PREFIX + json.dumps(row) for row in legacy))["profiles"][0]
        self.assertNotIn("safe_path_details", old)
        self.assertEqual(old["operation_totals_ns"], profile["operation_totals_ns"])
        self.assertEqual(old["scan_unattributed_ns"], profile["scan_unattributed_ns"])
        for corruption in ("overlap", "parent", "negative", "parts", "contexts", "regions", "operations", "orphan", "parent_type", "part_type", "bool_ns"):
            broken = json.loads(json.dumps(rows))
            end = broken[-1]
            group = end["safe_path_details"]["scan"]["scan_before"]
            if corruption == "overlap": group["parts"]["validate"]["ns"] = group["ns"] + 1
            elif corruption == "parent": group["calls"] += 1
            elif corruption == "negative": group["parts"]["validate"]["ns"] = -1
            elif corruption == "parts": group["parts"].pop("clean")
            elif corruption == "contexts": end["safe_path_details"]["scan"].pop("other")
            elif corruption == "regions": end["safe_path_details"].pop("setup")
            elif corruption == "operations": end.pop("operations")
            elif corruption == "orphan": end["safe_path_details"]["setup"]["other"]["parts"]["validate"]["calls"] = 1
            elif corruption == "parent_type": end["safe_path_details"]["scan"]["scan_before"] = None
            elif corruption == "part_type": group["parts"]["validate"] = None
            elif corruption == "bool_ns": group["parts"]["validate"]["ns"] = True
            with self.subTest(corruption=corruption), self.assertRaises(ValueError):
                summarize("\n".join(PREFIX + json.dumps(row) for row in broken))

    def test_powershell_encodings(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "log"
            for encoding in ("utf-8-sig", "utf-16", "utf-8"):
                for newline in ("\n", "\r\n"):
                    with self.subTest(encoding=encoding, newline=repr(newline)):
                        text = "timing" + newline
                        path.write_bytes(text.encode(encoding))
                        self.assertEqual(read_text(path), text)

    def overlay(self, source, output, digest=EXPECTED, candidate=False):
        return run([sys.executable, str(HERE / "make_overlay.py"), "--source", str(source),
                    "--output", str(output), "--expected-sha256", digest] +
                   (["--windows-stamp-candidate"] if candidate else []))

    def test_overlay_guards_and_call_preservation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            inside = self.overlay(SOURCE, SOURCE.parent)
            self.assertNotEqual(inside.returncode, 0)
            self.assertIn("Output must be outside", inside.stderr)
            bad = self.overlay(SOURCE, root / "bad", "0" * 64)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("Source SHA-256 mismatch", bad.stderr)
            self.assertFalse((root / "bad").exists())
            changed = root / "changed.cpp"
            changed.write_text(SOURCE.read_text(encoding="utf-8").replace(
                "return QStorageInfo(directory);", "return QStorageInfo(directory); /* drift */"),
                encoding="utf-8", newline="\n")
            drift = self.overlay(changed, root / "drift", hashlib.sha256(changed.read_bytes()).hexdigest())
            # A source digest alone cannot authorize changed replacement anchors.
            self.assertNotEqual(drift.returncode, 0)
            self.assertFalse((root / "drift").exists())
            output = root / "overlay"
            valid = self.overlay(SOURCE, output)
            self.assertEqual(valid.returncode, 0, valid.stderr)
            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["source_sha256"], EXPECTED)
            self.assertEqual(manifest["policy_sha256"], hashlib.sha256(POLICY.read_bytes()).hexdigest())
            self.assertEqual(manifest["sort_policy_sha256"], hashlib.sha256(SORT_POLICY.read_bytes()).hexdigest())
            original = SOURCE.read_text(encoding="utf-8")
            profiled = (output / "native_bootstrap_profiled.cpp").read_text(encoding="utf-8")
            restored = re.sub(r'/\*STSYNC_PROFILE_INSERT_BEGIN\*/.*?/\*STSYNC_PROFILE_INSERT_END\*/', '', profiled, flags=re.S)
            for function, enum in (("timed_operation", "Operation"), ("timed_safe_path_part", "SafePathPart"),
                                   ("with_safe_path_context", "SafePathContext")):
                pattern = (r'/\*STSYNC_PROFILE_EXPR_BEGIN\*/bootstrap_profile::' + function + r'\(bootstrap_profile::' +
                           enum + r'::\w+, \[&\]\(\) -> decltype\(auto\) \{ return (.*?); \}\)/\*STSYNC_PROFILE_EXPR_END\*/')
                restored = re.sub(pattern, r'\1', restored, flags=re.S)
            self.assertEqual(restored, original)
            self.assertNotIn("STSYNC_PROFILE_", restored)
            self.assertEqual(manifest["profile_schema"], 4)
            self.assertEqual(profiled.count('bootstrap_profile::SafePathSpan profile_safe_path;'), 1)
            for context in ("ScanBefore", "ScanAfter", "Verify"):
                self.assertEqual(profiled.count('SafePathContext::' + context), 1)
            for part in ("Validate", "Split", "Join", "IsSymlink", "Canonical", "Clean"):
                self.assertEqual(profiled.count('SafePathPart::' + part), 1)
            self.assertFalse(manifest["windows_stamp_candidate"])
            self.assertEqual(manifest["stamp_inputs"], [])
            for operation in ("return QStorageInfo(directory);", "storage.refresh();", "probe.check(file_bytes, resolve,",
                              "blob.commit()", "keyfile.flush()", "QFile::setPermissions(blob_path, QFile::ReadOwner)",
                              'storage(QStringLiteral("summary"), 32768)'):
                copies = 2 if operation in ("blob.commit()", "keyfile.flush()", "QFile::setPermissions(blob_path, QFile::ReadOwner)") else 1
                self.assertEqual(original.count(operation), copies, operation)
                self.assertEqual(original.count(operation), profiled.count(operation), operation)

    def test_cmake_isolation_and_mutation_rejection(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            runtime = source / "apps/desktop/src/runtime"
            runtime.mkdir(parents=True)
            (runtime / SOURCE.name).write_bytes(SOURCE.read_bytes())
            (runtime / POLICY.name).write_bytes(POLICY.read_bytes())
            (runtime / SORT_POLICY.name).write_bytes(SORT_POLICY.read_bytes())
            overlay = root / "overlay"
            self.assertEqual(self.overlay(runtime / SOURCE.name, overlay).returncode, 0)
            (source / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.24)
project(STSync LANGUAGES CXX)
foreach(target stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
    add_library(${target} STATIC apps/desktop/src/runtime/native_bootstrap.cpp)
endforeach()
set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD TRUE)
function(check_targets)
    foreach(target stsync_desktop_support stsync_desktop_test_support stsync_native_receive_window_support)
        get_target_property(sources ${target} SOURCES)
        if(target STREQUAL "stsync_desktop_test_support")
            if(NOT sources MATCHES "native_bootstrap_profiled[.]cpp$")
                message(FATAL_ERROR "Missing profiling overlay")
            endif()
        elseif(NOT sources STREQUAL "apps/desktop/src/runtime/native_bootstrap.cpp")
            message(FATAL_ERROR "Production source modified")
        endif()
    endforeach()
endfunction()
cmake_language(DEFER CALL check_targets)
''', encoding="utf-8", newline="\n")
            def configure(suffix, enabled="ON", flat="OFF"):
                return run([args.cmake, "-S", str(source), "-B", str(root / ("bootstrap-profile-" + suffix)),
                            "-DCMAKE_CXX_COMPILER=" + args.compiler,
                            "-DCMAKE_PROJECT_STSync_INCLUDE=" + str(HERE / "inject_profile.cmake"),
                            "-DSTSYNC_BOOTSTRAP_PROFILE_OVERLAY_DIR=" + str(overlay),
                            "-DSTSYNC_ENABLE_BOOTSTRAP_PROFILE=" + enabled,
                            "-DSTSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE=" + flat])
            valid = configure("valid")
            self.assertEqual(valid.returncode, 0, valid.stdout + valid.stderr)
            flat = configure("flat", flat="ON")
            self.assertNotEqual(flat.returncode, 0)
            self.assertIn("Flat copy candidate requires its separate synthetic probe", flat.stderr)
            disabled = configure("disabled", "OFF")
            self.assertNotEqual(disabled.returncode, 0)
            self.assertIn("requires STSYNC_ENABLE_BOOTSTRAP_PROFILE", disabled.stderr)
            (runtime / POLICY.name).write_text("// corrupted policy", encoding="utf-8")
            changed_policy = configure("changed-policy")
            self.assertNotEqual(changed_policy.returncode, 0)
            self.assertIn("Profiling source hash mismatch", changed_policy.stderr)
            (runtime / POLICY.name).write_bytes(POLICY.read_bytes())
            (runtime / SORT_POLICY.name).write_text("// corrupted sort policy", encoding="utf-8")
            changed_sort_policy = configure("changed-sort-policy")
            self.assertNotEqual(changed_sort_policy.returncode, 0)
            self.assertIn("Profiling source hash mismatch", changed_sort_policy.stderr)
            (runtime / SORT_POLICY.name).write_bytes(SORT_POLICY.read_bytes())
            (overlay / "bootstrap_profile.hpp").write_text("// corrupted header", encoding="utf-8")
            corrupted = configure("corrupted")
            self.assertNotEqual(corrupted.returncode, 0)
            self.assertIn("Profiling source hash mismatch", corrupted.stderr)

    def test_candidate_mode_inputs_and_macro_are_guarded(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            runtime = source / "apps/desktop/src/runtime"
            runtime.mkdir(parents=True)
            for path in (SOURCE, POLICY, SORT_POLICY):
                (runtime / path.name).write_bytes(path.read_bytes())
            inputs = ('apps/desktop/tests/windows_stamp_reader.hpp', 'apps/desktop/tests/windows_stamp_reader.cpp',
                      'apps/desktop/tests/windows_source_inspection.hpp', 'apps/desktop/tests/windows_source_inspection.cpp',
                      'apps/desktop/tests/windows_stamp_candidate_gate.hpp', 'cmake/stsync_windows_stamp_candidate.cmake')
            repository = SOURCE.parents[4]
            for relative in inputs:
                target = source / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((repository / relative).read_bytes())
            overlay = root / "overlay"
            generated = self.overlay(runtime / SOURCE.name, overlay, candidate=True)
            self.assertEqual(generated.returncode, 0, generated.stderr)
            original_manifest = (overlay / 'manifest.json').read_text()
            manifest = json.loads(original_manifest)
            self.assertTrue(manifest['windows_stamp_candidate'])
            self.assertEqual([item['path'] for item in manifest['stamp_inputs']], list(inputs))
            (source / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.24)
project(STSync LANGUAGES CXX)
add_library(stsync_desktop_test_support STATIC apps/desktop/src/runtime/native_bootstrap.cpp)
set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD TRUE)
if(NOT OMIT_CANDIDATE_DEFINE)
  target_compile_definitions(stsync_desktop_test_support PRIVATE STSYNC_WINDOWS_STAMP_COPY_CANDIDATE=1)
endif()
''')
            def configure(label, mode='ON', omit='OFF'):
                return run([args.cmake, '-S', str(source), '-B', str(root / ('bootstrap-profile-' + label)),
                            '-DCMAKE_CXX_COMPILER=' + args.compiler,
                            '-DCMAKE_PROJECT_STSync_INCLUDE=' + str(HERE / 'inject_profile.cmake'),
                            '-DSTSYNC_BOOTSTRAP_PROFILE_OVERLAY_DIR=' + str(overlay),
                            '-DSTSYNC_ENABLE_BOOTSTRAP_PROFILE=ON',
                            '-DSTSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE=' + mode,
                            '-DOMIT_CANDIDATE_DEFINE=' + omit])
            result = configure('candidate')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for schema in (2, 3, 5, '4-invalid'):
                manifest['profile_schema'] = schema
                (overlay / 'manifest.json').write_text(json.dumps(manifest))
                result = configure('wrong-schema-' + str(schema))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('Unsupported bootstrap profiling manifest schema', result.stderr)
            (overlay / 'manifest.json').write_text(original_manifest)
            manifest = json.loads(original_manifest)
            for label, mode, omit, diagnostic in (
                    ('mode-mismatch', 'OFF', 'OFF', 'candidate mode mismatch'),
                    ('missing-definition', 'ON', 'ON', 'candidate definition is missing')):
                result = configure(label, mode, omit)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(diagnostic, result.stderr)
            for index, relative in enumerate(inputs):
                original = (source / relative).read_bytes()
                (source / relative).write_bytes(original + b'\n// drift\n')
                result = configure('changed-input-' + str(index))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('candidate input hash mismatch', result.stderr)
                (source / relative).write_bytes(original)
            manifest['stamp_inputs'][0]['path'] = '../other-file'
            (overlay / 'manifest.json').write_text(json.dumps(manifest))
            result = configure('wrong-path')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Unexpected profiling stamp candidate input path', result.stderr)
            (overlay / 'manifest.json').write_text(original_manifest)

    def test_header_rejects_production(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "header.cpp"
            source.write_text('#include "bootstrap_profile.hpp"\nint main() {}\n', encoding="utf-8", newline="\n")
            if Path(args.compiler).name.lower() in ("cl", "cl.exe"):
                base = [args.compiler, "/nologo", "/std:c++20", "/Zs", "/I" + str(HERE), str(source)]
                define = "/D"
            else:
                base = [args.compiler, "-std=c++20", "-fsyntax-only", "-I" + str(HERE), str(source)]
                define = "-D"
            missing = run(base)
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn("Profiling requires the isolated fixture build", missing.stdout + missing.stderr)
            mixed = run(base + [define + "STSYNC_BOOTSTRAP_TEST_BUILD=1", define + "STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1"])
            self.assertNotEqual(mixed.returncode, 0)
            self.assertIn("Production and profiling definitions must not be combined", mixed.stdout + mixed.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
