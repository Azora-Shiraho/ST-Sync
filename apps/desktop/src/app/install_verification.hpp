#pragma once

// Install verification: the DG7 check on a real installation source.
//
// It exercises the install path the way the interface drives it: the plan is
// built from located tools, the checkout is performed by running the plan's own
// steps, the module tree is prepared with the package manager, a mirror setting
// is proved to reach the tool, an interrupted command reports the cancellation
// instead of a failure, and the resulting directory is validated as an instance.
//
// Every artifact goes to the directory handed in by the caller, so nothing is
// written to an installation the user already has.

#include <QString>

#include <cstdint>
#include <filesystem>
#include <vector>

namespace stsync::desktop {

struct InstallVerificationOptions {
    std::filesystem::path root;                 // dedicated directory for the check
    std::string repository_url{"https://github.com/SillyTavern/SillyTavern"};
    std::string mirror_url;                     // git insteadOf prefix, when set
    std::string npm_registry;                   // registry used by the dependency step
    std::string branch{"release"};
    std::uint32_t clone_timeout_ms{900000};
    std::uint32_t dependency_timeout_ms{900000};
    // Also performs the dependency step for real. It downloads packages, so a
    // caller that only needs the plan can turn it off.
    bool run_dependencies{true};
};

struct InstallVerificationReport {
    std::vector<QString> lines;
    int passed{0};
    int failed{0};
    bool ok() const { return failed == 0; }
    QString toText() const;
};

InstallVerificationReport runInstallVerification(const InstallVerificationOptions& options);

}  // namespace stsync::desktop
