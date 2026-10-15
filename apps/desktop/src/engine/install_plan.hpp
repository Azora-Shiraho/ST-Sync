#pragma once

// Install plan: the ordered steps that install or update one tavern instance.
//
// The plan is data, not an action: every step names the program, the separate
// arguments, the working directory and the environment it needs, so the task
// controller can run it, report its stage and cancel it as one process tree.
// Planning is Qt free and free of side effects, which is what makes the steps
// checkable in a test without downloading anything.
//
// Program sources: the official SillyTavern checkout, an optional Launcher
// checkout, or a directory the user already has (takeover, no download).

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine/profile.hpp"
#include "engine/toolchain.hpp"

namespace stsync::desktop {

enum class InstallSource : std::uint8_t {
    kOfficialGit = 0,  // direct checkout of the official repository
    kLauncherInstall,  // the Launcher is installed and owns the tavern
    kExistingDirectory,  // takeover of a directory that already exists
};

const char* to_string(InstallSource source);
std::optional<InstallSource> parse_install_source(std::string_view text);

// Ordered installation stages. The interface shows them in this order and a
// failed stage names itself in the task result.
enum class InstallStage : std::uint8_t {
    kDetectDirectory = 0,
    kCheckTools,
    kFetchSource,
    kCheckoutVersion,
    kPrepareDependencies,
    kValidate,
    kRecordProfile,
};

const char* to_string(InstallStage stage);
std::vector<InstallStage> install_stage_order();

enum class InstallStepKind : std::uint8_t {
    kInternal = 0,  // no program: the controller performs it
    kCommand,       // one external program
};

const char* to_string(InstallStepKind kind);

struct InstallStep {
    InstallStage stage{InstallStage::kDetectDirectory};
    InstallStepKind kind{InstallStepKind::kInternal};
    std::string title;             // Simplified Chinese, shown in the task area
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::filesystem::path working_directory;
    std::vector<std::pair<std::string, std::string>> environment;
    std::uint32_t timeout_ms{600000};
    bool resumable{false};   // safe to run again after a cancel or a failure
    bool destructive{false}; // rewrites files inside the instance directory
};

struct InstallRequest {
    InstallSource source{InstallSource::kOfficialGit};
    std::string instance_id;
    std::filesystem::path instance_directory;  // the tavern directory itself
    std::filesystem::path data_space_root;
    std::string repository_url{"https://github.com/SillyTavern/SillyTavern"};
    std::string mirror_url;  // used instead of the official URL when set
    std::string branch{"release"};
    std::string target_commit;  // empty means the branch head
    std::string npm_registry;
    std::string git_mirror_prefix;
    std::string proxy;
    std::string entry_relative_path;
    bool install_launcher{false};
    std::filesystem::path launcher_directory;
};

// Tools the plan needs. Missing tools turn into a blocking report instead of a
// failed command.
struct InstallTools {
    ToolInfo git;
    ToolInfo node;
    ToolInfo npm;
};

// A missing tool blocks the install when it is required for this source; an
// optional tool only limits what the instance can do afterwards, so a takeover
// of an existing directory can still be recorded.
enum class ToolRequirement : std::uint8_t {
    kRequired = 0,
    kOptional,
};

const char* to_string(ToolRequirement requirement);

struct InstallBlocker {
    std::string tool;  // "git", "node", "npm" or a directory name
    ToolRequirement requirement{ToolRequirement::kRequired};
    std::string detail;  // Simplified Chinese
};

struct InstallPlan {
    InstallRequest request;
    InstallTools tools;
    std::vector<InstallStep> steps;
    std::vector<InstallBlocker> blockers;

    // Blockers that stop the install. An optional tool that is missing keeps its
    // blocker but does not make the plan unusable.
    bool ok() const {
        for (const InstallBlocker& blocker : blockers) {
            if (blocker.requirement == ToolRequirement::kRequired) {
                return false;
            }
        }
        return !steps.empty();
    }
    const InstallStep* find(InstallStage stage) const;
};

// Locates the tools the request needs. Node and npm are only required for the
// dependency stage, so a takeover of a prepared directory can proceed without
// them; the plan reports what is missing instead of failing early.
InstallTools locate_install_tools(const InstallRequest& request);

// Builds the ordered plan. `existing_directory` is inspected to decide between a
// fresh checkout and an update of an existing one.
InstallPlan plan_install(const InstallRequest& request, const InstallTools& tools,
                         bool existing_repository, bool dependencies_present);

// Command that reads the current commit of an existing checkout.
InstallStep plan_rev_parse(const InstallRequest& request, const ToolInfo& git);

// Arguments for the dependency stage: the lock file is preferred when it exists.
std::vector<std::string> dependency_arguments(bool lock_file_present);

// Files that identify a prepared instance, used by the install page and by the
// DG7 acceptance run.
bool has_dependency_tree(const std::filesystem::path& instance_directory);
bool has_package_lock(const std::filesystem::path& instance_directory);

// Backup and staging locations used while an update replaces program content.
std::filesystem::path plan_backup_directory(const std::filesystem::path& instance_directory,
                                            std::string_view stamp);
std::filesystem::path plan_staging_directory(const std::filesystem::path& instance_directory,
                                             std::string_view stamp);

// Runs the commands of one plan step and returns their combined result. Shared
// with the update path so both report the same failure text. `cancelled` is
// polled while a command runs: when it returns true the process tree of that
// command is ended and the result reports the cancellation.
CommandResult run_install_step(const InstallStep& step,
                               const std::function<bool()>& cancelled = {});

}  // namespace stsync::desktop
