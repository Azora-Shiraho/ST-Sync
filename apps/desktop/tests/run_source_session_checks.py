"""Build the Qt-free source prerequisites with GCC/Clang, in a fresh output dir.

Usage: python3 apps/desktop/tests/run_source_session_checks.py --output build/source-checks
Optional: --sanitizers (ASan+UBSan; the caller controls ASAN_OPTIONS explicitly).
Use --headers-only for just the independently diagnosed inclusion boundaries.
This script accepts no source-data directory and never opens user tavern files.
"""
import argparse
import json
import pathlib
import shlex
import subprocess


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--output", required=True)
    parser.add_argument("--sanitizers", action="store_true")
    parser.add_argument("--headers-only", action="store_true")
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[3]
    output = pathlib.Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=False)
    flags = [args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-pthread",
             "-O1" if args.sanitizers else "-O2", "-g", "-DSTSYNC_BOOTSTRAP_TEST_BUILD=1",
             "-Icore/include", "-Iprotocol/include", "-Itests/unit", "-Iapps/desktop/tests"]
    if args.sanitizers:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

    def run(name, command, expected_success=True, expected_text=None):
        result = subprocess.run(command, cwd=root, capture_output=True, text=True, encoding="utf-8", timeout=180)
        (output / (name + ".log")).write_text(
            shlex.join(command) + "\n" + result.stdout + result.stderr, encoding="utf-8")
        if (result.returncode == 0) != expected_success or (expected_text and expected_text not in result.stderr):
            raise RuntimeError(f"{name} failed; see {output / (name + '.log')}")
        return result.stdout

    common = sorted(str(p.relative_to(root)) for folder in ("core/src", "protocol/src") for p in (root / folder).glob("*.cpp"))
    sets = {
        "private-content": ["apps/desktop/tests/bootstrap_private_content.cpp", "apps/desktop/tests/bootstrap_private_content_tests.cpp",
                            "apps/desktop/tests/bootstrap_source_session.cpp", "apps/desktop/tests/bootstrap_source_reader.cpp"],
        "source-session": ["apps/desktop/tests/bootstrap_source_session.cpp", "apps/desktop/tests/bootstrap_source_session_tests.cpp",
                           "apps/desktop/tests/bootstrap_source_reader.cpp"],
        "source-reader": ["apps/desktop/tests/bootstrap_source_reader.cpp", "apps/desktop/tests/bootstrap_source_reader_tests.cpp",
                          "apps/desktop/tests/windows_source_inspection.cpp", "apps/desktop/tests/windows_source_inspection_tests.cpp"],
        "core": ["tests/unit/core_tests.cpp"],
        "protocol": ["tests/unit/protocol_tests.cpp", "tests/unit/bootstrap_tests.cpp"],
    }
    result = {"scope": "headers-only" if args.headers_only else "full"}
    for name, sources in ({} if args.headers_only else sets).items():
        executable = output / name
        fixture = '-DSTSYNC_FIXTURE_DIR="' + str(root / "tests/fixtures") + '"'
        run(name + "-build", flags + [fixture] + sources + ["tests/unit/test_main.cpp"] + common + ["-o", str(executable)])
        text = run(name, [str(executable)])
        lines = [line for line in text.splitlines() if line.endswith(" case(s) executed")]
        if len(lines) != 1 or int(lines[0].split()[0]) <= 0:
            raise RuntimeError(f"{name} executed no verified test cases")
        result[name] = int(lines[0].split()[0])
    syntax = [flag for flag in flags if flag != "-DSTSYNC_BOOTSTRAP_TEST_BUILD=1"]
    for header_name in ("bootstrap_source_session.hpp", "bootstrap_private_content.hpp"):
        prefix = header_name.removesuffix(".hpp")
        diagnostic = "Bootstrap private content" if "private_content" in header_name else "Bootstrap source session"
        probe = output / (prefix + ".cpp")
        probe.write_text('#include "' + header_name + '"\nint main() { return 0; }\n', encoding="utf-8")
        run(prefix + "-positive", flags + ["-fsyntax-only", str(probe)])
        run(prefix + "-no-test-rejected", syntax + ["-fsyntax-only", str(probe)], False, diagnostic + " requires the isolated test-support build")
        run(prefix + "-production-rejected", syntax + ["-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1", "-fsyntax-only", str(probe)], False,
            diagnostic + " requires the isolated test-support build")
        run(prefix + "-mixed-rejected", flags + ["-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1", "-fsyntax-only", str(probe)], False,
            diagnostic + " production and fixture definitions must not be combined")
    result["header-boundary"] = 8
    result["qt_or_native_windows"] = "not run"
    result["production_publication"] = "unchanged, disabled"
    (output / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    main()
