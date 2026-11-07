"""Portable runner/source fixtures only. Never native Windows acceptance."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("flat_copy_runner", ROOT / "run_windows_flat_copy_probe.py")
runner = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(runner)


def fixture_summary():
    runs = []
    for ordinal, (name, backend, order, complete) in enumerate(runner.expected_schedule()):
        run = {"case": name, "backend": backend, "ordinal": ordinal, "creation_order": order,
               "limit_ms": 60000 if name == "flat_5002" else 15000, "expected_complete": complete,
               "stamp_mode": "qfile", "status": "complete" if complete else "rejected", "started": True,
               "worker_done": True, "injection_reached": True, "copy_done_ms": 100,
               "scan_end_sort_begin_ms": 20, "sort_end_verify_begin_ms": 40, "before_completion_claim_ms": 80,
               "api_validation_ms": 30, "release_ms": 2, "fixture_cleanup_ms": 5,
               "copy_plus_release_cleanup_ms": 107, "total_with_fixture_validation_cleanup_ms": 200,
               "cleanup_removed": True, "checks": 20, "failures": [], "fingerprint": "a" * 64 if complete else "",
               "passed": True}
        if complete:
            run.update(files=5002 if name == "flat_5002" else 5, bytes=5001 if name == "flat_5002" else 20,
                       index_digest="sha256:" + "b" * 64)
        runs.append(run)
    return {"event": "summary", "schema": 1, "probe": "windows_flat_actual_copy", "passed": True,
            "runs": runs, "expected_runs": runner.EXPECTED_RUNS, "qt_version": "6.11.2", "scope": runner.SCOPE,
            "timing": runner.TIMING, "stamp_mode": "qfile", "normalized_fields": runner.NORMALIZED}


def encode(summary):
    events = [{"event": "run", "run": run} for run in summary["runs"]] + [summary]
    return ("\n".join(json.dumps(value) for value in events) + "\n").encode()


class RunnerFixtures(unittest.TestCase):
    def setUp(self):
        self.summary = fixture_summary()

    def rejected(self, code=0):
        with self.assertRaises(runner.InvalidReport):
            runner.parse_report(encode(self.summary), code)

    def test_all_expected_cases_accept_valid_report(self):
        self.assertEqual(len(self.summary["runs"]), 82)
        self.assertTrue(runner.parse_report(encode(self.summary), 0)["passed"])

    def test_large_order_and_original_limits(self):
        runs = self.summary["runs"][-4:]
        self.assertEqual([run["backend"] for run in runs], ["qfile", "flat", "flat", "qfile"])
        self.assertEqual([run["creation_order"] for run in runs], ["forward", "forward", "reverse", "reverse"])
        self.assertTrue(all(run["limit_ms"] == 60000 for run in runs))
        self.assertTrue(all(run["limit_ms"] == 15000 for run in self.summary["runs"][:-4]))

    def test_timeout_after_cleanup_remains_failed(self):
        run = self.summary["runs"][-1]
        run.update(passed=False, status="timeout", copy_done_ms=60001, copy_plus_release_cleanup_ms=60008,
                   failures=["original_deadline"])
        self.summary["passed"] = False
        result = runner.parse_report(encode(self.summary), 1)
        self.assertFalse(result["passed"])
        self.assertTrue(result["runs"][-1]["cleanup_removed"])
        self.assertEqual(result["runs"][-1]["status"], "timeout")

    def test_timeout_cannot_be_claimed_complete(self):
        self.summary["runs"][-1]["copy_done_ms"] = 60000
        self.rejected()

    def test_safety_deadline_is_not_extended(self):
        self.summary["runs"][2]["limit_ms"] = 60000
        self.rejected()

    def test_failed_run_cannot_be_claimed_pass(self):
        self.summary["runs"][0].update(passed=False, status="failed", failures=["page_exact_fixture_oracle"])
        self.rejected()

    def test_process_failure_cannot_be_claimed_pass(self):
        self.rejected(1)

    def test_matching_backends_must_still_have_exact_large_fixture_size(self):
        for run in self.summary["runs"][-4:]:
            run["files"] = 5001
        self.rejected()

    def test_differential_mismatch_cannot_pass(self):
        self.summary["runs"][1]["fingerprint"] = "c" * 64
        self.rejected()

    def test_differential_mismatch_is_preserved_as_failure(self):
        self.summary["runs"][1]["fingerprint"] = "c" * 64
        self.summary["passed"] = False
        self.assertFalse(runner.parse_report(encode(self.summary), 1)["passed"])

    def test_no_raw_paths_or_unrecognized_fields_are_persisted(self):
        for container, field, value in (
            (self.summary, "source_root", "C:/Users/private"),
            (self.summary["runs"][0], "error", "C:/Users/private"),
        ):
            container[field] = value
            self.rejected()
            del container[field]
        self.summary["runs"][0]["failures"] = ["C:/Users/private"]
        self.rejected()

    def test_report_string_fields_are_closed(self):
        for key in ("scope", "timing", "qt_version"):
            saved = self.summary[key]
            self.summary[key] = "C:/Users/private"
            self.rejected()
            self.summary[key] = saved

    def test_incomplete_or_duplicate_event_stream_is_rejected(self):
        output = encode(self.summary)
        for malformed in (b"", b"\n".join(output.splitlines()[:-1]), output + output.splitlines()[-1] + b"\n"):
            with self.assertRaises(runner.InvalidReport):
                runner.parse_report(malformed, 0)

    def test_duplicate_json_key_and_nan_rejected(self):
        for malformed in (encode(self.summary).replace(b'"ordinal": 0', b'"ordinal": 0, "ordinal": 0', 1),
                          encode(self.summary).replace(b'"copy_done_ms": 100', b'"copy_done_ms": NaN', 1)):
            with self.assertRaises(runner.InvalidReport):
                runner.parse_report(malformed, 0)

    def test_event_and_summary_must_agree(self):
        output = encode(self.summary).replace(b'"copy_done_ms": 100', b'"copy_done_ms": 101', 1)
        with self.assertRaises(runner.InvalidReport):
            runner.parse_report(output, 0)

    def test_cleanup_and_stage_boundaries_required(self):
        for field, value in (("cleanup_removed", False), ("worker_done", False),
                             ("sort_end_verify_begin_ms", 90), ("copy_plus_release_cleanup_ms", 105)):
            old = self.summary["runs"][0][field]
            self.summary["runs"][0][field] = value
            self.rejected()
            self.summary["runs"][0][field] = old

    def test_negative_measured_durations_rejected_even_when_combined_matches(self):
        for key in ("api_validation_ms", "release_ms", "fixture_cleanup_ms", "total_with_fixture_validation_cleanup_ms"):
            old = self.summary["runs"][0][key]
            self.summary["runs"][0][key] = -1
            run = self.summary["runs"][0]
            run["copy_plus_release_cleanup_ms"] = run["copy_done_ms"] + run["release_ms"] + run["fixture_cleanup_ms"]
            self.rejected()
            run[key] = old
            run["copy_plus_release_cleanup_ms"] = 107

    def test_input_hashes_are_named_and_do_not_claim_build_provenance(self):
        with tempfile.TemporaryDirectory() as directory:
            executable = Path(directory) / "private-name.exe"
            executable.write_bytes(b"fixture executable")
            result = runner.input_hashes(executable)
            self.assertEqual(result["executable_sha256"], runner.hash_file(executable))
            self.assertEqual(set(result["source_sha256"]), set(runner.SOURCE_INPUTS))
            self.assertNotIn(directory, json.dumps(result))
            self.assertIn("build transcript", result["association"])
            self.assertTrue(all(runner.DIGEST.fullmatch(value) for value in result["source_sha256"].values()))

    def test_wrong_mode_or_backend_schedule_rejected(self):
        for field, value in (("stamp_mode", "native"), ("backend", "flat"), ("creation_order", "reverse")):
            old = self.summary["runs"][0][field]
            self.summary["runs"][0][field] = value
            self.rejected()
            self.summary["runs"][0][field] = old

    def test_same_bytes_identity_replacement_has_distinct_expected_results(self):
        cases = [run for run in self.summary["runs"] if run["case"] == "identity_replace"]
        self.assertEqual(len(cases), 2)
        for run in cases:
            self.assertEqual(run["expected_complete"], run["backend"] == "qfile")
            self.assertEqual(run["status"], "complete" if run["backend"] == "qfile" else "rejected")
        source = (ROOT / "windows_flat_copy_probe.cpp").read_text()
        self.assertIn('action == "identity_replace") && !QFile::remove(server)', source)
        self.assertIn('if (action != "identity_replace")', source)

    def test_candidate_ordinal_cases_and_baseline_directory_cases(self):
        schedule = runner.expected_schedule()
        for action in ("ordinal_duplicate", "ordinal_range", "ordinal_missing", "ordinal_invalid"):
            self.assertIn((action, "flat", "forward", False), schedule)
        for action in ("storage", "cancel"):
            self.assertIn((action + "_directory_metadata", "qfile", "forward", False), schedule)
            self.assertFalse(any(name == action + "_directory_metadata" and backend == "flat" for name, backend, _, _ in schedule))

    def test_persist_has_only_structured_data_and_atomic_replacement(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "summary.json"
            runner.persist(output, {"passed": False, "state": "watchdog_pending_cleanup", "process_killed": False})
            self.assertEqual(json.loads(output.read_text())["state"], "watchdog_pending_cleanup")
            runner.persist(output, {"passed": True, "state": "finished"})
            self.assertTrue(json.loads(output.read_text())["passed"])
            self.assertFalse(output.with_name(output.name + ".pending").exists())

    def test_cpp_probe_boundary_and_required_callbacks(self):
        source = (ROOT / "windows_flat_copy_probe.cpp").read_text()
        self.assertIn("argc != 1", source)
        self.assertNotIn("bool emit(", source)
        self.assertNotIn("fixed_mtime_ms, Qt::UTC", source)
        self.assertIn("#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)", source)
        self.assertIn("build_windows_flat_validation_copy", source)
        self.assertIn("build_validation_copy", source)
        self.assertIn("constexpr qint64 safety_limit_ms = 15000;", source)
        self.assertIn("constexpr qint64 large_limit_ms = 60000;", source)
        for marker in ("before_source_verification", "completion_boundaries", "storage_checkpoint",
                       "page_exact_fixture_oracle", "manifest_exact_fixture_oracle", "payload_exact_fixture_bytes",
                       "summary_exact_fixture_oracle", "exclusions_exact_fixture_bytes", "flat_never_enters_directory_writer",
                       "source.reset()", "cleanup_fixture(fixture)"):
            self.assertIn(marker, source)
        self.assertLess(source.index("source.reset()"), source.index("cleanup_fixture(fixture)"))


if __name__ == "__main__":
    unittest.main()
