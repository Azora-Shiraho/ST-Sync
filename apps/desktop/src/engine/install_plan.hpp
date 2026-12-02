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
struct TavernDetection {
    bool valid{false};
    bool is_launcher_managed{false};
    std::filesystem::path instance_directory;
    std::filesystem::path launcher_directory;
    std::filesystem::path data_space_root;
};

TavernDetection detect_tavern_directory(const std::filesystem::path& selected_directory);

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
    kFetchLauncher,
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
    std::string expected_origin_url; // preset fetch: require one exact official remote
    bool mirror_fast_forward_only{false}; // never roll an existing checkout back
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
    bool prepare_missing_tools{false};  // explicit consent for pinned Windows components
    std::filesystem::path launcher_directory;
    std::string launcher_repository_url{"https://github.com/SillyTavern/SillyTavern-Launcher"};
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

// Command that reads the branch, the commit and the local changes of an existing
// checkout before an update replaces its content.
InstallStep plan_workspace_state(const InstallRequest& request, const ToolInfo& git);

// The revision an update checks out. A fixed commit wins over the branch, and a
// branch is taken from the remote tracking ref, because a local branch may be
// behind the head that was just fetched.
std::string align_reference(const InstallRequest& request);

// ---------------------------------------------------------------------------
// State of an existing Git checkout
// ---------------------------------------------------------------------------
//
// An update aligns the working tree with a branch head or a fixed commit, so
// before it runs the plan has to know what the tree currently holds: the branch
// that is checked out, the commit it points at, and whether tracked or untracked
// content would be overwritten by `git checkout --force`. `git checkout --force`
// discards local modifications to tracked files, which is a data risk the
// interface must report before the update instead of discovering afterwards.
struct WorkspaceState {
    bool inspected{false};
    bool repository{false};
    std::string branch;                  // empty when HEAD is detached
    std::string head_commit;
    bool detached{false};
    std::vector<std::string> modified_files;   // tracked files with local changes
    std::vector<std::string> untracked_files;  // files Git does not track yet
    std::string expected_branch;  // branch the plan would align to, empty if none
    std::string expected_commit;  // fixed commit the plan would deploy, empty if none
    std::string error;            // Simplified Chinese, set when Git could not report

    // The branch that is checked out is not the branch this request would align.
    // A fixed-commit request or a checkout that already sits on the aligned
    // commit has no branch to compare, so the difference is only reported when a
    // branch is actually checked out and differs.
    bool branch_differs() const {
        return expected_commit.empty() && !expected_branch.empty() && !branch.empty() &&
               branch != expected_branch;
    }
    bool has_local_changes() const {
        return !modified_files.empty() || !untracked_files.empty();
    }
    // Tracked modifications are discarded by the alignment, whichever target is
    // used: a pinned commit replaces the content just like a branch head does.
    bool risky_update() const { return !modified_files.empty(); }
};

// Human readable summary of the inspected state, in Simplified Chinese. The
// interface and the acceptance report both show it, so the wording lives here.
std::string summarize_workspace_state(const WorkspaceState& state);

// Reads the state of an existing checkout. It runs `git status --porcelain=v1
// --branch` once and changes nothing.
WorkspaceState inspect_git_workspace(const InstallRequest& request, const ToolInfo& git,
                                     const std::function<bool()>& cancelled = {});

// ---------------------------------------------------------------------------
// Git mirror rewriting
// ---------------------------------------------------------------------------

// The environment variables that make Git rewrite the official repository URL to
// a mirror prefix. Exposed because the acceptance run proves the rewrite with a
// real repository instead of trusting the plan text.
std::vector<std::pair<std::string, std::string>> git_mirror_environment(
    const InstallRequest& request);

// ---------------------------------------------------------------------------
// Acceptance result of the Git update path
// ---------------------------------------------------------------------------

struct InstallGitCheck {
    std::string label;  // Simplified Chinese
    bool passed{false};
    std::string detail;
};

struct InstallGitVerificationReport {
    std::vector<InstallGitCheck> checks;
    int passed{0};
    int failed{0};
    std::string root;  // dedicated directory the run wrote to
    bool ok() const { return failed == 0; }
};

// Runs the update alignment and mirror rewriting of the install path against
// real repositories created inside `root`:
//
//   * a checkout that already exists is aligned to a branch head that moved, and
//     to a fixed commit that is not the head;
//   * a local modification and an untracked file are reported instead of being
//     silently discarded;
//   * a branch difference is reported as such;
//   * `url.<prefix>.insteadOf` really rewrites a clone and a fetch, proved with a
//     local bare repository that acts as the mirror.
//
// Everything is created below `root`; nothing outside it is touched.
InstallGitVerificationReport run_install_git_verification(const std::filesystem::path& root,
                                                          const ToolInfo& git);

// ---------------------------------------------------------------------------
// Component inventory of a tavern installation
// ---------------------------------------------------------------------------
//
// The tavern keeps frontend extensions in two places: the built-in directory
// next to the program and a per-user directory that takes precedence, plus a
// server side plugin directory. Each component is inspected read-only so the
// compatibility record can name its installation scope, manifest version, real
// commit and the storage entries its source declares. Boxes map the documented
// sample names onto the folder names they install under.

enum class ComponentScope : std::uint8_t {
    kBuiltinGlobal = 0,  // shipped with the program
    kGlobalExtension,    // third party extension installed for every user
    kUserExtension,      // extension installed for one user
    kServerPlugin,       // loaded by the server
};

const char* to_string(ComponentScope scope);

enum class ComponentCapability : std::uint8_t {
    kSupported = 0,      // identity and storage entries are known from source
    kFileCoverageOnly,   // only whole file coverage can be guaranteed
    kAdaptationRequired, // a data store or service needs its own adapter
    kUnknown,            // not enough source was available to decide
};

const char* to_string(ComponentCapability capability);

struct ComponentBox {
    std::string name;    // the name used by the design record, e.g. "shujuku"
    std::string folder;  // folder name the component installs under
};

// The boxes the design record measures, in the order it lists them.
std::vector<ComponentBox> component_boxes();

struct ComponentStorageEntry {
    std::string kind;  // e.g. "extension_settings", "user_files", "indexeddb"
    std::string path;  // relative file the entry was read from
};

struct ComponentInventory {
    std::string folder_name;
    std::string box_name;  // matched box, empty when no box matches
    ComponentScope scope{ComponentScope::kBuiltinGlobal};
    bool present{false};
    std::string manifest_path;
    std::string display_name;
    std::string manifest_version;
    std::string declared_js;
    std::string commit;  // real commit when the component has Git data
    std::string branch;
    bool has_git{false};
    std::vector<ComponentStorageEntry> storage_entries;
    ComponentCapability capability{ComponentCapability::kUnknown};
    std::string note;  // Simplified Chinese
};

struct PluginCompatibilityReport {
    std::vector<ComponentInventory> components;
    std::vector<std::string> scanned_roots;
    std::vector<std::string> missing;
    std::string error;
    bool ok() const { return error.empty(); }
};

// Reads the component inventory below one tavern directory. Nothing is written.
PluginCompatibilityReport scan_component_inventory(const std::filesystem::path& tavern_directory);

// Reads the inventory of components kept outside a tavern directory, for example
// checkouts in a fixture directory: every direct child carrying a manifest.json
// is inspected with the given scope.
PluginCompatibilityReport scan_component_fixtures(const std::filesystem::path& fixture_directory,
                                                   ComponentScope scope);

// Reads the commit and branch of one component checkout. Empty values mean the
// directory has no Git data or Git was not available.
void read_component_git_state(const std::filesystem::path& component_directory,
                              const ToolInfo& git, std::string* commit, std::string* branch);

// The inventory as UTF-8 text, with one line per component and its storage
// entries. The acceptance run writes it as evidence.
std::string plugin_inventory_text(const PluginCompatibilityReport& report);

// Value of an environment variable as UTF-8, empty when it is not set. The
// engine reads the environment here so the application layer does not have to
// touch the CRT's getenv directly.
std::string environment_value(const char* name);

// Decodes one path of `git status --porcelain` output. Git quotes a path that
// contains a byte outside printable ASCII and writes the byte as an octal
// escape, so the raw form is turned back into the real UTF-8 name.
std::string decode_git_path(const std::string& text);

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
