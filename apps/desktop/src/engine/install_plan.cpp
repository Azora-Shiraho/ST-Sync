#include "engine/install_plan.hpp"

#include <algorithm>
#include <system_error>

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
    {InstallStage::kFetchSource, "fetch_source", "获取程序源码"},
    {InstallStage::kCheckoutVersion, "checkout_version", "对齐版本"},
    {InstallStage::kPrepareDependencies, "prepare_dependencies", "安装依赖"},
    {InstallStage::kValidate, "validate", "校验与记录"},
    {InstallStage::kRecordProfile, "record_profile", "写入目录档案"},
};

// Environment that points git at a mirror without losing the official repository
// identity: the recorded remote stays official, only the transfer is rewritten.
std::vector<std::pair<std::string, std::string>> git_mirror_environment(const InstallRequest& request) {
    std::vector<std::pair<std::string, std::string>> environment =
        build_tool_environment(request.proxy, {}, request.git_mirror_prefix);
    if (!request.git_mirror_prefix.empty()) {
        environment.emplace_back("GIT_CONFIG_COUNT", "1");
        environment.emplace_back("GIT_CONFIG_KEY_0",
                                 "url." + request.git_mirror_prefix + ".insteadOf");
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

InstallPlan plan_install(const InstallRequest& request, const InstallTools& tools,
                         bool existing_repository, bool dependencies_present) {
    InstallPlan plan;
    plan.request = request;
    plan.tools = tools;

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
    const bool needs_git = request.source != InstallSource::kExistingDirectory;
    if (needs_git && !tools.git.ok()) {
        plan.blockers.push_back({"git", ToolRequirement::kRequired,
                                 "未找到 Git，无法获取或对齐程序源码。"});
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

    if (request.source == InstallSource::kOfficialGit ||
        request.source == InstallSource::kLauncherInstall) {
        InstallStep fetch;
        fetch.stage = InstallStage::kFetchSource;
        fetch.kind = InstallStepKind::kCommand;
        fetch.title = existing_repository ? "更新程序源码" : "获取程序源码";
        fetch.executable = tools.git.executable;
        fetch.working_directory = request.instance_directory.parent_path();
        fetch.environment = git_mirror_environment(request);
        fetch.resumable = true;
        fetch.destructive = true;
        if (existing_repository) {
            fetch.arguments = {"fetch", "--tags", "--prune", "origin"};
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

        if (existing_repository) {
            InstallStep checkout;
            checkout.stage = InstallStage::kCheckoutVersion;
            checkout.kind = InstallStepKind::kCommand;
            checkout.title = "对齐版本";
            checkout.executable = tools.git.executable;
            checkout.working_directory = request.instance_directory;
            checkout.environment = git_mirror_environment(request);
            checkout.resumable = true;
            // A fixed commit is deployed when the profile records one; otherwise
            // the configured branch is advanced.
            checkout.arguments = {"checkout", "--force"};
            checkout.arguments.push_back(request.target_commit.empty()
                                             ? (request.branch.empty() ? "release" : request.branch)
                                             : request.target_commit);
            plan.steps.push_back(std::move(checkout));
        }
    }

    InstallStep dependencies = internal_step(InstallStage::kPrepareDependencies, "安装依赖", true);
    if (tools.npm.ok()) {
        dependencies.kind = InstallStepKind::kCommand;
        dependencies.executable = tools.npm.executable;
        dependencies.working_directory = request.instance_directory;
        dependencies.arguments = dependency_arguments(has_package_lock(request.instance_directory));
        dependencies.environment = build_tool_environment(request.proxy, request.npm_registry, {});
        dependencies.timeout_ms = 1800000;
        dependencies.resumable = true;
        dependencies.destructive = true;
        if (dependencies_present) {
            dependencies.title = "核对依赖";
            dependencies.arguments.insert(dependencies.arguments.begin(), "ls");
            dependencies.arguments.push_back("--depth=0");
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
    return run_command_capture(command);
}

}  // namespace stsync::desktop
