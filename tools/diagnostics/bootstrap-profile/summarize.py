#!/usr/bin/env python3
"""Summarize fixture timing without interpreting thread exit as test success."""
import argparse
import json
from pathlib import Path

PREFIX = "STSYNC_BOOTSTRAP_PROFILE "
SAFE_PATH_CONTEXTS = ("other", "scan_before", "scan_after", "verify")
SAFE_PATH_PARTS = ("validate", "split", "join", "is_symlink", "canonical", "clean")


def safe_path_details(event):
    """Validate nested diagnostics without adding them to disjoint totals."""
    details = event["safe_path_details"]
    operations = event.get("operations")
    if not isinstance(details, dict) or not isinstance(operations, dict) or set(details) != set(operations):
        raise ValueError("Safe-path diagnostics require matching operation regions")
    residuals = {}
    for region, contexts in details.items():
        if not isinstance(contexts, dict) or set(contexts) != set(SAFE_PATH_CONTEXTS):
            raise ValueError("Safe-path diagnostic contexts are incomplete")
        total_ns = total_calls = maximum_ns = 0
        residuals[region] = {}
        for context, parent in contexts.items():
            if not isinstance(parent, dict):
                raise ValueError("Invalid safe-path parent")
            parts = parent.get("parts")
            if not isinstance(parts, dict) or set(parts) != set(SAFE_PATH_PARTS):
                raise ValueError("Safe-path diagnostic parts are incomplete")
            for counter in (parent, *parts.values()):
                if not isinstance(counter, dict) or any(type(counter.get(key)) is not int or counter[key] < 0 for key in ("calls", "ns", "max_ns")):
                    raise ValueError("Invalid safe-path counter")
                if counter["max_ns"] > counter["ns"] or (not counter["calls"] and counter["ns"]):
                    raise ValueError("Invalid safe-path counter duration")
            child_ns = sum(part["ns"] for part in parts.values())
            if child_ns > parent["ns"] or (not parent["calls"] and any(part["calls"] for part in parts.values())):
                raise ValueError("Safe-path children overlap or exceed their parent")
            # Includes uninstrumented construction, assignments, destruction and
            # timer overhead. It is not an attribution to filesystem work.
            residuals[region][context] = parent["ns"] - child_ns
            total_ns += parent["ns"]
            total_calls += parent["calls"]
            maximum_ns = max(maximum_ns, parent["max_ns"])
        aggregate = operations[region].get("safe_path")
        if aggregate != {"calls": total_calls, "ns": total_ns, "max_ns": maximum_ns}:
            raise ValueError("Safe-path parent counters disagree with aggregate")
    return residuals


def read_text(path):
    data = path.read_bytes()
    return data.decode("utf-16" if data.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig")


def summarize(text):
    profiles = {}
    for line in text.splitlines():
        if PREFIX not in line:
            continue
        event = json.loads(line.split(PREFIX, 1)[1])
        identity = event["id"]
        profile = profiles.setdefault(identity, {"id": identity, "events": []})
        if profile.get("thread_finished"):
            raise ValueError("Timing events continued after the final record")
        previous = profile["events"][-1] if profile["events"] else None
        if previous and (event["wall_ns"] < previous["wall_ns"] or event["files"] < previous["files"]):
            raise ValueError("Timing progress went backwards")
        if not previous and event["event"] != "start":
            raise ValueError("Missing initial timing record")
        profile["events"].append({key: event[key] for key in ("event", "wall_ns", "files")})
        profile["thread_finished"] = event["event"] == "done"
        profile["last_event"] = event["event"]
        profile["files"] = event["files"]
        profile["wall_ms"] = event["wall_ns"] / 1e6
        if event["event"] == "done":
            buckets = event["buckets"]
            profile["buckets"] = buckets
            profile["checkpoints"] = event["checkpoints"]
            if "operations" in event:
                profile["operations"] = event["operations"]
                profile["operation_totals_ns"] = {
                    region: sum(counter["ns"] for counter in counters.values())
                    for region, counters in event["operations"].items()
                }
                profile["slowest_operations"] = {
                    region: [{"operation": name, **counter} for name, counter in
                             sorted(counters.items(), key=lambda item: item[1]["ns"], reverse=True)
                             if counter["calls"]]
                    for region, counters in event["operations"].items()
                }
            if "safe_path_details" in event:
                profile["safe_path_unattributed_ns"] = safe_path_details(event)
                profile["safe_path_details"] = event["safe_path_details"]
            profile["storage_wall_fraction"] = buckets["storage_query"]["ns"] / max(1, event["wall_ns"])
            profile["storage_calls"] = buckets["storage_query"]["calls"]
            profile["scan_storage_ns"] = sum(event["checkpoints"][stage]["query_ns"] for stage in
                ("payload", "file_metadata", "directory_metadata", "exclusion_metadata"))
            if "operations" in event:
                # The generator uses disjoint operations, with storage timed
                # separately. The remainder includes uninstrumented work and
                # measurement overhead, not just filesystem I/O.
                profile["scan_unattributed_ns"] = (buckets["scan"]["ns"] - profile["scan_storage_ns"]
                                                    - profile["operation_totals_ns"].get("scan", 0))
                if profile["scan_unattributed_ns"] < 0:
                    raise ValueError("Scan operation timings overlap or exceed the scan duration")
    if not profiles:
        raise ValueError("No bootstrap timing records found")
    return {"timing": "inclusive wall nanoseconds; nested buckets and safe_path_details must not be added to operation totals",
            "test_success": "not inferred; consult the test exit code and assertions",
            "profiles": list(profiles.values())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = json.dumps(summarize(read_text(args.log)), indent=2) + "\n"
    if args.output:
        args.output.write_text(result, encoding="utf-8")
    else:
        print(result, end="")


if __name__ == "__main__":
    main()
