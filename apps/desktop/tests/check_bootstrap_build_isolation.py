"""Check the production/fixture boundary using real Linux Ninja build commands."""
import argparse
import json
import os
import pathlib
import shlex
import subprocess


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(command, cwd, log):
    result = subprocess.run(command, cwd=cwd, text=True, capture_output=True)
    log.write_text("COMMAND: " + shlex.join(command) + "\n" + result.stdout + result.stderr)
    return result


def compile_arguments(entry):
    args = entry.get("arguments") or shlex.split(entry["command"])
    result = []
    skip = False
    for part in args:
        if skip:
            skip = False
            continue
        if part in ("-o", "-MF", "-MT", "-MQ"):
            skip = True
            continue
        if part in ("-MD", "-MMD", "-c") or part == entry["file"]:
            continue
        result.append(part)
    return result


def main():
    os.environ["LC_ALL"] = "C"
    parser = argparse.ArgumentParser()
    for name in ("build", "source", "ninja", "nm", "output"):
        parser.add_argument("--" + name, required=True)
    args = parser.parse_args()
    build, source, output = (pathlib.Path(x).resolve() for x in (args.build, args.source, args.output))
    output.mkdir(parents=True, exist_ok=True)
    (output / "result.json").unlink(missing_ok=True)
    commands = json.loads((build / "compile_commands.json").read_text())

    def entry(target, suffix):
        matches = [c for c in commands if f"CMakeFiles/{target}.dir/" in c.get("command", " ".join(c.get("arguments", [])))
                   and c["file"].endswith(suffix)]
        require(len(matches) == 1, f"Expected one compile command for {target}/{suffix}")
        return matches[0]

    production = entry("stsync_desktop_support", "runtime/native_bootstrap.cpp")
    fixture = entry("stsync_desktop_test_support", "runtime/native_bootstrap.cpp")
    application = entry("stsync_desktop", "/src/main.cpp")
    consumer = entry("stsync_desktop_tests", "tests/source_bridge_tests.cpp")
    reader = entry("stsync_bootstrap_source_reader_tests", "tests/bootstrap_source_reader.cpp")
    windows_inspection = entry("stsync_bootstrap_source_reader_tests", "tests/windows_source_inspection.cpp")
    for command in (production, application):
        require("-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1" in compile_arguments(command),
                "Production build marker is missing")
        require(not any(x.startswith("-DSTSYNC_BOOTSTRAP_TEST_BUILD") for x in compile_arguments(command)),
                "Fixture macro leaked into production compiler arguments")
    for command in (fixture, consumer, reader, windows_inspection):
        require("-DSTSYNC_BOOTSTRAP_TEST_BUILD=1" in compile_arguments(command),
                "Fixture library and consumer do not share the test definition")
        require(not any(x.startswith("-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD") for x in compile_arguments(command)),
                "Production definitions entered the fixture variant")

    normal = output / "production-header.cpp"
    normal.write_text('#include "runtime/native_bootstrap.hpp"\nint main() { return 0; }\n')
    result = run(compile_arguments(production) + ["-fsyntax-only", str(normal)], build, output / "production-header.log")
    require(result.returncode == 0, "Control compilation with production headers failed")

    resource_client = output / "untrusted-resource-client.cpp"
    resource_client.write_text('''#include "runtime/native_bootstrap.hpp"
using namespace stsync::desktop;
void attempt(NativeBootstrapSource& source, const NativeShareMapping& mapping,
             const QJsonObject& prepare, QString* error) {
    source.build_private_index(mapping, prepare, {}, error);
}
''')
    result = run(compile_arguments(production) + ["-fsyntax-only", str(resource_client)], build,
                 output / "production-arbitrary-resource-rejected.log")
    require(result.returncode != 0 and "private" in result.stderr and "build_private_index" in result.stderr,
            "Production caller could inject arbitrary resource input")

    client = output / "test-copy-client.cpp"
    client.write_text('''#include "bootstrap_test_access.hpp"
using namespace stsync::desktop;
bool (*volatile fixture_copy)(NativeBootstrapSource&, const NativeShareMapping&, const QJsonObject&, QString*) =
    &NativeBootstrapSourceTestAccess::build_validation_copy;
int main() { return fixture_copy == nullptr; }
''')
    extra_include = "-I" + str(source / "apps/desktop/tests")
    result = run(compile_arguments(production) + [extra_include, "-fsyntax-only", str(client)], build,
                 output / "production-test-header-rejected.log")
    require(result.returncode != 0 and "requires the isolated test-support build" in result.stderr,
            "Production parameters did not reject the fixture access header at its explicit boundary")
    result = run(compile_arguments(production) + [extra_include, "-DSTSYNC_BOOTSTRAP_TEST_BUILD=1", "-fsyntax-only", str(client)],
                 build, output / "production-mixed-macros-rejected.log")
    require(result.returncode != 0 and "definitions must not be combined" in result.stderr,
            "Injecting a test macro into a production compile did not fail closed")

    reader_client = output / "test-reader-client.cpp"
    reader_client.write_text('#include "bootstrap_source_reader.hpp"\nint main() { return 0; }\n')
    result = run(compile_arguments(reader) + ["-fsyntax-only", str(reader_client)], build,
                 output / "fixture-reader-header.log")
    require(result.returncode == 0, "Positive reader header control compilation failed")
    result = run(compile_arguments(production) + [extra_include, "-fsyntax-only", str(reader_client)], build,
                 output / "production-reader-header-rejected.log")
    require(result.returncode != 0 and "requires the isolated test-support build" in result.stderr,
            "Production compiler arguments accepted the test-only reader header")
    result = run(compile_arguments(production) + [extra_include, "-DSTSYNC_BOOTSTRAP_TEST_BUILD=1", "-fsyntax-only", str(reader_client)],
                 build, output / "production-reader-mixed-macros-rejected.log")
    require(result.returncode != 0 and "definitions must not be combined" in result.stderr,
            "Reader header accepted injected test definitions in a production compilation")

    inspection_client = output / "test-windows-inspection-client.cpp"
    inspection_client.write_text('#include "windows_source_inspection.hpp"\nint main() { return 0; }\n')
    result = run(compile_arguments(windows_inspection) + ["-fsyntax-only", str(inspection_client)], build,
                 output / "fixture-windows-inspection-header.log")
    require(result.returncode == 0, "Positive Windows inspection header control compilation failed")
    result = run(compile_arguments(production) + [extra_include, "-fsyntax-only", str(inspection_client)], build,
                 output / "production-windows-inspection-header-rejected.log")
    require(result.returncode != 0 and "requires the isolated test-support build" in result.stderr,
            "Production compiler arguments accepted the test-only Windows inspection header")
    result = run(compile_arguments(production) + [extra_include, "-DSTSYNC_BOOTSTRAP_TEST_BUILD=1", "-fsyntax-only", str(inspection_client)],
                 build, output / "production-windows-inspection-mixed-macros-rejected.log")
    require(result.returncode != 0 and "definitions must not be combined" in result.stderr,
            "Windows inspection header accepted injected test definitions in a production compilation")

    prod_lib = build / "apps/desktop/libstsync_desktop_support.a"
    test_lib = build / "apps/desktop/libstsync_desktop_test_support.a"
    for path, expected in ((prod_lib, False), (build / "apps/desktop/stsync_desktop", False), (test_lib, True)):
        result = run([args.nm, "-C", "--defined-only", str(path)], build, output / (path.name + ".symbols.log"))
        require(result.returncode == 0, f"Cannot inspect defined symbols in {path.name}")
        require(("NativeBootstrapSource::build_validation_copy(" in result.stdout) == expected,
                f"Wrong fixture builder symbol presence in {path.name}")
        require("stsync::desktop::test::BootstrapSourceReader::" not in result.stdout,
                f"Unintegrated reader prototype leaked into {path.name}")
        require("stsync::desktop::test::inspect_windows_source_handle" not in result.stdout,
                f"Diagnostic Windows inspector leaked into {path.name}")
    result = run([args.nm, "-C", "--defined-only", str(build / "apps/desktop/stsync_bootstrap_source_reader_tests")],
                 build, output / "fixture-reader.symbols.log")
    require(result.returncode == 0 and "stsync::desktop::test::BootstrapSourceReader::open(" in result.stdout,
            "Reader implementation is missing from its isolated test executable")
    require("stsync::desktop::test::inspect_windows_source_handle(" in result.stdout and
            "stsync::desktop::test::inspect_windows_source_handle_for_test(" in result.stdout,
            "Windows inspection implementation is missing from its isolated test executable")

    obj = output / "test-copy-client.o"
    result = run(compile_arguments(consumer) + ["-fno-lto", "-O0", "-c", str(client), "-o", str(obj)],
                 build, output / "fixture-client-compile.log")
    require(result.returncode == 0, "Fixture client compilation failed")
    result = run([args.nm, "-C", "-u", str(obj)], build, output / "fixture-client-undefined.log")
    require(result.returncode == 0 and "NativeBootstrapSource::build_validation_copy(" in result.stdout,
            "Fixture client lost its actual unresolved builder reference")

    result = run([args.ninja, "-t", "commands", "stsync_desktop_tests"], build, output / "test-target-commands.log")
    require(result.returncode == 0, "Cannot inspect actual test link command")
    candidates = [line for line in result.stdout.splitlines() if " -o " in line and "libstsync_desktop_test_support.a" in line]
    require(len(candidates) == 1, "Expected one fixture-test link command")
    link = shlex.split(candidates[0])
    if link[:2] == [":", "&&"]:
        link = link[2:]
    if "&&" in link:
        link = link[:link.index("&&")]
    require(not any(x.endswith("libstsync_desktop_support.a") for x in link), "Both support variants entered fixture link")
    app_commands = subprocess.check_output([args.ninja, "-t", "commands", "stsync_desktop"], cwd=build, text=True)
    app_link = [line for line in app_commands.splitlines() if " -o " in line and "libstsync_desktop_support.a" in line]
    require(len(app_link) == 1 and "libstsync_desktop_test_support.a" not in app_link[0], "Fixture support entered application link")
    linked = []
    inserted = False
    for part in link:
        # Probe outputs must not overwrite the real target's linker depfile.
        if part.startswith(("-Wl,--dependency-file=", "-Wl,--dependency-file,")):
            continue
        if part.endswith(".o"):
            if not inserted:
                linked.append(str(obj))
                inserted = True
        else:
            linked.append(part)
    require(inserted, "Actual test linker had no object inputs")
    output_position = linked.index("-o") + 1
    linked[output_position] = str(output / "fixture-client")
    result = run(linked, build, output / "fixture-client-link.log")
    require(result.returncode == 0, "Positive fixture link failed; negative link would be inconclusive")
    production_link = [str(prod_lib) if x.endswith("libstsync_desktop_test_support.a") else x for x in linked]
    production_link[output_position] = str(output / "production-client")
    result = run(production_link, build, output / "production-client-link-rejected.log")
    undefined = [line for line in result.stderr.splitlines() if "undefined reference" in line]
    require(result.returncode != 0 and undefined and
            all("NativeBootstrapSource::build_validation_copy(" in line for line in undefined),
            "Production link did not fail solely for the missing fixture builder")
    report = {"arbitrary_production_resource_input_rejected": True, "fixture_macro_absent_from_production": True, "test_macro_consistent": True,
              "production_and_test_macros_cannot_be_combined": True,
              "production_header_compiles": True, "production_test_header_rejected": True,
              "production_library_and_app_builder_absent": True, "test_library_builder_present": True,
              "same_client_test_link_succeeds": True, "same_client_production_link_rejects_missing_builder": True,
              "support_variants_not_mixed_in_links": True,
              "reader_header_positive_control": True, "production_reader_header_rejected": True,
              "reader_mixed_macros_rejected": True, "reader_symbols_only_in_isolated_executable": True,
              "windows_inspection_header_positive_control": True,
              "production_windows_inspection_header_rejected": True,
              "windows_inspection_mixed_macros_rejected": True,
              "windows_inspection_symbols_only_in_isolated_executable": True}
    (output / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print("Production/fixture compile, symbol and paired-link boundary checks passed.")


if __name__ == "__main__":
    main()
