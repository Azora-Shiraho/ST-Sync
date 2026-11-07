"""Build production-source VSS policy without Qt, Windows or OS side effects.

Usage: python3 apps/desktop/tests/run_vss_completion_checks.py --output build/vss-policy
Optional: --sanitizers (ASan+UBSan; caller controls ASAN_OPTIONS).
The output directory must be new. This does NOT test COM, VSS or the Windows SDK.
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
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[3]
    output = pathlib.Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=False)
    flags = [args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
             "-O1" if args.sanitizers else "-O2", "-g",
             "-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1", "-Iapps/desktop/src", "-Itests/unit"]
    if args.sanitizers:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

    def run(name, command):
        result = subprocess.run(command, cwd=root, capture_output=True, text=True,
                                encoding="utf-8", timeout=180)
        (output / (name + ".log")).write_text(
            shlex.join(command) + "\n" + result.stdout + result.stderr, encoding="utf-8")
        if result.returncode != 0:
            raise RuntimeError(f"{name} failed; see {output / (name + '.log')}")
        return result.stdout

    executable = output / "vss-async-completion"
    sources = ["apps/desktop/src/engine/vss_async_completion.cpp",
               "apps/desktop/tests/vss_async_completion_tests.cpp", "tests/unit/test_main.cpp"]
    run("build", flags + sources + ["-o", str(executable)])
    text = run("tests", [str(executable)])
    counts = [line for line in text.splitlines() if line.endswith(" case(s) executed")]
    if len(counts) != 1 or int(counts[0].split()[0]) <= 0:
        raise RuntimeError("No verified test cases executed")
    header = output / "header.cpp"
    header.write_text('#include "engine/vss_async_completion.hpp"\nint main() {}\n', encoding="utf-8")
    run("header", flags + ["-fsyntax-only", str(header)])
    result = {"scope": "portable-policy-only", "vss-async-completion": int(counts[0].split()[0]),
              "production-header": 1, "sanitizers": args.sanitizers,
              "windows-sdk-vss-tested": False, "qt-application-tested": False}
    (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
