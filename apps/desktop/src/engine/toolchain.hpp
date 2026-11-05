#pragma once

// Tool location: finds the external programs the install and run tasks call.
//
// Only verifiable locations are accepted: a program is reported with the path it
// was found at and where that path came from, so the interface can show why a
// tool is considered available. Nothing is installed or downloaded here. The
// module is Qt free and starts processes through the bounded runner declared
// below, which the tests replace with a stub.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace stsync::desktop {

enum class ToolKind : std::uint8_t {
    kGit = 0,
    kNode,
    kNpm,
    kCustom,
};

const char* to_string(ToolKind kind);
std::optional<ToolKind> parse_tool_kind(std::string_view text);

enum class ToolOrigin : std::uint8_t {
    kExplicit = 0,   // recorded in the profile or chosen by the user
    kBundled,        // next to the application, from the delivery package
    kSystemPath,     // found on PATH
    kKnownLocation,  // a well known installation directory of the platform
};

const char* to_string(ToolOrigin origin);

struct ToolQuery {
    ToolKind kind{ToolKind::kGit};
    std::string explicit_path;                // highest priority when not empty
    std::vector<std::filesystem::path> bundled_roots;
    std::vector<std::string> path_directories;  // empty means the process PATH
    std::vector<std::filesystem::path> known_locations;  // empty means platform defaults
    // Executable file names to look for, in priority order. Empty means the
    // names compiled in for the tool kind on this platform.
    std::vector<std::string> file_names;
};

struct ToolInfo {
    ToolKind kind{ToolKind::kGit};
    std::filesystem::path executable;
    ToolOrigin origin{ToolOrigin::kSystemPath};
    std::string version;  // filled by probe_version, empty until then
    std::string version_error;
    bool ok() const { return !executable.empty(); }
};

// Path conversions. A profile stores paths as UTF-8, while std::filesystem::path
// on Windows interprets a narrow string with the active code page, which would
// corrupt Chinese and emoji names on a non UTF-8 host. Everything that converts
// between a stored path and a filesystem path goes through these two functions.
std::filesystem::path path_from_utf8(const std::string& text);
std::string path_to_utf8(const std::filesystem::path& path);

struct CommandResult {
    int exit_code{-1};
    bool started{false};
    bool timed_out{false};
    bool cancelled{false};
    std::string standard_output;
    std::string standard_error;
    std::string failure;  // Simplified Chinese when the command could not run

    bool ok() const { return started && !timed_out && !cancelled && exit_code == 0; }
};

struct Command {
    std::filesystem::path executable;
    std::vector<std::string> arguments;  // passed as separate arguments, never a shell line
    std::filesystem::path working_directory;
    std::vector<std::pair<std::string, std::string>> environment;  // added to the parent environment
    std::uint32_t timeout_ms{30000};
    std::size_t max_output_bytes{65536};
    // Polled while the command runs. Returning true ends the process tree and
    // reports the cancellation, so a long install step can be stopped instead of
    // only being noticed at the next stage boundary.
    std::function<bool()> cancelled;
};

// Runs a command without a shell. The returned text is decoded as UTF-8.
CommandResult run_command_capture(const Command& command);

// Locates one tool. A missing tool yields an empty executable and keeps the
// searched locations in the result for the interface to explain.
ToolInfo locate_tool(const ToolQuery& query);

// Resolves npm without a shell. Windows script shims require their adjacent
// npm-cli.js and a selected native Node executable; custom shim logic is never
// interpreted. The explicit platform flag allows portable policy tests.
struct NpmInvocation {
    std::filesystem::path executable;
    std::vector<std::string> prefix_arguments;
    std::string error;
    bool ok() const { return !executable.empty() && error.empty(); }
};
NpmInvocation resolve_npm_invocation(const ToolInfo& npm, const ToolInfo& node,
                                     bool windows);

// Reads the version of a located tool. Node and npm report through `--version`,
// Git through `--version`; the first line is kept.
ToolInfo probe_version(const ToolInfo& tool);

// Default search order for one tool on this platform.
std::filesystem::path managed_tool_root();
std::vector<std::filesystem::path> default_known_locations(ToolKind kind);
std::vector<std::string> default_file_names(ToolKind kind);

// The environment variables a git, npm and node invocation should see, so an
// install task can apply a mirror and a proxy without a shell line.
std::vector<std::pair<std::string, std::string>> build_tool_environment(
    const std::string& proxy, const std::string& npm_registry, const std::string& git_mirror_prefix);

}  // namespace stsync::desktop
