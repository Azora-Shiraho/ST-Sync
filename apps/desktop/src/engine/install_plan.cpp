#include "engine/install_plan.hpp"
#include "engine/git_mirror_policy.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <system_error>
#include <utility>

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

struct StageName {
    InstallStage stage;
    const char* id;
    const char* label;
};

constexpr StageName kStages[] = {
    {InstallStage::kDetectDirectory, "detect_directory", "检测目录与权限"},
    {InstallStage::kCheckTools, "check_tools", "准备运行组件"},
    {InstallStage::kFetchLauncher, "fetch_launcher", "获取官方 Launcher"},
    {InstallStage::kFetchSource, "fetch_source", "获取程序源码"},
    {InstallStage::kCheckoutVersion, "checkout_version", "对齐版本"},
    {InstallStage::kPrepareDependencies, "prepare_dependencies", "安装依赖"},
    {InstallStage::kValidate, "validate", "校验与记录"},
    {InstallStage::kRecordProfile, "record_profile", "写入目录档案"},
};

// Environment that points git at a mirror without losing the official repository
// identity: the recorded remote stays official, only the transfer is rewritten.
// The declaration lives in the header because the acceptance run proves the
// rewrite against a real repository instead of trusting the plan text.
std::vector<std::pair<std::string, std::string>> git_mirror_environment_impl(
    const InstallRequest& request) {
    const bool builtin = request.mirror_url == kBuiltinGitMirror;
    const std::string mirror = builtin
        ? builtin_git_mirror(request.repository_url).value_or(std::string()) : std::string();
    std::vector<std::pair<std::string, std::string>> environment =
        build_tool_environment(request.proxy, {}, mirror);
    // Git reads its global configuration from HOME. A headless environment does
    // not define it, and the effective global file must not depend on where the
    // application was started, so the configuration is pinned to one file inside
    // the install directory. The user's home directory is never written.
    const std::filesystem::path parent = request.instance_directory.parent_path();
    if (!parent.empty()) {
        const std::string git_home = path_to_utf8(parent / ".stsync-git");
        environment.emplace_back("HOME", git_home);
        environment.emplace_back("XDG_CONFIG_HOME", git_home);
        environment.emplace_back("GIT_CONFIG_GLOBAL", git_home + "/.gitconfig");
    }
    if (!mirror.empty()) {
        // The variable form of git config: URL rewriting is applied to the
        // program that is started, without touching the user's global config or
        // the remote that the checkout records.
        environment.emplace_back("GIT_CONFIG_COUNT", "1");
        environment.emplace_back("GIT_CONFIG_KEY_0",
                                 "url." + mirror + ".insteadOf");
        environment.emplace_back("GIT_CONFIG_VALUE_0", request.repository_url);
    }
    return environment;
}

InstallStep internal_step(InstallStage stage, const std::string& title, bool resumable) {
    InstallStep step;
    step.stage = stage;
    step.kind = InstallStepKind::kInternal;
    step.title = title;
    step.resumable = resumable;
    return step;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::string current;
    for (const char character : text) {
        if (character == '\n') {
            if (!current.empty() && current.back() == '\r') {
                current.pop_back();
            }
            lines.push_back(current);
            current.clear();
            continue;
        }
        current.push_back(character);
    }
    if (!current.empty()) {
        lines.push_back(current);
    }
    return lines;
}

std::string first_output_line(const CommandResult& result) {
    for (const std::string& line : split_lines(result.standard_output)) {
        if (!line.empty()) {
            return line;
        }
    }
    return {};
}

// One line of command output without the trailing carriage return or spaces.
std::string trim(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// ---------------------------------------------------------------------------
// Component inventory helpers
// ---------------------------------------------------------------------------

bool read_text_file(const std::filesystem::path& file, std::string* text) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::string buffer((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        return false;
    }
    *text = std::move(buffer);
    return true;
}

// First string value of a JSON key. The manifests put the display name and the
// version near the top, and a value that is not a string is skipped.
std::string read_json_string_field(const std::string& text, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    std::size_t position = text.find(needle);
    while (position != std::string::npos) {
        std::size_t cursor = text.find(':', position + needle.size());
        if (cursor != std::string::npos) {
            ++cursor;
            while (cursor < text.size() &&
                   (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\n' ||
                    text[cursor] == '\r')) {
                ++cursor;
            }
            if (cursor < text.size() && text[cursor] == '"') {
                const std::size_t end = text.find('"', cursor + 1);
                if (end != std::string::npos) {
                    return text.substr(cursor + 1, end - cursor - 1);
                }
            }
        }
        position = text.find(needle, position + needle.size());
    }
    return {};
}

// Text search over the source files of one component. A component is small
// enough to read directly, and this keeps the inventory free of a second tool.
bool source_contains(const std::filesystem::path& directory, const std::string& needle,
                     std::string* found_file, std::uintmax_t max_bytes) {
    std::error_code code;
    std::uintmax_t total = 0;
    std::filesystem::recursive_directory_iterator iterator(
        directory, std::filesystem::directory_options::skip_permission_denied, code);
    const std::filesystem::recursive_directory_iterator end;
    while (!code && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        std::error_code item_code;
        if (entry.is_directory(item_code)) {
            const std::string name = path_to_utf8(entry.path().filename());
            if (name == ".git" || name == "node_modules" || name == "dist" ||
                name == "backups" || name == "build") {
                iterator.disable_recursion_pending();
            }
        } else if (entry.is_regular_file(item_code)) {
            const std::string name = path_to_utf8(entry.path().filename());
            const bool readable_suffix =
                name.size() > 3 && (name.compare(name.size() - 3, 3, ".js") == 0 ||
                                    name.compare(name.size() - 4, 4, ".mjs") == 0 ||
                                    name.compare(name.size() - 4, 4, ".tsx") == 0 ||
                                    name.compare(name.size() - 3, 3, ".ts") == 0 ||
                                    name.compare(name.size() - 5, 5, ".json") == 0 ||
                                    name.compare(name.size() - 4, 4, ".html") == 0);
            const std::uintmax_t size = entry.file_size(item_code);
            if (readable_suffix && !item_code && size > 0 && size < 512 * 1024 &&
                total + size < max_bytes) {
                total += size;
                std::string text;
                if (read_text_file(entry.path(), &text) && text.find(needle) != std::string::npos) {
                    std::error_code relative_code;
                    const std::filesystem::path relative =
                        std::filesystem::relative(entry.path(), directory, relative_code);
                    *found_file = relative_code ? path_to_utf8(entry.path())
                                                : path_to_utf8(relative);
                    return true;
                }
            }
        }
        iterator.increment(code);
    }
    return false;
}

constexpr std::uintmax_t kStorageScanLimit = 48ull * 1024 * 1024;

// Storage entries the design record distinguishes, in the order they are
// reported. The first entry the source shows becomes the capability basis.
struct StorageProbe {
    const char* kind;
    const char* needle;
    ComponentCapability capability;
};

constexpr StorageProbe kStorageProbes[] = {
    {"sqlite_or_vector", "sql.js", ComponentCapability::kAdaptationRequired},
    {"indexeddb", "indexedDB", ComponentCapability::kAdaptationRequired},
    {"localstorage", "localStorage", ComponentCapability::kFileCoverageOnly},
    {"user_files", "/user/files", ComponentCapability::kFileCoverageOnly},
    {"extension_settings", "extension_settings", ComponentCapability::kFileCoverageOnly},
    {"extension_settings", "extensionSettings", ComponentCapability::kFileCoverageOnly},
    {"chat_metadata", "chat_metadata", ComponentCapability::kFileCoverageOnly},
    {"chat_metadata", "chatMetadata", ComponentCapability::kFileCoverageOnly},
    {"power_user", "power_user", ComponentCapability::kFileCoverageOnly},
};

void probe_storage_entries(const std::filesystem::path& directory, ComponentInventory* component) {
    std::string declared_source;
    const fs::path declared = path_from_utf8(component->declared_js);
    std::error_code code;
    if (!declared.empty() && !declared.is_absolute() &&
        component->declared_js.find("..") == std::string::npos &&
        fs::file_size(directory / declared, code) <= kStorageScanLimit && !code) {
        read_text_file(directory / declared, &declared_source);
    }
    for (const StorageProbe& probe : kStorageProbes) {
        if (std::any_of(component->storage_entries.begin(), component->storage_entries.end(),
                        [&probe](const auto& entry) { return entry.kind == probe.kind; })) continue;
        std::string found;
        if (declared_source.find(probe.needle) != std::string::npos) {
            found = component->declared_js;
        }
        if (!found.empty() || source_contains(directory, probe.needle, &found, kStorageScanLimit)) {
            component->storage_entries.push_back({probe.kind, found});
            if (component->capability == ComponentCapability::kUnknown ||
                probe.capability == ComponentCapability::kAdaptationRequired) {
                component->capability = probe.capability;
            }
        }
    }
}

std::string component_note(const ComponentInventory& component) {
    switch (component.capability) {
        case ComponentCapability::kSupported:
            return "身份与已核验存储入口来自源码；按资料类型纳入同步。";
        case ComponentCapability::kFileCoverageOnly:
            return "源码检索提供存储入口线索；整文件规则与浏览器状态分别验收，结构化合并待验证。";
        case ComponentCapability::kAdaptationRequired:
            return "存在浏览器内数据库或向量缓存等入口，需要专用适配或一致性快照。";
        case ComponentCapability::kUnknown:
            return "未在源码中发现已核验存储入口，能力待检查。";
    }
    return {};
}

std::string manifest_relative_path(const std::filesystem::path& directory) {
    std::error_code code;
    if (std::filesystem::is_regular_file(directory / "manifest.json", code)) {
        return "manifest.json";
    }
    return {};
}

// The boxes the design record measures, in the order it lists them. The folder
// name is the name the component installs under and the name the commit of the
// sample was read from.
std::vector<ComponentBox> component_boxes_impl() {
    return {{"JS-Slash-Runner", "JS-Slash-Runner"},
            {"记忆增强表格", "st-memory-enhancement"},
            {"LittleWhiteBox", "LittleWhiteBox"},
            {"shujuku", "shujuku"},
            {"ST-Prompt-Template", "ST-Prompt-Template"},
            {"NoAss", "NoAss"}};
}

std::string match_box(const std::string& folder_name) {
    const auto fold = [](std::string value) {
        for (char& byte : value) {
            if (byte >= 'A' && byte <= 'Z') byte = static_cast<char>(byte + ('a' - 'A'));
        }
        return value;
    };
    for (const ComponentBox& box : component_boxes_impl()) {
        if (fold(folder_name) == fold(box.name) || fold(folder_name) == fold(box.folder)) {
            return box.name;
        }
    }
    return {};
}

std::string scope_label(ComponentScope scope) {
    return to_string(scope);
}

std::string summary_line(const ComponentInventory& component) {
    std::string line = component.folder_name;
    if (!component.box_name.empty()) {
        line += "（样本 " + component.box_name + "）";
    }
    line += " 作用域=" + scope_label(component.scope);
    line += " 清单版本=" +
            (component.manifest_version.empty() ? std::string("未读取") : component.manifest_version);
    line += " 提交=" + (component.commit.empty()
                            ? std::string("无 Git 数据")
                            : component.commit.substr(0, component.commit.size() < 12
                                                             ? component.commit.size()
                                                             : 12));
    line += " 能力=" + std::string(to_string(component.capability));
    return line;
}

std::string storage_line(const ComponentInventory& component) {
    std::string entries;
    for (const ComponentStorageEntry& entry : component.storage_entries) {
        if (!entries.empty()) {
            entries += "、";
        }
        entries += entry.kind;
        if (!entry.path.empty()) {
            entries += "(" + entry.path + ")";
        }
    }
    if (entries.empty()) {
        entries = "未发现";
    }
    return component.folder_name + "：" + entries;
}

// The report is written out with the same shape for a tavern directory and for a
// fixture directory.
void append_inventory_report(const PluginCompatibilityReport& report, std::string* text) {    *text += "组件数量：" + std::to_string(report.components.size()) + "\n";
    for (const std::string& root : report.scanned_roots) {
        *text += "扫描位置：" + root + "\n";
    }
    for (const ComponentInventory& component : report.components) {
        *text += "- " + summary_line(component) + "\n";
        *text += "  清单=" + (component.manifest_path.empty() ? std::string("无")
                                                              : component.manifest_path) +
                 " 显示名=" +
                 (component.display_name.empty() ? std::string("未读取")
                                                 : component.display_name) +
                 " 分支=" + (component.branch.empty() ? std::string("未读取") : component.branch) +
                 " 入口=" +
                 (component.declared_js.empty() ? std::string("未声明") : component.declared_js) +
                 "\n";
        *text += "  存储入口" + std::string(" — ") + storage_line(component) + "\n";
        *text += "  结论：" + component.note + "\n";
    }
    for (const std::string& name : report.missing) {
        *text += "- 未找到：" + name + "\n";
    }
    if (!report.error.empty()) {
        *text += "错误：" + report.error + "\n";
    }
}

// The report is shown as it is, so missing information is named instead of being
// left blank.
std::string state_change_summary(const WorkspaceState& state) {    std::string text;
    if (!state.modified_files.empty()) {
        text += "已修改 " + std::to_string(state.modified_files.size()) + " 个受跟踪文件";
    }
    if (!state.untracked_files.empty()) {
        if (!text.empty()) {
            text += "，";
        }
        text += "未跟踪 " + std::to_string(state.untracked_files.size()) + " 个文件";
    }
    if (text.empty()) {
        return "工作区干净";
    }
    return text;
}

// Porcelain output quotes a path when it contains a byte outside the printable
// ASCII range, using the octal form Git writes by default. The report shows the
// real name, so the quoted form is decoded instead of being shown raw.
std::string decode_git_path_impl(const std::string& text) {
    if (text.size() < 2 || text.front() != '"' || text.back() != '"') {
        return text;
    }
    const std::string body = text.substr(1, text.size() - 2);
    std::string result;
    for (std::size_t index = 0; index < body.size(); ++index) {
        if (body[index] != '\\' || index + 1 >= body.size()) {
            result.push_back(body[index]);
            continue;
        }
        const char escape = body[index + 1];
        if (escape >= '0' && escape <= '7') {
            int value = 0;
            std::size_t digits = 0;
            while (digits < 3 && index + 1 + digits < body.size()) {
                const char digit = body[index + 1 + digits];
                if (digit < '0' || digit > '7') {
                    break;
                }
                value = value * 8 + (digit - '0');
                ++digits;
            }
            result.push_back(static_cast<char>(value));
            index += digits;
            continue;
        }
        switch (escape) {
            case 't':
                result.push_back('\t');
                break;
            case 'n':
                result.push_back('\n');
                break;
            case 'r':
                result.push_back('\r');
                break;
            case '"':
                result.push_back('"');
                break;
            case '\\':
                result.push_back('\\');
                break;
            default:
                result.push_back(escape);
                break;
        }
        ++index;
    }
    return result;
}

std::vector<std::string> parse_workspace_status(const std::string& output, WorkspaceState* state) {
    std::vector<std::string> header_lines;
    for (const std::string& line : split_lines(output)) {
        if (line.rfind("## ", 0) == 0) {
            header_lines.push_back(line.substr(3));
            continue;
        }
        if (line.size() < 3) {
            continue;
        }
        // Porcelain v1: two status columns, then one space, then the path.
        const char staged = line[0];
        const char worktree = line[1];
        const std::string path = decode_git_path_impl(line.substr(3));
        if (staged == '?' && worktree == '?') {
            state->untracked_files.push_back(path);
        } else {
            state->modified_files.push_back(path);
        }
    }
    return header_lines;
}

void apply_workspace_header(const std::string& header, WorkspaceState* state) {
    std::string text = header;
    if (text.rfind("No commits yet", 0) == 0) {
        state->branch = "未创建提交";
        return;
    }
    if (text.rfind("HEAD (no branch)", 0) == 0) {
        state->detached = true;
        state->branch.clear();
        const std::size_t bracket = text.find('[');
        if (bracket != std::string::npos) {
            state->head_commit = text.substr(bracket + 1, 12);
        }
        return;
    }
    const std::size_t dots = text.find("...");
    if (dots != std::string::npos) {
        state->branch = text.substr(0, dots);
        return;
    }
    state->branch = text;
}

InstallGitCheck git_check(std::string label, bool passed, std::string detail) {
    InstallGitCheck check;
    check.label = std::move(label);
    check.passed = passed;
    check.detail = std::move(detail);
    return check;
}

CommandResult run_command(const ToolInfo& git, const std::vector<std::string>& arguments,
                          const std::filesystem::path& working_directory,
                          const std::filesystem::path& git_home,
                          std::uint32_t timeout_ms = 120000) {
    Command command;
    command.executable = git.executable;
    command.arguments = arguments;
    command.working_directory = working_directory;
    command.environment = build_tool_environment({}, {}, {});
    // A dedicated configuration and template directory keeps the acceptance run
    // away from the user's global Git settings.
    command.environment.emplace_back("HOME", path_to_utf8(git_home));
    command.environment.emplace_back("XDG_CONFIG_HOME", path_to_utf8(git_home));
    command.environment.emplace_back("GIT_CONFIG_GLOBAL", path_to_utf8(git_home / ".gitconfig"));
    command.environment.emplace_back("GIT_CONFIG_NOSYSTEM", "1");
    command.environment.emplace_back("GIT_TEMPLATE_DIR", path_to_utf8(git_home / "templates"));
    command.environment.emplace_back("GIT_TERMINAL_PROMPT", "0");
    command.timeout_ms = timeout_ms;
    return run_command_capture(command);
}

bool write_text_file(const std::filesystem::path& file, const std::string& text) {
    std::error_code code;
    std::filesystem::create_directories(file.parent_path(), code);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream << text;
    return stream.good();
}

// A local repository used as a transfer source has to be written as a URL with
// forward slashes. A Windows path with backslashes inside `file:///` is accepted
// by clone but rejected again by the fetch that reads it back from the remote,
// so the acceptance run normalizes before it records the remote.
std::string file_url_of(const std::filesystem::path& directory) {
    std::string text = path_to_utf8(directory);
    std::replace(text.begin(), text.end(), '\\', '/');
    return "file:///" + text;
}


// Fills one component from its directory. `scope` is the scope its directory
// represents in the tavern layout.
ComponentInventory inspect_component_directory(const std::filesystem::path& directory,
                                               ComponentScope scope, const ToolInfo& git) {
    ComponentInventory component;
    component.present = true;
    component.scope = scope;
    component.folder_name = path_to_utf8(directory.filename());
    component.box_name = match_box(component.folder_name);

    const std::string manifest_name = manifest_relative_path(directory);
    if (!manifest_name.empty()) {
        component.manifest_path = manifest_name;
        std::string text;
        if (read_text_file(directory / manifest_name, &text)) {
            component.display_name = read_json_string_field(text, "display_name");
            component.manifest_version = read_json_string_field(text, "version");
            component.declared_js = read_json_string_field(text, "js");
        }
    } else if (std::filesystem::exists(directory / "package.json")) {
        // A server plugin names itself in package.json instead of a manifest.
        component.manifest_path = "package.json";
        std::string text;
        if (read_text_file(directory / "package.json", &text)) {
            component.display_name = read_json_string_field(text, "name");
            component.manifest_version = read_json_string_field(text, "version");
        }
    }

    read_component_git_state(directory, git, &component.commit, &component.branch);
    component.has_git = !component.commit.empty();

    probe_storage_entries(directory, &component);
    if (component.capability == ComponentCapability::kUnknown && component.has_git) {
        // A checkout without a readable manifest is code only: whole files can be
        // covered, per-field merging cannot be guaranteed.
        component.capability = ComponentCapability::kFileCoverageOnly;
    }
    component.note = component_note(component);
    return component;
}

void scan_directory_components(const std::filesystem::path& directory, ComponentScope scope,
                               const ToolInfo& git, PluginCompatibilityReport* report) {
    // `code` is avoided as a name: the MSVC headers declare a global with it and
    // the strict build treats the shadowing warning as an error.
    std::error_code scan_code;
    if (!std::filesystem::is_directory(directory, scan_code) || scan_code) {
        return;
    }
    const std::string root = path_to_utf8(directory);
    if (std::find(report->scanned_roots.begin(), report->scanned_roots.end(), root) ==
        report->scanned_roots.end()) {
        report->scanned_roots.push_back(root);
    }
    std::filesystem::directory_iterator iterator(
        directory, std::filesystem::directory_options::skip_permission_denied, scan_code);
    const std::filesystem::directory_iterator end;
    std::vector<std::filesystem::path> children;
    while (!scan_code && iterator != end) {
        std::error_code item_code;
        if (iterator->is_directory(item_code) && !item_code) {
            children.push_back(iterator->path());
        }
        iterator.increment(scan_code);
    }
    std::sort(children.begin(), children.end());
    for (const std::filesystem::path& child : children) {
        const std::string name = path_to_utf8(child.filename());
        if (name.empty() || name[0] == '.' || name == "node_modules") {
            continue;
        }
        if (scope == ComponentScope::kBuiltinGlobal && name == "third-party") {
            scan_directory_components(child, ComponentScope::kGlobalExtension, git, report);
            continue;
        }
        if (!std::filesystem::is_regular_file(child / "manifest.json") &&
            !(scope == ComponentScope::kServerPlugin &&
              std::filesystem::is_regular_file(child / "package.json"))) {
            continue;
        }
        report->components.push_back(inspect_component_directory(child, scope, git));
    }
}

}  // namespace

const char* to_string(InstallSource source) {
    switch (source) {
        case InstallSource::kOfficialGit:
            return "official_git";
        case InstallSource::kLauncherInstall:
            return "launcher_install";
        case InstallSource::kExistingDirectory:
            return "existing_directory";
    }
    return "unknown";
}

std::optional<InstallSource> parse_install_source(std::string_view text) {
    if (text == "official_git") {
        return InstallSource::kOfficialGit;
    }
    if (text == "launcher_install") {
        return InstallSource::kLauncherInstall;
    }
    if (text == "existing_directory") {
        return InstallSource::kExistingDirectory;
    }
    return std::nullopt;
}

const char* to_string(InstallStage stage) {
    for (const StageName& entry : kStages) {
        if (entry.stage == stage) {
            return entry.id;
        }
    }
    return "unknown";
}

std::vector<InstallStage> install_stage_order() {
    std::vector<InstallStage> stages;
    for (const StageName& entry : kStages) {
        stages.push_back(entry.stage);
    }
    return stages;
}

const char* to_string(InstallStepKind kind) {
    switch (kind) {
        case InstallStepKind::kInternal:
            return "internal";
        case InstallStepKind::kCommand:
            return "command";
    }
    return "unknown";
}

const char* to_string(ToolRequirement requirement) {
    switch (requirement) {
        case ToolRequirement::kRequired:
            return "required";
        case ToolRequirement::kOptional:
            return "optional";
    }
    return "unknown";
}

const InstallStep* InstallPlan::find(InstallStage stage) const {
    for (const InstallStep& step : steps) {
        if (step.stage == stage) {
            return &step;
        }
    }
    return nullptr;
}

std::vector<std::string> dependency_arguments(bool lock_file_present) {
    if (lock_file_present) {
        // A lock file describes an exact dependency set: install from it instead
        // of resolving versions again.
        return {"ci", "--no-audit", "--no-fund"};
    }
    return {"install", "--no-audit", "--no-fund"};
}

bool has_dependency_tree(const std::filesystem::path& instance_directory) {
    std::error_code code;
    return fs::is_directory(instance_directory / "node_modules", code) && !code;
}

bool has_package_lock(const std::filesystem::path& instance_directory) {
    std::error_code code;
    return fs::is_regular_file(instance_directory / "package-lock.json", code) && !code;
}

std::filesystem::path plan_backup_directory(const std::filesystem::path& instance_directory,
                                            std::string_view stamp) {
    return instance_directory.parent_path() / (".stsync-backup-" + std::string(stamp));
}

std::filesystem::path plan_staging_directory(const std::filesystem::path& instance_directory,
                                             std::string_view stamp) {
    return instance_directory.parent_path() / (".stsync-staging-" + std::string(stamp));
}

InstallTools locate_install_tools(const InstallRequest& request) {
    InstallTools tools;
    ToolQuery git_query;
    git_query.kind = ToolKind::kGit;
    tools.git = locate_tool(git_query);

    ToolQuery node_query;
    node_query.kind = ToolKind::kNode;
    node_query.bundled_roots = {request.instance_directory / ".stsync-tools"};
    tools.node = locate_tool(node_query);

    ToolQuery npm_query;
    npm_query.kind = ToolKind::kNpm;
    npm_query.bundled_roots = {request.instance_directory / ".stsync-tools"};
    tools.npm = locate_tool(npm_query);
    return tools;
}

TavernDetection detect_tavern_directory(const fs::path& selected_directory) {
    TavernDetection result;
    const auto valid = [](const fs::path& path) {
        std::error_code ec;
        return fs::is_regular_file(path / "server.js", ec) &&
               fs::is_regular_file(path / "package.json", ec);
    };
    const auto lower = [](std::string text) {
        for (char& c : text) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        }
        return text;
    };
    for (const auto& candidate : {selected_directory, selected_directory / "SillyTavern",
                                  selected_directory / "SillyTavern-Launcher" / "SillyTavern",
                                  selected_directory / "Launcher" / "SillyTavern"}) {
        if (valid(candidate)) {
            result.instance_directory = candidate;
            break;
        }
    }
    std::error_code code;
    if (result.instance_directory.empty()) {
        // Breadth-first scan up to 3 subdirectory levels so wrapper folders
        // (e.g. DataSpace/SillyTavern-Launcher/SillyTavern) are found while
        // keeping the user's selected folder as data_space_root.
        const auto should_skip = [&](const fs::path& dir) {
            const std::string name = lower(path_to_utf8(dir.filename()));
            return name.empty() || name[0] == '.' || name == "node_modules" ||
                   name == "backups" || name == "_sync-report" || name == "public" ||
                   name == "data" || name == "plugins" || name == "src" || name == "tests";
        };
        std::vector<fs::path> frontier{selected_directory};
        for (int depth = 1; depth <= 3 && result.instance_directory.empty() && !frontier.empty(); ++depth) {
            std::vector<fs::path> next_frontier;
            for (const fs::path& parent_dir : frontier) {
                std::error_code it_ec;
                fs::directory_iterator it(parent_dir, it_ec), end;
                for (; !it_ec && it != end; it.increment(it_ec)) {
                    std::error_code dir_ec;
                    if (!it->is_directory(dir_ec) || dir_ec) continue;
                    const fs::path child = it->path();
                    if (should_skip(child)) continue;
                    if (valid(child)) {
                        if (!result.instance_directory.empty()) return {};
                        result.instance_directory = child;
                    } else if (depth < 3) {
                        next_frontier.push_back(child);
                    }
                }
            }
            frontier = std::move(next_frontier);
        }
        if (result.instance_directory.empty()) return {};
    }
    result.valid = true;
    const auto parent = result.instance_directory.parent_path();
    fs::directory_iterator it(parent, code), end;
    for (; !code && it != end; it.increment(code)) {
        const auto name = lower(path_to_utf8(it->path().filename()));
        std::error_code ec;
        if ((name == "launcher.bat" || name == "menu.bat" ||
             name == "installer.bat" || name == "update.bat") && it->is_regular_file(ec)) {
            result.is_launcher_managed = true;
        }
        if (name == "bin" && it->is_directory(ec)) {
            fs::directory_iterator child(it->path(), ec);
            for (; !ec && child != end; child.increment(ec)) {
                if (lower(path_to_utf8(child->path().filename())) == "scripts" &&
                    child->is_directory(ec)) result.is_launcher_managed = true;
            }
        }
    }
    std::string config;
    if (read_text_file(parent / ".git" / "config", &config) &&
        lower(config).find("sillytavern-launcher") != std::string::npos) {
        result.is_launcher_managed = true;
    }
    if (result.is_launcher_managed) result.launcher_directory = parent;
    result.data_space_root = selected_directory != result.instance_directory
        ? selected_directory : parent;
    return result;
}

InstallPlan plan_install(const InstallRequest& request, const InstallTools& tools,
                         bool existing_repository, bool dependencies_present) {
    InstallPlan plan;
    plan.request = request;
    plan.tools = tools;

    const bool launcher_update = request.source == InstallSource::kLauncherInstall && existing_repository;
    const bool builtinMirror = request.mirror_url == kBuiltinGitMirror;
    const auto sourceMirror = builtinMirror ? builtin_git_mirror(request.repository_url)
                                           : std::optional<std::string>{};
    if (builtinMirror && !sourceMirror) {
        plan.blockers.push_back({"mirror", ToolRequirement::kRequired,
            "该仓库没有已核验的内置 Git 镜像，请明确选择官方源或自定义 Git 地址。"});
    }
    if ((!request.mirror_url.empty() && !builtinMirror) || !request.git_mirror_prefix.empty()) {
        plan.blockers.push_back({"legacy_mirror", ToolRequirement::kRequired,
            "旧任务的自填镜像地址仍保留；请在界面明确选择自定义 Git 地址或官方源后继续，不会当作内置镜像。"});
    }

    std::error_code code;
    const bool directory_exists = fs::is_directory(request.instance_directory, code) && !code;

    if (request.instance_directory.empty()) {
        plan.blockers.push_back({"instance_directory", ToolRequirement::kRequired,
                                 "尚未选择要安装或接管的目录。"});
    }
    if (request.instance_id.empty()) {
        plan.blockers.push_back(
            {"instance_id", ToolRequirement::kRequired, "实例身份为空，无法记录档案。"});
    }

    // Git is required only when a source has to be downloaded; Node and npm
    // decide whether the instance can run and be prepared right away, so a
    // takeover of an existing directory is still recordable without them.
    const bool needs_git = (request.source != InstallSource::kExistingDirectory || request.install_launcher);
#if defined(_WIN32)
    const bool can_prepare = request.prepare_missing_tools;
#else
    const bool can_prepare = false;
#endif
    if (needs_git && !tools.git.ok()) {
        plan.blockers.push_back({"git", can_prepare ? ToolRequirement::kOptional : ToolRequirement::kRequired,
                                 can_prepare ? "将准备缺少的 Git 组件。" : "未找到 Git，无法获取或对齐程序源码。"});
    }
    if (!tools.node.ok()) {
        plan.blockers.push_back({"node", ToolRequirement::kOptional,
                                 "未找到 Node.js，接管后可先记录档案，运行与依赖准备需要先准备"
                                 "该组件。"});
    }
    if (!tools.npm.ok()) {
        plan.blockers.push_back(
            {"npm", ToolRequirement::kOptional, "未找到 npm，依赖准备尚未可用。"});
    }

    // A takeover of an existing directory never downloads anything and does not
    // need Git; Node and npm determine whether the instance can run right away.
    plan.steps.push_back(internal_step(InstallStage::kDetectDirectory, "检测目录与权限", false));
    plan.steps.push_back(internal_step(InstallStage::kCheckTools, "核对运行组件与版本", false));

    if (request.source == InstallSource::kLauncherInstall || request.install_launcher) {
        if (launcher_update) {
            if (!request.launcher_directory.empty() &&
                fs::is_directory(request.launcher_directory / ".git", code)) {
                InstallStep launcher;
                launcher.stage = InstallStage::kFetchLauncher;
                launcher.kind = InstallStepKind::kCommand;
                launcher.title = "更新 ST-Launcher";
                launcher.executable = tools.git.executable;
                launcher.arguments = {"pull", "--ff-only"};
                launcher.working_directory = request.launcher_directory;
                launcher.environment = build_tool_environment(request.proxy, {}, {});
                launcher.resumable = true;
                launcher.destructive = false;
                plan.steps.push_back(std::move(launcher));
            }
        } else if (request.launcher_directory.empty() ||
            request.instance_directory.lexically_normal() !=
                (request.launcher_directory / "SillyTavern").lexically_normal()) {
            plan.blockers.push_back({"launcher_directory", ToolRequirement::kRequired,
                                     "Launcher 安装需要独立目录，酒馆位于其中的 SillyTavern 子目录。"});
        } else if (!fs::is_directory(request.launcher_directory / ".git", code)) {
            if (builtinMirror && !builtin_git_mirror(request.launcher_repository_url)) {
                plan.blockers.push_back({"launcher_mirror", ToolRequirement::kRequired,
                    "ST-Launcher 尚无通过仓库与引用核验的内置镜像；此任务未启动，请明确选择官方源。"});
            }
            InstallStep launcher;
            launcher.stage = InstallStage::kFetchLauncher;
            launcher.kind = InstallStepKind::kCommand;
            launcher.title = "获取官方 Launcher";
            launcher.executable = tools.git.executable;
            launcher.arguments = {"clone", "--progress", request.launcher_repository_url,
                                  path_to_utf8(request.launcher_directory)};
            launcher.working_directory = request.launcher_directory.parent_path();
            InstallRequest launcher_source = request;
            launcher_source.repository_url = request.launcher_repository_url;
            // A full ST mirror URL identifies that repository, not the Launcher.
            launcher_source.mirror_url.clear();
            launcher_source.git_mirror_prefix.clear();
            launcher.environment = git_mirror_environment(launcher_source);
            launcher.resumable = true;
            plan.steps.push_back(std::move(launcher));
        }
    }

    if (request.source == InstallSource::kOfficialGit ||
        request.source == InstallSource::kLauncherInstall) {
        InstallStep fetch;
        fetch.stage = InstallStage::kFetchSource;
        fetch.kind = InstallStepKind::kCommand;
        fetch.title = existing_repository ? "更新程序源码" : "获取程序源码";
        if (sourceMirror) fetch.title += "（Gitee 第三方镜像）";
        fetch.executable = tools.git.executable;
        fetch.working_directory = request.instance_directory.parent_path();
        fetch.environment = git_mirror_environment(request);
        fetch.resumable = true;
        fetch.destructive = true;
        if (existing_repository) {
            // An update runs inside the checkout itself: `git fetch` needs the
            // working tree that holds the `.git` directory, while a fresh clone
            // runs in the parent because it creates the instance directory.
            fetch.working_directory = request.instance_directory;
            fetch.arguments = {"fetch", "--tags", "--prune", "origin"};
            if (sourceMirror) {
                // Use an exact transport URL, not a prefix rewrite of whatever
                // origin might contain. Preserve origin's stored official URL.
                fetch.expected_origin_url = request.repository_url;
                fetch.arguments = {"fetch", "--tags", "--prune", *sourceMirror,
                                   "+refs/heads/*:refs/remotes/origin/*"};
            }
            if (launcher_update && !sourceMirror) {
                fetch.arguments = {"pull", "--rebase", "--autostash"};
                fetch.title = "通过 ST-Launcher 方式更新酒馆";
            }
            fetch.destructive = false;
        } else {
            fetch.arguments = {"clone", "--progress"};
            if (!request.branch.empty()) {
                fetch.arguments.push_back("--branch");
                fetch.arguments.push_back(request.branch);
            }
            fetch.arguments.push_back(request.repository_url);
            fetch.arguments.push_back(path_to_utf8(request.instance_directory));
        }
        plan.steps.push_back(std::move(fetch));

        if ((existing_repository || !request.target_commit.empty()) && (!launcher_update || sourceMirror)) {
            InstallStep checkout;
            checkout.stage = InstallStage::kCheckoutVersion;
            checkout.kind = InstallStepKind::kCommand;
            checkout.title = "对齐版本";
            checkout.executable = tools.git.executable;
            checkout.working_directory = request.instance_directory;
            checkout.environment = git_mirror_environment(request);
            checkout.resumable = true;
            // A fixed commit is deployed when the profile records one; otherwise
            // the branch head is aligned. The branch is taken from the remote
            // tracking ref: the local branch of the same name may be behind the
            // head that was just fetched, and checking it out would deploy the
            // old content without reporting a failure.
            checkout.arguments = {"checkout", "--detach", align_reference(request)};
            if (launcher_update) checkout.arguments = {"merge", "--ff-only", align_reference(request)};
            checkout.mirror_fast_forward_only = builtinMirror && existing_repository;
            plan.steps.push_back(std::move(checkout));
        }
    }

    InstallStep dependencies = internal_step(InstallStage::kPrepareDependencies, "安装依赖", true);
    if (tools.npm.ok()) {
        dependencies.kind = InstallStepKind::kCommand;
        dependencies.executable = tools.npm.executable;
        dependencies.working_directory = request.instance_directory;
        dependencies.arguments = dependency_arguments(has_package_lock(request.instance_directory));
#if defined(_WIN32)
        const auto npm_invocation = resolve_npm_invocation(tools.npm, tools.node, true);
        if (!npm_invocation.ok()) {
            plan.blockers.push_back({"npm", (!tools.node.ok() && can_prepare)
                ? ToolRequirement::kOptional : ToolRequirement::kRequired, npm_invocation.error});
            dependencies.kind = InstallStepKind::kInternal;
            dependencies.executable.clear();
        } else {
            dependencies.executable = npm_invocation.executable;
            dependencies.arguments.insert(dependencies.arguments.begin(),
                npm_invocation.prefix_arguments.begin(), npm_invocation.prefix_arguments.end());
        }
#endif
        dependencies.environment = build_tool_environment(request.proxy, request.npm_registry, {});
#if defined(_WIN32)
        if (tools.node.ok()) {
            dependencies.environment.emplace_back("PATH", path_to_utf8(tools.node.executable.parent_path()) +
                ";" + path_to_utf8(tools.git.executable.parent_path()) + ";" + environment_value("PATH"));
        }
#endif
        dependencies.timeout_ms = 1800000;
        dependencies.resumable = true;
        dependencies.destructive = true;
        if (dependencies_present && request.source == InstallSource::kExistingDirectory) {
            dependencies.title = "核对依赖";
            dependencies.arguments = {"ls", "--depth=0"};
#if defined(_WIN32)
            dependencies.arguments.insert(dependencies.arguments.begin(),
                npm_invocation.prefix_arguments.begin(), npm_invocation.prefix_arguments.end());
#endif
        }
    }
    plan.steps.push_back(std::move(dependencies));

    plan.steps.push_back(internal_step(InstallStage::kValidate, "校验入口与依赖", false));
    plan.steps.push_back(internal_step(InstallStage::kRecordProfile, "写入目录档案", false));

    if (!directory_exists && request.source == InstallSource::kExistingDirectory) {
        plan.blockers.push_back({"instance_directory", ToolRequirement::kRequired,
                                 "接管的目录不存在：" + path_to_utf8(request.instance_directory) + "。"});
    }
    return plan;
}

InstallStep plan_rev_parse(const InstallRequest& request, const ToolInfo& git) {
    InstallStep step;
    step.stage = InstallStage::kValidate;
    step.kind = InstallStepKind::kCommand;
    step.title = "读取当前提交";
    step.executable = git.executable;
    step.working_directory = request.instance_directory;
    step.arguments = {"rev-parse", "HEAD"};
    step.timeout_ms = 15000;
    step.resumable = true;
    return step;
}

std::vector<std::pair<std::string, std::string>> git_mirror_environment(
    const InstallRequest& request) {
    return git_mirror_environment_impl(request);
}

std::string align_reference(const InstallRequest& request) {
    if (!request.target_commit.empty()) {
        return request.target_commit;
    }
    const std::string branch = request.branch.empty() ? std::string("release") : request.branch;
    return "origin/" + branch;
}

std::string decode_git_path(const std::string& text) {
    return decode_git_path_impl(text);
}

InstallStep plan_workspace_state(const InstallRequest& request, const ToolInfo& git) {
    InstallStep step;
    // The stage is the one that aligns the checkout: the inspection belongs to it
    // and the runtime controller already handles that stage, so reading the state
    // introduces no stage the task controller would reject.
    step.stage = InstallStage::kCheckoutVersion;
    step.kind = InstallStepKind::kCommand;
    step.title = "核对工作区状态";
    step.executable = git.executable;
    step.working_directory = request.instance_directory;
    // The path form is left to Git: it writes an undecodable byte sequence as an
    // octal escape, and the report decodes it again.
    step.arguments = {"status", "--porcelain=v1", "--branch"};
    step.timeout_ms = 30000;
    // Reading the state changes nothing, so it can always be repeated.
    step.resumable = true;
    return step;
}

WorkspaceState inspect_git_workspace(const InstallRequest& request, const ToolInfo& git,
                                     const std::function<bool()>& cancelled) {
    WorkspaceState state;
    state.expected_branch = request.branch;
    state.expected_commit = request.target_commit;
    if (!git.ok()) {
        state.error = "未找到 Git，无法核对工作区状态。";
        return state;
    }
    const auto stopped = [&]() {
        if (!cancelled || !cancelled()) return false;
        state.inspected = false;
        state.error = "工作区检查已取消。";
        return true;
    };
    if (stopped()) return state;
    const CommandResult result = run_install_step(plan_workspace_state(request, git), cancelled);
    if (!result.ok()) {
        state.error = result.failure.empty() ? "读取工作区状态失败。" : result.failure;
        return state;
    }
    state.inspected = true;
    const std::vector<std::string> header = parse_workspace_status(result.standard_output, &state);
    if (!header.empty()) {
        apply_workspace_header(header.front(), &state);
    }
    // The status header is only a hint and lists an upstream in some states; the
    // branch itself is read from HEAD so a detached checkout is always reported
    // as detached.
    InstallStep branch_step = plan_rev_parse(request, git);
    branch_step.title = "读取当前分支";
    branch_step.arguments = {"symbolic-ref", "--quiet", "--short", "HEAD"};
    if (stopped()) return state;
    const CommandResult branch_result = run_install_step(branch_step, cancelled);
    if (stopped() || branch_result.cancelled) {
        state.inspected = false;
        state.error = "工作区检查已取消。";
        return state;
    }
    if (branch_result.ok()) {
        const std::string name = trim(first_output_line(branch_result));
        if (!name.empty()) {
            state.branch = name;
            state.detached = false;
        }
    } else {
        state.branch.clear();
        state.detached = true;
    }
    if (state.branch.empty() || state.head_commit.empty()) {
        if (stopped()) return state;
        const CommandResult head = run_install_step(plan_rev_parse(request, git), cancelled);
        if (stopped() || head.cancelled) {
            state.inspected = false;
            state.error = "工作区检查已取消。";
            return state;
        }
        if (head.ok()) {
            state.head_commit = trim(first_output_line(head));
        }
    }
    state.repository = true;
    return state;
}

std::string summarize_workspace_state(const WorkspaceState& state) {
    if (!state.error.empty()) {
        return "工作区状态未读取：" + state.error;
    }
    if (!state.inspected) {
        return "工作区状态尚未核对。";
    }
    std::string text = "当前分支 " + (state.branch.empty() ? std::string("（分离头指针）") : state.branch);
    if (!state.head_commit.empty()) {
        text += "，提交 " + state.head_commit;
    }
    text += "，";
    text += state_change_summary(state);
    if (state.branch_differs()) {
        text += "；与要对齐的分支 " + state.expected_branch + " 不一致";
    }
    if (state.risky_update()) {
        text += "；对齐版本会丢弃受跟踪文件的本地修改，执行前需要确认";
    } else if (state.has_local_changes()) {
        text += "；存在未跟踪内容，运行层会暂停版本对齐并要求先核对";
    }
    return text;
}

CommandResult run_install_step(const InstallStep& step, const std::function<bool()>& cancelled) {
    if (step.kind == InstallStepKind::kInternal) {
        CommandResult result;
        result.started = true;
        result.exit_code = 0;
        return result;
    }
    Command command;
    command.executable = step.executable;
    command.arguments = step.arguments;
    command.working_directory = step.working_directory;
    command.environment = step.environment;
    command.timeout_ms = step.timeout_ms;
    if (cancelled && cancelled()) {
        // The stage was reached and its work was abandoned before a program was
        // launched: that is a cancellation, not a stage that never ran.
        CommandResult result;
        result.started = true;
        result.exit_code = 0;
        result.cancelled = true;
        result.failure = "任务在开始执行前被取消。";
        return result;
    }
    command.cancelled = cancelled;
    if (!step.expected_origin_url.empty()) {
        Command inspect = command;
        inspect.arguments = {"config", "--local", "--get-all", "remote.origin.url"};
        inspect.timeout_ms = 30000;
        const CommandResult origin = run_command_capture(inspect);
        if (!origin.ok()) return origin;
        const std::string actual = trim(origin.standard_output);
        const auto expected = builtin_git_mirror(step.expected_origin_url);
        const auto found = builtin_git_mirror(actual);
        if (!expected || !found || *expected != *found) {
            CommandResult refused;
            refused.failure = "现有 origin 不是唯一匹配的官方仓库地址，未使用内置镜像或改变远端。请保留现场并明确选择来源。";
            return refused;
        }
    }
    if (step.mirror_fast_forward_only) {
        if (step.arguments.empty()) {
            CommandResult refused;
            refused.failure = "镜像对齐计划没有目标，未修改当前版本。";
            return refused;
        }
        Command ancestry = command;
        ancestry.arguments = {"merge-base", "--is-ancestor", "HEAD", step.arguments.back()};
        ancestry.timeout_ms = 30000;
        const CommandResult checked = run_command_capture(ancestry);
        if (checked.cancelled) return checked;
        if (!checked.ok()) {
            CommandResult refused;
            refused.failure = "镜像目标缺失、落后或与当前安装分叉，未检出或回退现有版本。请明确选择官方源，或等待镜像同步后重试。";
            return refused;
        }
    }
    return run_command_capture(command);
}

InstallGitVerificationReport run_install_git_verification(const std::filesystem::path& root,
                                                          const ToolInfo& git) {
    InstallGitVerificationReport report;
    report.root = path_to_utf8(root);
    const auto add = [&report](InstallGitCheck check) {
        if (check.passed) {
            ++report.passed;
        } else {
            ++report.failed;
        }
        report.checks.push_back(std::move(check));
    };

    if (!git.ok()) {
        add(git_check("Git 工具可用", false, "未定位到 Git，更新路径无法核验。"));
        return report;
    }
    std::error_code code;
    fs::create_directories(root, code);
    if (code) {
        add(git_check("专用核验目录可创建", false, "目录=" + path_to_utf8(root)));
        return report;
    }

    const fs::path git_home = root / "git-home";
    const fs::path source = root / "source";
    const fs::path bare = root / "origin.git";
    const fs::path instance = root / "instance";
    fs::create_directories(git_home / "templates", code);
    // A commit needs an identity; it is written into a dedicated HOME so the
    // run does not read or depend on the user's Git configuration.
    write_text_file(git_home / ".gitconfig",
                    "[user]\n\tname = ST-Sync Verification\n\temail = verify@stsync.invalid\n");

    fs::remove_all(source, code);
    fs::remove_all(bare, code);
    fs::remove_all(instance, code);
    fs::create_directories(source, code);

    const auto git_run = [&](const std::vector<std::string>& arguments,
                             const fs::path& directory) {
        return run_command(git, arguments, directory, git_home);
    };
    const auto run_plan_step = [&](const InstallPlan& plan, InstallStage stage) {
        const InstallStep* step = plan.find(stage);
        if (step == nullptr) {
            return CommandResult{};
        }
        return run_install_step(*step);
    };
    const auto detail_of = [](const CommandResult& result) {
        std::string text = "退出码=" + std::to_string(result.exit_code);
        if (!result.failure.empty()) {
            text += " 说明=" + result.failure;
        }
        const std::string output = trim(first_output_line(result));
        if (!output.empty()) {
            text += " 输出=" + output;
        }
        return text;
    };
    // The progress of a fetch is written to the error stream, so the reason of a
    // failure is taken from the last line that is not a progress update.
    const auto fetch_reason = [](const CommandResult& result) {
        const std::vector<std::string> lines = split_lines(result.standard_output);
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            const std::string line = trim(*it);
            if (!line.empty() && line.find('%') == std::string::npos) {
                return line;
            }
        }
        return std::string();
    };

    if (!git_run({"init", "-q", "-b", "main", path_to_utf8(source)}, git_home).ok()) {
        add(git_check("建立核验用 Git 仓库", false, "git init 未成功。"));
        return report;
    }
    // The test content is committed under ASCII names so the paths the run
    // compares are stable on every host. A path that Git has to quote is covered
    // by the checkout of the official repository, which carries Chinese file
    // names: the report decodes them back to the real name.
    write_text_file(source / "local-edit.txt", "第一版\n");
    git_run({"add", "-A"}, source);
    const CommandResult first_commit = git_run({"commit", "-q", "-m", "初始提交"}, source);
    add(git_check("建立核验用提交", first_commit.ok(), detail_of(first_commit)));
    if (!first_commit.ok()) {
        return report;
    }
    const CommandResult bare_clone =
        git_run({"clone", "-q", "--bare", path_to_utf8(source), path_to_utf8(bare)}, root);
    add(git_check("建立充当远端与镜像的 bare 仓库", bare_clone.ok(), detail_of(bare_clone)));
    if (!bare_clone.ok()) {
        return report;
    }
    // The bare repository acts as the remote of an update; its HEAD is aligned
    // with the branch the plan checks out.
    git_run({"--git-dir=" + path_to_utf8(bare), "symbolic-ref", "HEAD", "refs/heads/main"}, root);

    const std::string bare_url = file_url_of(bare);
    // The source repository needs the remote explicitly: pushing to a name that
    // does not exist fails, and the update would then have nothing new to fetch.
    const CommandResult remote_add =
        git_run({"remote", "add", "origin", bare_url}, source);
    add(git_check("核验用仓库已关联远端", remote_add.ok(), detail_of(remote_add)));
    if (!remote_add.ok()) {
        return report;
    }
    InstallRequest request;
    request.source = InstallSource::kOfficialGit;
    request.instance_id = "dg7-git-verification";
    request.instance_directory = instance;
    request.data_space_root = root;
    request.repository_url = bare_url;
    request.branch = "main";

    InstallTools tools;
    tools.git = git;

    // 1. A fresh install must record the file URL and fetch it through the
    // plan's own environment, which carries the local identity Git needs.
    const InstallPlan fresh = plan_install(request, tools, false, false);
    const CommandResult cloned = run_plan_step(fresh, InstallStage::kFetchSource);
    add(git_check("新建检出：file 远端在计划环境中可用", cloned.ok(), detail_of(cloned)));
    if (!cloned.ok()) {
        return report;
    }
    const std::string cloned_remote =
        trim(first_output_line(git_run({"remote", "get-url", "origin"}, instance)));
    add(git_check("新建检出的远端身份正确", cloned_remote == bare_url,
                  "远端=" + cloned_remote + " 期望=" + bare_url));

    // 2. The branch head advances: the update path must land on the new head.
    write_text_file(source / "local-edit.txt", "第一版\n第二版\n");
    git_run({"add", "-A"}, source);
    const CommandResult second_commit = git_run({"commit", "-q", "-m", "第二版"}, source);
    const CommandResult second_push = git_run({"push", "-q", "origin", "main"}, source);
    add(git_check("远端分支头前进", second_commit.ok() && second_push.ok(),
                  detail_of(second_commit) + " push=" + std::to_string(second_push.exit_code) +
                      " " + fetch_reason(second_push)));
    if (!second_push.ok()) {
        return report;
    }
    const std::string second_sha =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, source)));

    const InstallPlan update = plan_install(request, tools, true, true);
    const CommandResult updated_first = run_plan_step(update, InstallStage::kFetchSource);
    const CommandResult updated_checkout = run_plan_step(update, InstallStage::kCheckoutVersion);
    const std::string instance_head =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, instance)));
    add(git_check("更新已有检出：分支头前进后对齐到新头",
                  updated_first.ok() && updated_checkout.ok() && instance_head == second_sha,
                  "fetch=" + std::to_string(updated_first.exit_code) + " checkout=" +
                      std::to_string(updated_checkout.exit_code) + " 提交=" + instance_head +
                      " 期望=" + second_sha + " fetch 说明=" + fetch_reason(updated_first) +
                      " checkout 说明=" + fetch_reason(updated_checkout)));

    // 3. A fixed commit is deployed instead of the branch head.
    write_text_file(source / "local-edit.txt", "第一版\n第二版\n第三版\n");
    git_run({"add", "-A"}, source);
    const CommandResult third_commit = git_run({"commit", "-q", "-m", "第三版"}, source);
    const std::string third_sha =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, source)));
    write_text_file(source / "local-edit.txt", "第一版\n第二版\n第三版\n第四版\n");
    git_run({"add", "-A"}, source);
    git_run({"commit", "-q", "-m", "第四版"}, source);
    const std::string fourth_sha =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, source)));
    git_run({"push", "-q", "origin", "main"}, source);
    add(git_check("远端准备固定提交与更新的分支头",
                  third_commit.ok() && fourth_sha != third_sha,
                  "固定=" + third_sha + " 分支头=" + fourth_sha));

    InstallRequest pinned = request;
    pinned.target_commit = third_sha;
    const InstallPlan pin_plan = plan_install(pinned, tools, true, true);
    run_plan_step(pin_plan, InstallStage::kFetchSource);
    const CommandResult pinned_checkout = run_plan_step(pin_plan, InstallStage::kCheckoutVersion);
    const std::string pinned_head =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, instance)));
    add(git_check("更新已有检出：指定目标提交时检出该提交",
                  pinned_checkout.ok() && pinned_head == third_sha,
                  "提交=" + pinned_head + " 期望=" + third_sha));

    // 4. Local changes are reported before the update replaces them: the
    // alignment discards tracked modifications, so they are a data risk that has
    // to be confirmed instead of being silently overwritten.
    write_text_file(instance / "local-edit.txt", "本地修改\n");
    write_text_file(instance / "local-new-file.txt", "未跟踪内容\n");
    const InstallPlan risky = plan_install(pinned, tools, true, true);
    const CommandResult risky_fetch = run_plan_step(risky, InstallStage::kFetchSource);
    const WorkspaceState local_state = inspect_git_workspace(pinned, git);
    const bool tracked_reported =
        std::find(local_state.modified_files.begin(), local_state.modified_files.end(),
                  "local-edit.txt") != local_state.modified_files.end();
    const bool untracked_reported =
        std::find(local_state.untracked_files.begin(), local_state.untracked_files.end(),
                  "local-new-file.txt") != local_state.untracked_files.end();
    add(git_check("更新已有检出：本地修改与未跟踪文件被显式报告",
                  risky_fetch.ok() && local_state.inspected && tracked_reported &&
                      untracked_reported,
                  summarize_workspace_state(local_state) + " fetch=" +
                      std::to_string(risky_fetch.exit_code) + " 受跟踪=" +
                      (local_state.modified_files.empty() ? std::string("-")
                                                          : local_state.modified_files.front()) +
                      " 未跟踪=" +
                      (local_state.untracked_files.empty()
                           ? std::string("-")
                           : local_state.untracked_files.front()) +
                      " 核验=" + std::to_string(tracked_reported) + "/" +
                      std::to_string(untracked_reported) + " 原始=" + [&local_state] {
                          std::string hex;
                          for (const std::string& name : local_state.modified_files) {
                              for (const unsigned char byte : name) {
                                  char buffer[4] = {};
                                  std::snprintf(buffer, sizeof(buffer), "%02X", byte);
                                  hex += buffer;
                              }
                              hex += "|";
                          }
                          return hex.empty() ? std::string("-") : hex;
                      }()));
    add(git_check("更新已有检出：丢弃本地修改前需要确认", local_state.risky_update(),
                  "风险=" + std::string(local_state.risky_update() ? "已标记" : "未标记")));

    // 5. A branch difference between the checkout and the request is reported as
    // such instead of being silently aligned.
    const std::string source_dev_sha = [&] {
        git_run({"checkout", "-q", "-b", "dev"}, source);
        write_text_file(source / "dev.txt", "dev\n");
        git_run({"add", "-A"}, source);
        git_run({"commit", "-q", "-m", "dev 分支"}, source);
        const std::string sha = trim(first_output_line(git_run({"rev-parse", "HEAD"}, source)));
        git_run({"push", "-q", "origin", "dev"}, source);
        git_run({"checkout", "-q", "main"}, source);
        return sha;
    }();
    // A remote-tracking ref is created explicitly: `FETCH_HEAD` alone does not
    // give `checkout -b` a branch to start from.
    const CommandResult dev_fetch =
        git_run({"fetch", "-q", "origin", "dev:refs/remotes/origin/dev"}, instance);
    // The dirty-tree assertions above are complete. Reset only this dedicated
    // fixture so that the dev checkout cannot be blocked by local-edit.txt.
    const CommandResult dev_switch =
        git_run({"checkout", "--force", "-q", "-B", "dev", "origin/dev"}, instance);
    // The comparison uses a request that aligns to the branch, because a request
    // with a fixed commit checks out a commit and has no branch to compare.
    InstallRequest branch_request = request;
    const WorkspaceState dev_state = inspect_git_workspace(branch_request, git);
    add(git_check("更新已有检出：分支不一致被显式报告",
                  dev_fetch.ok() && dev_switch.ok() && dev_state.inspected &&
                      dev_state.branch == "dev" && !dev_state.detached &&
                      !source_dev_sha.empty() && dev_state.branch_differs() &&
                      summarize_workspace_state(dev_state).find("不一致") != std::string::npos,
                  summarize_workspace_state(dev_state) + " fetch=" +
                      std::to_string(dev_fetch.exit_code) + " checkout=" +
                      std::to_string(dev_switch.exit_code) + " " + dev_switch.standard_error));
    // The alignment uses the remote tracking ref, so the local `dev` branch that
    // is behind the fetched head is not what gets deployed.
    const InstallPlan dev_align = plan_install(branch_request, tools, true, true);
    add(git_check("更新已有检出：分支对齐使用远端跟踪引用",
                  align_reference(branch_request) == "origin/main",
                  "对齐引用=" + align_reference(branch_request)));
    const CommandResult dev_checkout = run_plan_step(dev_align, InstallStage::kCheckoutVersion);
    const std::string aligned_head =
        trim(first_output_line(git_run({"rev-parse", "HEAD"}, instance)));
    const std::string main_head =
        trim(first_output_line(git_run({"rev-parse", "origin/main"}, instance)));
    add(git_check("更新已有检出：分支对齐后落在远端分支头",
                  dev_checkout.ok() && !aligned_head.empty() && aligned_head == main_head,
                  "提交=" + aligned_head + " origin/main=" + main_head));

    // 6. Preset policy checks are deliberately offline: no provider clone is
    // claimed by this local verification, and custom remotes are not rewritten.
    InstallRequest preset = request;
    preset.repository_url = "https://github.com/SillyTavern/SillyTavern";
    preset.mirror_url = std::string(kBuiltinGitMirror);
    const InstallPlan presetClone = plan_install(preset, tools, false, false);
    const auto* cloneStep = presetClone.find(InstallStage::kFetchSource);
    add(git_check("内置镜像：仅精确官方仓库匹配",
        builtin_git_mirror(preset.repository_url).has_value() &&
        !builtin_git_mirror(preset.repository_url + "-extension").has_value() &&
        !builtin_git_mirror("https://github.com/SillyTavern/SillyTavern-Launcher").has_value(),
        "仅核对解析表；没有下载镜像内容。"));
    add(git_check("内置镜像：clone 保留官方远端参数",
        cloneStep && std::find(cloneStep->arguments.begin(), cloneStep->arguments.end(),
                               preset.repository_url) != cloneStep->arguments.end(),
        "传输改写仅在该子进程环境中，未写入任何全局配置。"));
    const InstallPlan presetUpdate = plan_install(preset, tools, true, true);
    const auto* updateStep = presetUpdate.find(InstallStage::kFetchSource);
    add(git_check("内置镜像：更新绑定官方 origin 并使用精确传输地址",
        updateStep && updateStep->expected_origin_url == preset.repository_url &&
        std::find(updateStep->arguments.begin(), updateStep->arguments.end(),
                  "https://gitee.com/mirrors/sillytavern.git") != updateStep->arguments.end(),
        "仅核对计划，未执行镜像 fetch。"));
    const auto* checkoutStep = presetUpdate.find(InstallStage::kCheckoutVersion);
    add(git_check("内置镜像：旧检出只允许向前对齐",
        checkoutStep && checkoutStep->mirror_fast_forward_only,
        "执行时要求当前 HEAD 是目标祖先；缺失、落后或分叉均阻止检出。"));
    InstallRequest legacyMirror = preset;
    legacyMirror.mirror_url = bare_url;
    add(git_check("旧自填镜像不冒充内置预设",
        !plan_install(legacyMirror, tools, false, false).ok(),
        "必须由使用者明确选择自定义或官方来源。"));
    return report;
}

const char* to_string(ComponentScope scope) {
    switch (scope) {
        case ComponentScope::kBuiltinGlobal:
            return "builtin_global";
        case ComponentScope::kGlobalExtension:
            return "global_extension";
        case ComponentScope::kUserExtension:
            return "user_extension";
        case ComponentScope::kServerPlugin:
            return "server_plugin";
    }
    return "unknown";
}

const char* to_string(ComponentCapability capability) {
    switch (capability) {
        case ComponentCapability::kSupported:
            return "supported";
        case ComponentCapability::kFileCoverageOnly:
            return "file_coverage_only";
        case ComponentCapability::kAdaptationRequired:
            return "adaptation_required";
        case ComponentCapability::kUnknown:
            return "unknown";
    }
    return "unknown";
}

std::vector<ComponentBox> component_boxes() { return component_boxes_impl(); }

void read_component_git_state(const std::filesystem::path& component_directory, const ToolInfo& git,
                              std::string* commit, std::string* branch) {
    if (commit == nullptr || branch == nullptr) {
        return;
    }
    commit->clear();
    branch->clear();

    // The Git directory is read directly when it carries a packed or loose HEAD:
    // this works for a checkout whose files were copied, including the ones the
    // sample repositories are kept in.
    std::error_code code;
    const std::filesystem::path dot_git = component_directory / ".git";
    const bool git_directory = std::filesystem::is_directory(dot_git, code) && !code;
    const bool git_file = std::filesystem::is_regular_file(dot_git, code) && !code;
    if (!git_directory && !git_file) return;
    if (git_directory) {
        std::string head;
        if (read_text_file(dot_git / "HEAD", &head)) {
            std::string reference;
            for (const std::string& line : split_lines(head)) {
                reference += line;
            }
            const std::string prefix = "ref: ";
            if (reference.rfind(prefix, 0) == 0) {
                const std::string ref = reference.substr(prefix.size());
                *branch = ref.rfind("refs/heads/", 0) == 0 ? ref.substr(11) : ref;
                std::string sha;
                if (read_text_file(dot_git / path_from_utf8(ref), &sha)) {
                    for (const std::string& line : split_lines(sha)) {
                        *commit += line;
                    }
                }
            } else {
                *commit = reference;
            }
        }
    } else if (git_file) {
        // A worktree or submodule keeps a "gitdir: <path>" pointer.
        std::string text;
        if (read_text_file(dot_git, &text)) {
            for (const std::string& line : split_lines(text)) {
                const std::string prefix = "gitdir:";
                if (line.rfind(prefix, 0) == 0) {
                    std::string target = line.substr(prefix.size());
                    while (!target.empty() && (target.front() == ' ' || target.front() == '\t')) {
                        target.erase(target.begin());
                    }
                    std::string resolved_commit;
                    std::string resolved_branch;
                    read_component_git_state(path_from_utf8(target), git, &resolved_commit,
                                             &resolved_branch);
                    *commit = resolved_commit;
                    *branch = resolved_branch;
                }
            }
        }
    }

    if (!commit->empty()) {
        return;
    }
    if (!git.ok()) {
        return;
    }
    Command command;
    command.executable = git.executable;
    command.arguments = {"rev-parse", "HEAD"};
    command.working_directory = component_directory;
    command.timeout_ms = 15000;
    command.environment = build_tool_environment({}, {}, {});
    command.environment.emplace_back("GIT_TERMINAL_PROMPT", "0");
    const CommandResult result = run_command_capture(command);
    if (result.ok()) {
        *commit = first_output_line(result);
    }
    Command branch_command;
    branch_command.executable = git.executable;
    branch_command.arguments = {"rev-parse", "--abbrev-ref", "HEAD"};
    branch_command.working_directory = component_directory;
    branch_command.timeout_ms = 15000;
    branch_command.environment = build_tool_environment({}, {}, {});
    branch_command.environment.emplace_back("GIT_TERMINAL_PROMPT", "0");
    const CommandResult branch_result = run_command_capture(branch_command);
    if (branch_result.ok()) {
        *branch = first_output_line(branch_result);
    }
}

PluginCompatibilityReport scan_component_fixtures(const std::filesystem::path& fixture_directory,
                                                   ComponentScope scope) {
    PluginCompatibilityReport report;
    if (fixture_directory.empty()) {
        report.error = "尚未指定组件目录。";
        return report;
    }
    const ToolInfo git = locate_tool(ToolQuery{});
    scan_directory_components(fixture_directory, scope, git, &report);
    if (report.components.empty()) {
        report.error = "组件目录中没有可识别的组件：" + path_to_utf8(fixture_directory) + "。";
    }
    return report;
}

PluginCompatibilityReport scan_component_inventory(const std::filesystem::path& tavern_directory) {    PluginCompatibilityReport report;
    if (tavern_directory.empty()) {
        report.error = "尚未指定酒馆目录。";
        return report;
    }
    std::error_code code;
    if (!std::filesystem::is_directory(tavern_directory, code) || code) {
        report.error = "酒馆目录不存在或不可读：" + path_to_utf8(tavern_directory) + "。";
        return report;
    }
    const ToolInfo git = locate_tool(ToolQuery{});

    // The built-in extensions come first so a third party component of the same
    // folder name is reported after the one shipped with the program, which is
    // the precedence the tavern loader uses for its user directory.
    scan_directory_components(tavern_directory / "public" / "scripts" / "extensions",
                              ComponentScope::kBuiltinGlobal, git, &report);
    std::error_code scan_code;
    const std::filesystem::path user_root = tavern_directory / "data";
    std::filesystem::directory_iterator iterator(
        user_root, std::filesystem::directory_options::skip_permission_denied, scan_code);
    const std::filesystem::directory_iterator end;
    std::vector<std::filesystem::path> user_directories;
    while (!scan_code && iterator != end) {
        std::error_code item_code;
        if (iterator->is_directory(item_code) && !item_code) {
            user_directories.push_back(iterator->path());
        }
        iterator.increment(scan_code);
    }
    std::sort(user_directories.begin(), user_directories.end());
    for (const std::filesystem::path& user : user_directories) {
        scan_directory_components(user / "extensions", ComponentScope::kUserExtension, git, &report);
    }
    scan_directory_components(tavern_directory / "plugins", ComponentScope::kServerPlugin, git,
                              &report);

    // The documented samples that are not installed are named as missing instead
    // of being silently absent from the record.
    for (const ComponentBox& box : component_boxes_impl()) {
        const bool found = std::any_of(report.components.begin(), report.components.end(),
                                       [&box](const ComponentInventory& component) {
                                           return component.box_name == box.name;
                                       });
        if (!found) {
            report.missing.push_back(box.name + "（" + box.folder + "）");
        }
    }
    return report;
}

std::string plugin_inventory_text(const PluginCompatibilityReport& report) {
    std::string text;
    append_inventory_report(report, &text);
    return text;
}

std::string environment_value(const char* name) {
    if (name == nullptr) {
        return {};
    }
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

}  // namespace stsync::desktop
