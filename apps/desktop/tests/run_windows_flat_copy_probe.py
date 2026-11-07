"""Run the already-built, Windows-only self-generated actual-copy probe.

Usage: python run_windows_flat_copy_probe.py --exe <probe.exe> --output <new.json>
This script never builds, uploads, accepts a source tree, or supplies probe args.
The 1800-second watchdog records failure but does NOT kill a worker or interrupt
owned cleanup. It then waits for exit; blocked kernel I/O is not a proven bound.
Only validated, path-free structured results are persisted. Raw stdout/stderr,
executable paths and temporary paths are never copied into the summary.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import time

EXPECTED_RUNS = 82
WATCHDOG_SECONDS = 1800
MAX_OUTPUT_BYTES = 2 * 1024 * 1024
DIGEST = re.compile(r"[0-9a-f]{64}\Z")
NAME = re.compile(r"[a-z_0-9]+\Z")
RUN_KEYS = {
    "case", "backend", "ordinal", "creation_order", "limit_ms", "expected_complete", "stamp_mode", "status",
    "started", "worker_done", "injection_reached", "copy_done_ms", "scan_end_sort_begin_ms",
    "sort_end_verify_begin_ms", "before_completion_claim_ms", "api_validation_ms", "release_ms", "fixture_cleanup_ms",
    "copy_plus_release_cleanup_ms", "total_with_fixture_validation_cleanup_ms", "cleanup_removed", "checks",
    "failures", "fingerprint", "passed", "files", "bytes", "index_digest",
}
TIMINGS = {
    "copy_done_ms", "scan_end_sort_begin_ms", "sort_end_verify_begin_ms", "before_completion_claim_ms",
    "api_validation_ms", "release_ms", "fixture_cleanup_ms", "copy_plus_release_cleanup_ms",
    "total_with_fixture_validation_cleanup_ms",
}
SUMMARY_KEYS = {"event", "schema", "probe", "passed", "runs", "expected_runs", "qt_version", "scope", "timing", "stamp_mode", "normalized_fields"}
SOURCE_INPUTS = (
    "CMakeLists.txt", "apps/desktop/CMakeLists.txt", "cmake/stsync_windows_flat_candidate.cmake",
    "apps/desktop/src/runtime/native_bootstrap.cpp", "apps/desktop/src/runtime/native_bootstrap.hpp",
    "apps/desktop/src/runtime/bootstrap_storage_probe.hpp", "apps/desktop/src/runtime/bootstrap_sort_record.hpp",
    "apps/desktop/src/runtime/bootstrap_relative_path.hpp", "apps/desktop/src/runtime/bootstrap_cleanup_path.hpp",
    "apps/desktop/tests/bootstrap_test_access.hpp", "apps/desktop/tests/windows_flat_candidate_gate.hpp",
    "apps/desktop/tests/windows_flat_source.cpp", "apps/desktop/tests/windows_flat_source.hpp",
    "apps/desktop/tests/windows_flat_source_native.cpp", "apps/desktop/tests/windows_source_inspection.cpp",
    "apps/desktop/tests/windows_source_inspection.hpp", "apps/desktop/tests/windows_flat_copy_probe.cpp",
    "apps/desktop/tests/run_windows_flat_copy_probe.py", "apps/desktop/tests/windows_flat_copy_probe_tools_tests.py",
)
NORMALIZED = ["root_id", "mapping_id", "scope_digest", "snapshot_id", "source_free_bytes_after_snapshot"]
SCOPE = "generated flat fixtures only; no native safety gate or production acceptance"
TIMING = "warm-cache AB forward / BA reverse; original completion deadlines; cleanup separately included"


class InvalidReport(ValueError):
    pass


def require(condition):
    if not condition:
        raise InvalidReport("invalid_structured_report")


def number(value, minimum=0):
    return type(value) in (int, float) and math.isfinite(value) and minimum <= value <= 10 ** 12


def validate_run(run, ordinal):
    require(isinstance(run, dict) and set(run) <= RUN_KEYS)
    require(RUN_KEYS - {"started", "files", "bytes", "index_digest"} <= set(run))
    require(type(run["ordinal"]) is int and run["ordinal"] == ordinal)
    require(isinstance(run["case"], str) and NAME.fullmatch(run["case"]) and len(run["case"]) <= 80)
    require(run["backend"] in ("qfile", "flat") and run["stamp_mode"] == "qfile")
    require(run["creation_order"] in ("forward", "reverse"))
    require(run["limit_ms"] == (60000 if run["case"] == "flat_5002" else 15000))
    require(run["status"] in ("complete", "rejected", "timeout", "failed"))
    for key in ("expected_complete", "worker_done", "injection_reached", "cleanup_removed", "passed"):
        require(type(run[key]) is bool)
    if "started" in run:
        require(type(run["started"]) is bool)
    for key in TIMINGS:
        minimum = -1 if key in ("copy_done_ms", "scan_end_sort_begin_ms", "sort_end_verify_begin_ms",
                               "before_completion_claim_ms", "copy_plus_release_cleanup_ms") else 0
        require(number(run[key], minimum))
    if run["worker_done"]:
        require(run["copy_done_ms"] >= 0 and run["copy_plus_release_cleanup_ms"] >= 0)
        require(run["copy_plus_release_cleanup_ms"] == run["copy_done_ms"] + run["release_ms"] + run["fixture_cleanup_ms"])
    else:
        require(run["copy_done_ms"] == -1 and run["copy_plus_release_cleanup_ms"] == -1)
    require(type(run["checks"]) is int and 0 <= run["checks"] <= 1000000)
    require(isinstance(run["failures"], list) and len(run["failures"]) <= 17)
    require(all(isinstance(value, str) and NAME.fullmatch(value) and len(value) < 80 for value in run["failures"]))
    require(isinstance(run["fingerprint"], str) and (not run["fingerprint"] or DIGEST.fullmatch(run["fingerprint"])))
    if "index_digest" in run:
        require(isinstance(run["index_digest"], str) and run["index_digest"].startswith("sha256:") and DIGEST.fullmatch(run["index_digest"][7:]))
    if "files" in run:
        require(type(run["files"]) is int and 0 < run["files"] <= 5002)
    if "bytes" in run:
        require(number(run["bytes"]))
    if run["passed"]:
        require(run.get("started") and run["worker_done"] and run["cleanup_removed"] and not run["failures"])
        require(0 <= run["copy_done_ms"] < run["limit_ms"])
        require(run["status"] == ("complete" if run["expected_complete"] else "rejected"))
        require(run["copy_plus_release_cleanup_ms"] == run["copy_done_ms"] + run["release_ms"] + run["fixture_cleanup_ms"])
        if run["expected_complete"]:
            require(bool(DIGEST.fullmatch(run["fingerprint"])) and "index_digest" in run and "files" in run and "bytes" in run)
            require(0 <= run["scan_end_sort_begin_ms"] <= run["sort_end_verify_begin_ms"] <= run["before_completion_claim_ms"] <= run["copy_done_ms"])
    if run["status"] == "timeout":
        require(not run["passed"] and "original_deadline" in run["failures"])
    return run


def expected_schedule():
    actions = ["", "category", "total_budget", "file_budget", "nested", "add", "remove", "replace", "identity_replace", "same_size_hash",
               "change", "new_directory", "excluded_mutation", "cancel_verify", "cancel_before_claim", "cancel_after_claim"]
    cases = [(action or "small", action) for action in actions]
    for phase in ("initial_metadata", "payload", "file_metadata", "exclusion_metadata", "sort_run", "sort_merge",
                  "sort_merge_progress", "index_output", "summary", "completion"):
        cases.extend((action + "_" + phase, action) for action in ("storage", "cancel"))
    schedule = []
    for i, (name, action) in enumerate(cases):
        backends = ("flat", "qfile") if i % 2 else ("qfile", "flat")
        for backend in backends:
            complete = action in ("", "excluded_mutation", "cancel_after_claim") or (action in ("nested", "identity_replace") and backend == "qfile")
            schedule.append((name, backend, "reverse" if i % 2 else "forward", complete))
    schedule.extend((action + "_directory_metadata", "qfile", "forward", False) for action in ("storage", "cancel"))
    schedule.extend((action, "flat", "forward", False) for action in
                    ("ordinal_duplicate", "ordinal_range", "ordinal_missing", "ordinal_invalid"))
    schedule.extend(("flat_5002", backend, "forward" if i < 2 else "reverse", True)
                    for i, backend in enumerate(("qfile", "flat", "flat", "qfile")))
    return schedule


def parse_report(stdout, exit_code):
    require(isinstance(stdout, bytes) and len(stdout) <= MAX_OUTPUT_BYTES)
    # Refuse duplicate keys and NaN instead of silently accepting altered data.
    def pairs(values):
        result = {}
        for key, value in values:
            require(key not in result)
            result[key] = value
        return result
    try:
        events = [json.loads(line, object_pairs_hook=pairs, parse_constant=lambda _: require(False))
                  for line in stdout.decode("utf-8").splitlines() if line.strip()]
    except (ValueError, UnicodeError, TypeError) as error:
        raise InvalidReport("invalid_structured_report") from error
    require(len(events) == EXPECTED_RUNS + 1)
    summary = events[-1]
    require(isinstance(summary, dict) and set(summary) == SUMMARY_KEYS)
    require(summary["event"] == "summary" and summary["schema"] == 1 and summary["probe"] == "windows_flat_actual_copy")
    require(type(summary["passed"]) is bool and summary["expected_runs"] == EXPECTED_RUNS)
    require(summary["stamp_mode"] == "qfile" and summary["normalized_fields"] == NORMALIZED)
    require(summary["scope"] == SCOPE and summary["timing"] == TIMING)
    require(isinstance(summary["qt_version"], str) and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", summary["qt_version"]))
    require(isinstance(summary["runs"], list) and len(summary["runs"]) == EXPECTED_RUNS)
    for i, (event, run, expected) in enumerate(zip(events[:-1], summary["runs"], expected_schedule())):
        require(isinstance(event, dict) and set(event) == {"event", "run"} and event["event"] == "run" and event["run"] == run)
        validate_run(run, i)
        require(tuple(run[key] for key in ("case", "backend", "creation_order", "expected_complete")) == expected)
    fingerprints = {}
    for run in summary["runs"]:
        if run["passed"] and run["expected_complete"]:
            previous = fingerprints.setdefault(run["case"], run["fingerprint"])
            require(previous == run["fingerprint"] or not summary["passed"])
        if run["case"] == "flat_5002" and run["passed"]:
            require(run["files"] == 5002 and run["bytes"] == 5001)
    if summary["passed"]:
        require(exit_code == 0 and all(run["passed"] for run in summary["runs"]))
    else:
        require(exit_code != 0)
    return summary


def hash_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def input_hashes(executable):
    # These identify inspected local inputs, not proof that this executable was
    # built from them. A separate strict build transcript must make that link.
    root = Path(__file__).resolve().parents[3]
    return {"executable_sha256": hash_file(executable),
            "source_sha256": {name: hash_file(root / name) for name in SOURCE_INPUTS},
            "association": "local inputs only; executable to source association needs the build transcript"}


def persist(path, data):
    # Output is caller-selected, exclusively created before starting the child.
    temporary = path.with_name(path.name + ".pending")
    with temporary.open("x", encoding="utf-8") as file:
        json.dump(data, file, ensure_ascii=True, allow_nan=False, indent=2)
        file.write("\n")
        file.flush()
        os.fsync(file.fileno())
    os.replace(temporary, path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("This runner requires Windows; parser fixture tests are portable.")
    if not args.exe.is_file():
        parser.error("The already-built executable is missing.")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", encoding="utf-8") as file:
        json.dump({"schema": 1, "passed": False, "state": "running"}, file)
    started = time.monotonic()
    watchdog = False
    inputs = {}
    try:
        inputs = input_hashes(args.exe)
        process = subprocess.Popen([str(args.exe.resolve())], stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, shell=False)
        try:
            stdout, _ = process.communicate(timeout=WATCHDOG_SECONDS)
        except subprocess.TimeoutExpired:
            watchdog = True
            persist(args.output, {"schema": 1, "passed": False, "state": "watchdog_pending_cleanup",
                                  "process_killed": False, "watchdog_seconds": WATCHDOG_SECONDS, "inputs": inputs})
            stdout, _ = process.communicate()
        summary = parse_report(stdout, process.returncode)
        require(hash_file(args.exe) == inputs["executable_sha256"])
        result = {"schema": 1, "passed": summary["passed"] and not watchdog, "state": "finished",
                  "watchdog_exceeded": watchdog, "process_killed": False, "exit_code": process.returncode,
                  "wall_ms": round((time.monotonic() - started) * 1000), "summary": summary}
    except (OSError, InvalidReport):
        result = {"schema": 1, "passed": False, "state": "runner_or_report_failure", "watchdog_exceeded": watchdog,
                  "cleanup_verified": False, "process_killed": False}
    result["inputs"] = inputs
    persist(args.output, result)
    print("PASS" if result["passed"] else "FAIL: inspect the structured summary; no native acceptance is implied.")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
