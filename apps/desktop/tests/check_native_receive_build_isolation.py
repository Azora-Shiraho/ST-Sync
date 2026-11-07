"""Verify the receive hash gate against actual Linux/Ninja compiler and linker inputs."""
import argparse
import json
import pathlib
import shlex

from check_bootstrap_build_isolation import compile_arguments, require, run


def main():
    parser = argparse.ArgumentParser()
    for name in ("build", "source", "ninja", "nm", "output"):
        parser.add_argument("--" + name, required=True)
    args = parser.parse_args()
    build, source, output = (pathlib.Path(value).resolve() for value in (args.build, args.source, args.output))
    output.mkdir(parents=True, exist_ok=True)
    (output / "result.json").unlink(missing_ok=True)
    commands = json.loads((build / "compile_commands.json").read_text())

    def entry(target, suffix):
        matches = [command for command in commands
                   if f"CMakeFiles/{target}.dir/" in command.get("command", " ".join(command.get("arguments", [])))
                   and command["file"].endswith(suffix)]
        require(len(matches) == 1, f"Expected one compiler command for {target}/{suffix}")
        return matches[0]

    production = entry("stsync_desktop_support", "runtime/native_receive_worker.cpp")
    fixture = entry("stsync_desktop_test_support", "runtime/native_receive_worker.cpp")
    gated = entry("stsync_native_receive_window_support", "runtime/native_receive_worker.cpp")
    application = entry("stsync_desktop", "/src/main.cpp")
    window = entry("stsync_native_receive_window_tests", "tests/native_receive_window_tests.cpp")
    for command in (production, fixture, application):
        flags = compile_arguments(command)
        require("-DSTSYNC_NATIVE_RECEIVE_PRODUCTION_BUILD=1" in flags, "Missing production receive marker")
        require(not any(flag.startswith("-DSTSYNC_NATIVE_RECEIVE_TEST_GATE") for flag in flags),
                "Receive gate macro leaked into a normal support/application target")
    for command in (gated, window):
        flags = compile_arguments(command)
        require("-DSTSYNC_NATIVE_RECEIVE_TEST_GATE=1" in flags, "Isolated gate macro is missing")
        require("-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1" in flags, "Receive variant lost the bootstrap production boundary")
        require(not any(flag.startswith(("-DSTSYNC_NATIVE_RECEIVE_PRODUCTION_BUILD", "-DSTSYNC_BOOTSTRAP_TEST_BUILD"))
                        for flag in flags), "Mixed support definitions entered the gated target")

    client = output / "gate-header.cpp"
    client.write_text('#include "native_receive_hash_gate.hpp"\nint main() { return 0; }\n')
    include = "-I" + str(source / "apps/desktop/tests")
    result = run(compile_arguments(gated) + ["-fsyntax-only", str(client)], build, output / "gate-header-positive.log")
    require(result.returncode == 0, "Positive gate header control failed")
    result = run(compile_arguments(production) + [include, "-fsyntax-only", str(client)],
                 build, output / "production-header-rejected.log")
    require(result.returncode != 0 and "belong only to isolated test targets" in result.stderr,
            "Production compiler accepted the gate header")
    result = run(compile_arguments(production) + [include, "-DSTSYNC_NATIVE_RECEIVE_TEST_GATE=1", "-fsyntax-only", str(client)],
                 build, output / "mixed-macros-rejected.log")
    require(result.returncode != 0 and "definitions must not be combined" in result.stderr,
            "Production compiler accepted injected gate definitions")

    for name, expected in (("libstsync_desktop_support.a", False), ("libstsync_desktop_test_support.a", False),
                           ("stsync_desktop", False), ("libstsync_native_receive_window_support.a", True),
                           ("stsync_native_receive_window_tests", True)):
        result = run([args.nm, "-C", "--defined-only", str(build / "apps/desktop" / name)],
                     build, output / (name + ".symbols.log"))
        require(result.returncode == 0, f"Cannot inspect symbols in {name}")
        present = "stsync::desktop::testing::native_receive_hash_gate" in result.stdout
        require(present == expected, f"Wrong receive gate symbol presence in {name}")
        if not expected:
            require("stsync::desktop::testing::NativeReceiveHashGate" not in result.stdout,
                    f"Receive gate type leaked into {name}")

    supports = {"libstsync_desktop_support.a", "libstsync_desktop_test_support.a",
                "libstsync_native_receive_window_support.a"}
    for target, library in (("stsync_desktop", "libstsync_desktop_support.a"),
                            ("stsync_desktop_tests", "libstsync_desktop_test_support.a"),
                            ("stsync_native_receive_window_tests", "libstsync_native_receive_window_support.a")):
        result = run([args.ninja, "-t", "commands", target], build, output / (target + ".commands.log"))
        require(result.returncode == 0, f"Cannot inspect actual link command for {target}")
        links = [line for line in result.stdout.splitlines() if " -o " in line and library in line]
        require(len(links) == 1, f"Expected one actual link command for {target}")
        linked = {pathlib.Path(part).name for part in shlex.split(links[0])} & supports
        require(linked == {library}, f"Mixed support variants entered {target}")

    report = {"gate_macros_only_in_isolated_targets": True, "bootstrap_production_boundary_preserved": True,
              "production_header_and_mixed_macros_rejected": True,
              "gate_symbols_only_in_isolated_targets": True, "support_variants_not_mixed_in_links": True}
    (output / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print("Receive hash gate compile, symbol and link isolation checks passed.")


if __name__ == "__main__":
    main()
