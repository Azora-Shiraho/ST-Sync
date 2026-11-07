"""Build the disconnected stamp-reader policy without Qt using GCC/Clang.

Usage: python3 apps/desktop/tests/run_windows_stamp_checks.py --output build/stamp-policy
Optional: --sanitizers (ASan+UBSan; caller controls ASAN_OPTIONS).
The output directory must be new. On Linux this does NOT compile the Windows
adapter or run its native tests. Use the dedicated CMake target with MSVC for
those tests; native symlink/NTFS fixture failures are acceptance failures.
"""
import argparse
import json
import pathlib
import shlex
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--output", required=True)
    parser.add_argument("--sanitizers", action="store_true")
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[3]
    output = pathlib.Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=False)
    flags = [args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
             "-O1" if args.sanitizers else "-O2", "-g", "-Iapps/desktop/tests", "-Itests/unit"]
    if args.sanitizers:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    fixture_flags = flags + ["-DSTSYNC_BOOTSTRAP_TEST_BUILD=1"]

    def run(name, command, success=True, diagnostic=None):
        result = subprocess.run(command, cwd=root, capture_output=True, text=True,
                                encoding="utf-8", timeout=180)
        (output / (name + ".log")).write_text(
            shlex.join(command) + "\n" + result.stdout + result.stderr, encoding="utf-8")
        if (result.returncode == 0) != success or (diagnostic and diagnostic not in result.stderr):
            raise RuntimeError(f"{name} failed; see {output / (name + '.log')}")
        return result.stdout

    sources = ["apps/desktop/tests/windows_stamp_reader.cpp",
               "apps/desktop/tests/windows_source_inspection.cpp",
               "apps/desktop/tests/windows_stamp_reader_tests.cpp", "tests/unit/test_main.cpp"]
    executable = output / "windows-stamp-reader"
    run("build", fixture_flags + sources + ["-o", str(executable)])
    text = run("tests", [str(executable)])
    counts = [line for line in text.splitlines() if line.endswith(" case(s) executed")]
    if len(counts) != 1 or int(counts[0].split()[0]) <= 0:
        raise RuntimeError("No verified test cases executed")
    probe = output / "header.cpp"
    probe.write_text('#include "windows_stamp_reader.hpp"\nint main() {}\n', encoding="utf-8")
    run("header-fixture", fixture_flags + ["-fsyntax-only", str(probe)])
    for name, defines in (("no-test", []), ("production", ["-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1"])):
        run("header-" + name, flags + defines + ["-fsyntax-only", str(probe)], False,
            "Windows stamp reader requires the isolated test-support build")
    run("header-mixed", fixture_flags + ["-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1", "-fsyntax-only", str(probe)],
        False, "Production and fixture bootstrap definitions must not be combined")
    result = {"scope": "host-platform-only", "cases": int(counts[0].split()[0]),
              "header_checks": 4, "sanitizers": args.sanitizers,
              "platform": sys.platform, "copier_integration": False}
    (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
