#include "app/install_verification.hpp"

#include <QElapsedTimer>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <thread>

#include "engine/directory_scan.hpp"
#include "engine/install_plan.hpp"
#include "engine/profile.hpp"
#include "engine/toolchain.hpp"
#include "runtime/install_controller.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

struct Recorder {
    InstallVerificationReport report;

    void check(bool condition, const QString& label, const QString& detail = QString()) {
        if (condition) {
            ++report.passed;
            report.lines.push_back(QStringLiteral("[通过] %1%2").arg(
                label, detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(detail)));
        } else {
            ++report.failed;
            report.lines.push_back(QStringLiteral("[失败] %1%2").arg(
                label, detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(detail)));
        }
    }
};

QString text_from_utf8(const std::string& text) {
    return QString::fromUtf8(text.data(), static_cast<int>(text.size()));
}

bool has_extension(const std::filesystem::path& file, const char* extension) {
    const std::string text = path_to_utf8(file);
    const std::size_t length = std::char_traits<char>::length(extension);
    return text.size() >= length &&
           text.compare(text.size() - length, length, extension) == 0;
}

// A tiny package that installs in seconds: it proves the package manager, the
// registry setting and the environment the install uses, without pulling the
// dependency tree of the whole application.
void write_probe_package(const std::filesystem::path& directory) {
    std::error_code code;
    std::filesystem::create_directories(directory, code);
    std::ofstream manifest(directory / "package.json", std::ios::binary | std::ios::trunc);
    manifest << "{\n"
                "  \"name\": \"stsync-install-probe\",\n"
                "  \"version\": \"1.0.0\",\n"
                "  \"private\": true,\n"
                "  \"dependencies\": { \"is-number\": \"7.0.0\" }\n"
                "}\n";
}

std::string read_first_version(const std::filesystem::path& file) {
    std::string name;
    std::string version;
    if (read_package_manifest(file, &name, &version)) {
        return version;
    }
    return {};
}

}  // namespace

QString InstallVerificationReport::toText() const {
    QString text;
    for (const QString& line : lines) {
        text += line;
        text += QLatin1Char('\n');
    }
    text += QStringLiteral("\n合计：通过 %1 项，失败 %2 项\n").arg(passed).arg(failed);
    return text;
}

InstallVerificationReport runInstallVerification(const InstallVerificationOptions& options) {
    Recorder recorder;

    std::error_code code;
    std::filesystem::create_directories(options.root, code);
    if (code) {
        recorder.check(false, QStringLiteral("专用验收目录可创建"),
                       QStringLiteral("目录=%1").arg(text_from_utf8(path_to_utf8(options.root))));
        return recorder.report;
    }

    const std::filesystem::path instance_directory = options.root / "SillyTavern";
    const std::filesystem::path probe_directory = options.root / "npm-probe";
    const std::filesystem::path log_file = options.root / "install-verification.log";

    // 1. Tools: the plan depends on git, node and npm being locatable, and npm
    // must be a program the process layer can actually start.
    InstallRequest request;
    request.source = InstallSource::kOfficialGit;
    request.instance_id = "dg7-install-verification";
    request.instance_directory = instance_directory;
    request.data_space_root = options.root;
    request.repository_url = options.repository_url;
    request.mirror_url = options.mirror_url;
    request.branch = options.branch;
    request.npm_registry = options.npm_registry;

    const InstallTools tools = locate_install_tools(request);
    const bool npm_startable = tools.npm.ok() &&
                               (has_extension(tools.npm.executable, ".cmd") ||
                                has_extension(tools.npm.executable, ".exe") ||
                                tools.npm.executable.extension().empty());
    recorder.check(tools.git.ok() && tools.node.ok() && npm_startable,
                   QStringLiteral("定位安装工具：Git、Node 与可启动的 npm"),
                   QStringLiteral("git=%1 node=%2 npm=%3")
                       .arg(text_from_utf8(path_to_utf8(tools.git.executable)))
                       .arg(text_from_utf8(path_to_utf8(tools.node.executable)))
                       .arg(text_from_utf8(path_to_utf8(tools.npm.executable))));

    // A tool that is missing must become a blocker, not a failed command.
    InstallTools empty_tools;
    InstallRequest blocked_request = request;
    blocked_request.instance_directory = options.root / "blocked-instance";
    const InstallPlan blocked = plan_install(blocked_request, empty_tools, false, false);
    const bool git_required =
        std::any_of(blocked.blockers.begin(), blocked.blockers.end(),
                    [](const InstallBlocker& blocker) {
                        return blocker.tool == "git" &&
                               blocker.requirement == ToolRequirement::kRequired;
                    });
    const bool node_optional =
        std::any_of(blocked.blockers.begin(), blocked.blockers.end(),
                    [](const InstallBlocker& blocker) {
                        return blocker.tool == "node" &&
                               blocker.requirement == ToolRequirement::kOptional;
                    });
    recorder.check(!blocked.ok() && git_required && node_optional,
                   QStringLiteral("缺少工具时按阻塞项报告：Git 必填、Node 记为限制项"),
                   QStringLiteral("可执行=%1 阻塞项=%2").arg(blocked.ok()).arg(blocked.blockers.size()));

    // 2. Plan: a fresh install fetches the source, aligns the version, prepares
    // dependencies and validates, in that order.
    const InstallPlan plan = plan_install(request, tools, false, false);
    const std::vector<InstallStage> stage_order = install_stage_order();
    std::size_t previous = 0;
    bool ordered = true;
    for (const InstallStep& step : plan.steps) {
        const auto position = std::find(stage_order.begin(), stage_order.end(), step.stage) -
                              stage_order.begin();
        if (position < static_cast<std::ptrdiff_t>(previous)) {
            ordered = false;
        }
        previous = static_cast<std::size_t>(position);
    }
    recorder.check(plan.ok() && ordered &&
                       plan.find(InstallStage::kFetchSource) != nullptr &&
                       plan.find(InstallStage::kPrepareDependencies) != nullptr,
                   QStringLiteral("安装计划：获取源码、对齐版本、准备依赖、校验按序生成"),
                   QStringLiteral("步骤=%1 阻塞项=%2 顺序正确=%3").arg(plan.steps.size())
                       .arg(plan.blockers.size())
                       .arg(ordered));

    // A takeover of an existing directory must not fetch anything.
    InstallRequest takeover = request;
    takeover.source = InstallSource::kExistingDirectory;
    takeover.instance_directory = options.root;
    const InstallPlan takeover_plan = plan_install(takeover, tools, true, true);
    recorder.check(takeover_plan.find(InstallStage::kFetchSource) == nullptr,
                   QStringLiteral("接管已有目录的计划不包含下载步骤"),
                   QStringLiteral("步骤=%1").arg(takeover_plan.steps.size()));

    // 3. The checkout itself: the plan's fetch step is run through the same
    // runner the install controller uses, including the mirror setting.
    std::filesystem::remove_all(instance_directory, code);
    const InstallStep* fetch = plan.find(InstallStage::kFetchSource);
    if (fetch != nullptr) {
        QElapsedTimer timer;
        timer.start();
        const CommandResult checkout = run_install_step(*fetch);
        recorder.check(checkout.ok(),
                       QStringLiteral("执行获取步骤：真实检出官方源码"),
                       QStringLiteral("退出码=%1 耗时=%2ms 输出尾=%3")
                           .arg(checkout.exit_code)
                           .arg(timer.elapsed())
                           .arg(text_from_utf8(checkout.standard_output.substr(
                               checkout.standard_output.size() > 160
                                   ? checkout.standard_output.size() - 160
                                   : 0))));

        const std::filesystem::path manifest = instance_directory / "package.json";
        const std::string version = read_first_version(manifest);
        const bool entry_exists = std::filesystem::exists(instance_directory / "server.js");
        recorder.check(entry_exists && !version.empty(),
                       QStringLiteral("检出的实例可被识别：入口与软件包声明就位"),
                       QStringLiteral("server.js=%1 版本=%2")
                           .arg(entry_exists)
                           .arg(text_from_utf8(version)));

        // 4. The recorded commit is the version identity the profile keeps.
        const InstallStep rev = plan_rev_parse(request, tools.git);
        const CommandResult commit = run_install_step(rev);
        const std::string commit_text = [&commit] {
            std::string text = commit.standard_output;
            while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
                text.pop_back();
            }
            return text;
        }();
        recorder.check(commit.ok() && commit_text.size() >= 7,
                       QStringLiteral("读取版本身份：源码提交可核验"),
                       QStringLiteral("提交=%1 退出码=%2")
                           .arg(text_from_utf8(commit_text))
                           .arg(commit.exit_code));

        // The scanned directory must be recognized as an instance, which is what
        // the install page reports after a successful install.
        ScanOptions scan_options;
        scan_options.limits.max_depth = 2;
        const ScanResult scan = scan_directory_tree(instance_directory, scan_options);
        const core::DetectionResult detection =
            core::detect_tavern_layout(to_directory_observations(scan));
        recorder.check(detection.ok() &&
                           detection.primary() != nullptr &&
                           detection.primary()->kind != core::LayoutKind::kUnknown,
                       QStringLiteral("检出结果按内容识别为酒馆实例"),
                       QStringLiteral("候选=%1 入口=%2")
                           .arg(detection.candidates.size())
                           .arg(text_from_utf8(detection.primary() != nullptr
                                                   ? detection.primary()->entry_relative_path
                                                   : std::string())));
    }

    // 5. Mirror and dependency preparation: the environment carries the settings
    // and a real package manager run proves they are used.
    const auto environment = build_tool_environment(
        {}, options.npm_registry.empty() ? std::string("https://registry.npmjs.org/")
                                        : options.npm_registry,
        options.mirror_url);
    const bool registry_set = std::any_of(
        environment.begin(), environment.end(), [](const auto& item) {
            return item.first == "npm_config_registry" && !item.second.empty();
        });
    recorder.check(registry_set,
                   QStringLiteral("镜像与代理设置进入工具环境"),
                   QStringLiteral("环境项=%1 注册表=%2")
                       .arg(environment.size())
                       .arg(text_from_utf8(options.npm_registry)));

    if (options.run_dependencies) {
        write_probe_package(probe_directory);
        InstallStep dependency;
        dependency.stage = InstallStage::kPrepareDependencies;
        dependency.kind = InstallStepKind::kCommand;
        dependency.title = "准备依赖";
        dependency.executable = tools.npm.executable;
        dependency.working_directory = probe_directory;
        dependency.arguments = dependency_arguments(false);
        dependency.environment = build_tool_environment(
            {}, options.npm_registry.empty() ? std::string("https://registry.npmjs.org/")
                                            : options.npm_registry,
            options.mirror_url);
        dependency.timeout_ms = options.dependency_timeout_ms;
        QElapsedTimer timer;
        timer.start();
        const CommandResult install = run_install_step(dependency);
        const bool tree_ready = std::filesystem::exists(probe_directory / "node_modules" / "is-number");
        recorder.check(install.ok() && tree_ready,
                       QStringLiteral("执行依赖步骤：真实安装依赖模块树"),
                       QStringLiteral("退出码=%1 耗时=%2ms 模块目录=%3")
                           .arg(install.exit_code)
                           .arg(timer.elapsed())
                           .arg(tree_ready));
    }

    // 6. Cancellation: an already requested cancel must stop the command stage
    // before it starts a program, and say so instead of reporting a failure.
    {
        InstallStep slow;
        slow.stage = InstallStage::kValidate;
        slow.kind = InstallStepKind::kCommand;
        slow.executable = tools.node.executable;
        slow.arguments = {"-e", "setTimeout(()=>{}, 60000)"};
        slow.working_directory = options.root;
        const CommandResult cancelled = run_install_step(slow, [] { return true; });
        recorder.check(cancelled.cancelled && cancelled.started &&
                           cancelled.exit_code == 0 &&
                           cancelled.failure.find("取消") != std::string::npos,
                       QStringLiteral("取消：命令阶段到达但未启动程序，按取消而非失败报告"),
                       QStringLiteral("已取消=%1 已到达=%2 退出码=%3 说明=%4")
                           .arg(cancelled.cancelled)
                           .arg(cancelled.started)
                           .arg(cancelled.exit_code)
                           .arg(text_from_utf8(cancelled.failure)));
    }

    // 7. Backup and staging locations: an update keeps a recoverable copy of the
    // program content it replaces.
    const std::string stamp = "20261015T000000Z";
    const std::filesystem::path backup = plan_backup_directory(instance_directory, stamp);
    const std::filesystem::path staging = plan_staging_directory(instance_directory, stamp);
    recorder.check(path_to_utf8(backup).find(".stsync-backup-") != std::string::npos &&
                       path_to_utf8(staging).find(".stsync-staging-") != std::string::npos &&
                       backup.parent_path() == instance_directory.parent_path(),
                   QStringLiteral("更新前的备份与暂存位置在实例同级目录"),
                   QStringLiteral("备份=%1").arg(text_from_utf8(path_to_utf8(backup))));

    if (std::filesystem::exists(log_file)) {
        recorder.report.lines.push_back(QStringLiteral("[信息] 验收日志：%1")
                                            .arg(text_from_utf8(path_to_utf8(log_file))));
    }
    return recorder.report;
}

}  // namespace stsync::desktop
