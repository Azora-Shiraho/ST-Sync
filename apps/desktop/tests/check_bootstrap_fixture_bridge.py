#!/usr/bin/env python3
"""Exercise the synthetic-only bridge, not real-source or transport authority."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile


def digest(data):
    return "sha256:" + hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--fixture", type=Path, required=True)
    args = parser.parse_args()
    executable = args.fixture.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="stsync-bootstrap-bridge-") as temporary:
        root = Path(temporary).resolve()
        request = {"bootstrap": {
            "version": 1, "op": "prepare", "job_id": "fixture-job",
            "mapping_id": "fixture-mapping", "root_id": "fixture-root", "snapshot_id": "",
            "source_relative": "nested-tavern", "categories": ["source", "user_data", "plugins", "other"],
            "max_bytes": "10485760", "max_file_bytes": "10485760"}}
        request_file = root / "prepare.json"
        request_file.write_text(json.dumps(request), encoding="utf-8")
        original_request = request_file.read_bytes()

        def run(output, extra=(), success=True):
            result = subprocess.run([str(executable), "--request", str(request_file), "--output", str(output), *extra],
                                    capture_output=True, text=True, timeout=150, check=False)
            if (result.returncode == 0) != success:
                raise AssertionError(f"Unexpected fixture result: {result.returncode}\n{result.stdout}\n{result.stderr}")
            return result

        for fault in ("drop-final", "bad-chunk", "duplicate-final", "empty-directory", "bad-digest", "excluded-path"):
            failed = root / ("fault-" + fault)
            result = run(failed, ("--files", "32", "--resource-fault", fault), success=False)
            assert "完整树资源交接" in result.stderr, (fault, result.stderr)
            assert not list(failed.glob("private-index/*/complete.json")), fault
        output = root / "generated"
        run(output, ("--files", "32"))
        fixture = json.loads((output / "fixture.json").read_text(encoding="utf-8"))
        assert fixture["test_only"] is True and fixture["publishable"] is False
        assert fixture["input_kind"] == "captured_tree_resource_stream" and fixture["atomic_snapshot"] is False
        assert fixture["source_kind"] == "synthetic_owned_fixture" and fixture["source_unchanged"] is True
        assert fixture["summary"]["live_transaction_consistency_proven"] is False
        assert fixture["summary"]["publishable"] is False
        ready = fixture["ready"]["bootstrap"]
        assert ready["job_id"] == "fixture-job" and ready["total_files"] == "43"
        assert fixture["page_count"] == "2"
        entries = []
        for sequence in range(int(fixture["page_count"])):
            page = json.loads((output / "pages" / f"{sequence}.json").read_text(encoding="utf-8"))["bootstrap"]
            assert page["sequence"] == str(sequence) and page["snapshot_id"] == ready["snapshot_id"]
            assert page["more"] == (sequence + 1 < int(fixture["page_count"]))
            entries.extend(page["entries"])
        assert {item["category"] for item in entries} == {"source", "user_data", "plugins", "other"}
        assert any(int(item["size_bytes"]) == 0 for item in entries)
        assert any(int(item["size_bytes"]) > 65536 for item in entries)
        assert not any(item["path"].startswith((".git/", "node_modules/")) for item in entries)
        total = 0
        canonical = b""
        for ordinal, item in enumerate(entries):
            assert item["entry_id"] == str(ordinal)
            data = (output / "payloads" / f"{ordinal}.bin").read_bytes()
            assert len(data) == int(item["size_bytes"]) and digest(data) == item["digest"]
            assert (output / "source" / "nested-tavern" / item["path"]).read_bytes() == data
            assert not (output / "input-tree").exists()  # Direct resource-to-index, no projection/rescan.
            canonical += (json.dumps(item, ensure_ascii=False, sort_keys=True, separators=(",", ":")) + "\n").encode()
            total += len(data)
        assert ready["total_bytes"] == str(total) and ready["index_digest"] == digest(canonical)
        complete = fixture["complete"]["bootstrap"]
        assert complete == dict(ready, op="complete")
        guard = json.loads((output / "source-guard.json").read_text(encoding="utf-8"))
        assert len(guard) == len(entries)
        for item in guard:
            data = (output / "source" / item["path"]).read_bytes()
            assert digest(data) == item["digest"] and len(data) == int(item["size_bytes"])
        assert original_request == request_file.read_bytes()

        # Refusing reuse must leave every existing output byte untouched.
        preserved = {p.relative_to(output): p.read_bytes() for p in output.rglob("*") if p.is_file()}
        run(output, success=False)
        assert preserved == {p.relative_to(output): p.read_bytes() for p in output.rglob("*") if p.is_file()}
        run(root / "forbidden-source", ("--source", str(output / "source")), success=False)
        assert not (root / "forbidden-source").exists()
        run(root / "bad-count", ("--files", "6001"), success=False)
        assert not (root / "bad-count").exists()
        # v2 retains directory entries and dependencies without treating them as files.
        request["bootstrap"].update(version=2, tree_policy="preserve-dependencies-v1")
        request_file.write_text(json.dumps(request), encoding="utf-8")
        v2 = root / "generated-v2"
        run(v2, ("--files", "32"))
        f2 = json.loads((v2 / "fixture.json").read_text())
        r2 = f2["ready"]["bootstrap"]
        entries2 = []
        for sequence in range(int(f2["page_count"])):
            entries2 += json.loads((v2 / "pages" / f"{sequence}.json").read_text())["bootstrap"]["entries"]
        files2 = [e for e in entries2 if e["kind"] == "file"]
        dirs2 = [e for e in entries2 if e["kind"] == "directory"]
        assert int(r2["total_entries"]) == len(entries2)
        assert int(r2["total_files"]) == len(files2) == 45
        assert int(r2["total_directories"]) == len(dirs2)
        assert any(e["path"] == "empty-dir/nested-empty" for e in dirs2)
        assert {".git/config", "node_modules/synthetic/index.js"} <= {e["path"] for e in files2}
        assert [int(e["entry_id"]) for e in entries2] == list(range(len(entries2)))
        index = b"".join(json.dumps(e, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode() + b"\n" for e in entries2)
        assert digest(index) == r2["index_digest"]
        for e in files2:
            data = (v2 / "payloads" / (e["entry_id"] + ".bin")).read_bytes()
            assert digest(data) == e["digest"]
        for e in dirs2:
            assert not (v2 / "payloads" / (e["entry_id"] + ".bin")).exists()
        for fault in ("drop-final", "bad-chunk", "duplicate-final", "bad-digest", "reserved-path", "case-collision", "file-directory-collision"):
            failed = root / ("v2-fault-" + fault)
            result = run(failed, ("--files", "32", "--resource-fault", fault), success=False)
            assert "完整树资源交接" in result.stderr, (fault, result.stderr)
            assert not list(failed.glob("private-index/*/complete.json"))
        request["bootstrap"].update(version=1)
        request["bootstrap"].pop("tree_policy")
        request["bootstrap"]["source_relative"] = "../escape"
        request_file.write_text(json.dumps(request), encoding="utf-8")
        run(root / "unsafe", success=False)
        assert not (root / "unsafe").exists()
        request["bootstrap"]["source_relative"] = ""
        request["bootstrap"]["categories"] = ["source"]
        request_file.write_text(json.dumps(request), encoding="utf-8")
        run(root / "partial", success=False)
        assert not (root / "partial").exists()
        print("Synthetic bridge: actual pages/blobs, source preservation and refusal checks passed")


if __name__ == "__main__":
    main()
