#pragma once

// P3 acceptance run: the end-to-end evidence of the sync core.
//
// The run builds two real directories in a dedicated per-run directory, drives
// the same engine the application uses, and reports every checked item through
// the shared test harness, so a failing scenario makes the process exit non-zero.
// The scenarios are the ones the delivery plan names: independent additions, the
// same name added on both ends, one end deleting while the other modifies, a file
// that changes after the preview, cancelling a run, an interrupted run recovered
// from its journal, keep-both decisions, and the recycle, backup and baseline
// state each of them leaves behind.
//
// The run never touches a user installation: every path comes from the argument
// it is given, and the default is a fresh directory under the repository build
// tree.

#include <string>

namespace stsync::desktop {

struct Dg3AcceptanceOptions {
    std::string work_directory;  // empty: <repo>/build/evidence/dg3-<stamp>
    bool keep_work_directory{false};
    bool verbose{false};
};

struct Dg3AcceptanceResult {
    int passed{0};
    int failed{0};
    int recorded{0};
    std::string conclusion_fingerprint;  // stable across two runs on the same inputs
    std::string report_path;
};

// Runs every scenario and prints one line per checked item. Returns a result whose
// `failed` count decides the process exit code.
Dg3AcceptanceResult run_dg3_acceptance(const Dg3AcceptanceOptions& options);

}  // namespace stsync::desktop
