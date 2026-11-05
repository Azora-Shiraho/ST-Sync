#include "app/install_verification.hpp"

#include <QElapsedTimer>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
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

// The form Git writes for a path when it has to quote it: bytes outside the
// printable ASCII range become an octal escape. A path that needs no quoting is
// returned unchanged, which is how the caller recognizes a quoted one.
std::string quote_git_path(const std::string& name) {
    bool needs_quotes = false;
    for (const unsigned char byte : name) {
        if (byte < 0x20 || byte > 0x7E || byte == '"' || byte == '\\') {
            needs_quotes = true;
            break;
        }
    }
    if (!needs_quotes) {
        return name;
    }
    std::string quoted = "\"";
    for (const unsigned char byte : name) {
        if (byte == '"' || byte == '\\') {
            quoted.push_back('\\');
            quoted.push_back(static_cast<char>(byte));
            continue;
        }
        if (byte < 0x20 || byte > 0x7E) {
            char buffer[8] = {};
            std::snprintf(buffer, sizeof(buffer), "\\%03o", byte);
            quoted += buffer;
            continue;
        }
        quoted.push_back(static_cast<char>(byte));
    }
    quoted.push_back('"');
    return quoted;
}

QString text_from_report(const InstallGitVerificationReport& report) {
    QString text;
    for (const InstallGitCheck& check : report.checks) {
        text += QStringLiteral("[%1] %2 — %3\n")
                    .arg(check.passed ? QStringLiteral("通过") : QStringLiteral("失败"),
                         text_from_utf8(check.label), text_from_utf8(check.detail));
    }
    text += QStringLiteral("\n合计：通过 %1 项，失败 %2 项\n").arg(report.passed).arg(report.failed);
    return text;
}

QString plugin_text_from_report(const PluginCompatibilityReport& report) {
    const std::string buffer = plugin_inventory_text(report);
    return QString::fromUtf8(buffer.c_str());
}

// The arguments of one step as a single line, for the acceptance report.
std::string join_arguments(const std::vector<std::string>& arguments) {
    std::string text;
    for (const std::string& argument : arguments) {
        if (!text.empty()) {
            text += " ";
        }
        text += argument;
    }
    return text;
}

// Read-only search for an installed Launcher: the fixed entry file names are
// looked up in the usual installation parents only. Nothing is started.
std::filesystem::path real_launcher_directory() {
    const std::string user_profile = environment_value("USERPROFILE");
    const std::string home = environment_value("HOME");
    std::vector<std::filesystem::path> candidates;
    const std::string reference = environment_value("STSYNC_LAUNCHER_REFERENCE");
    if (!reference.empty()) candidates.push_back(path_from_utf8(reference));
    if (!user_profile.empty()) {
        const std::filesystem::path profile = path_from_utf8(user_profile);
        candidates.push_back(profile / "SillyTavern-Launcher");
        candidates.push_back(profile / "Desktop" / "SillyTavern-Launcher");
        candidates.push_back(profile / "Documents" / "SillyTavern-Launcher");
    }
    if (!home.empty()) {
        candidates.push_back(path_from_utf8(home) / "SillyTavern-Launcher");
    }
    for (const std::filesystem::path& candidate : candidates) {
        std::error_code code;
        if (!std::filesystem::is_directory(candidate, code) || code) {
            continue;
        }
        const bool has_entry =
            std::filesystem::exists(candidate / "launcher.bat", code) ||
            std::filesystem::exists(candidate / "launcher.sh", code) ||
            std::filesystem::exists(candidate / "Start.bat", code);
        if (has_entry) {
            return candidate;
        }
    }
    return {};
}

}  // namespace

QString pluginReportText(const PluginCompatibilityReport& report) {
    return plugin_text_from_report(report);
}

QString gitReportText(const InstallGitVerificationReport& report) {
    return text_from_report(report);
}

PluginCompatibilityReport runPluginInventory(const std::filesystem::path& directory, bool fixture) {
    if (fixture) {
        return scan_component_fixtures(directory, ComponentScope::kGlobalExtension);
    }
    return scan_component_inventory(directory);
}

InstallGitVerificationReport runInstallGitVerification(const std::filesystem::path& root) {
    InstallTools tools;
    ToolQuery git_query;
    git_query.kind = ToolKind::kGit;
    tools.git = locate_tool(git_query);
    return run_install_git_verification(root, tools.git);
}

// The install path acquires both repositories. Interactive update scripts have
// their own version/platform gate and are never driven by simulated menu input.
QString runInstallLauncherCheck(const std::filesystem::path& root) {
    QString text;
    InstallRequest launcher_request;
    launcher_request.source = InstallSource::kLauncherInstall;
    launcher_request.instance_id = "dg7-launcher-check";
    launcher_request.instance_directory = root / "Launcher" / "SillyTavern";
    launcher_request.data_space_root = root;
    launcher_request.branch = "release";
    launcher_request.install_launcher = true;
    launcher_request.launcher_directory = root / "Launcher";

    InstallTools tools;
    ToolQuery git_query;
    git_query.kind = ToolKind::kGit;
    tools.git = locate_tool(git_query);
    ToolQuery npm_query;
    npm_query.kind = ToolKind::kNpm;
    tools.npm = locate_tool(npm_query);

    InstallRequest official_request = launcher_request;
    official_request.source = InstallSource::kOfficialGit;
    official_request.install_launcher = false;
    official_request.launcher_directory.clear();

    const InstallPlan launcher = plan_install(launcher_request, tools, true, true);
    const InstallPlan official = plan_install(official_request, tools, true, true);

    const auto signature = [](const InstallPlan& plan) {
        std::string text;
        for (const InstallStep& step : plan.steps) {
            text += to_string(step.stage);
            text += ":";
            text += to_string(step.kind);
            for (const std::string& argument : step.arguments) {
                text += " " + argument;
            }
            text += "\n";
        }
        return text;
    };
    const bool identical_steps = signature(launcher) == signature(official);
    const InstallStep* fetch = launcher.find(InstallStage::kFetchSource);
    const InstallStep* checkout = launcher.find(InstallStage::kCheckoutVersion);
    const InstallStep* acquire = launcher.find(InstallStage::kFetchLauncher);

    text += QStringLiteral(
                "[信息] Launcher 安装包含独立仓库获取步骤，"
                "与官方直装一致=%1。\n")
                .arg(identical_steps ? QStringLiteral("是") : QStringLiteral("否"));
    text += QStringLiteral("[信息] 获取步骤参数：%1\n")
                .arg(fetch != nullptr ? text_from_utf8(join_arguments(fetch->arguments))
                                      : QStringLiteral("无获取步骤"));
    text += QStringLiteral("[信息] 对齐步骤参数：%1\n")
                .arg(checkout != nullptr ? text_from_utf8(join_arguments(checkout->arguments))
                                         : QStringLiteral("无对齐步骤"));
    text += QStringLiteral("[信息] Launcher 获取参数：%1；运行层执行后校验 Launcher 与酒馆入口。\n")
                .arg(acquire != nullptr ? text_from_utf8(join_arguments(acquire->arguments))
                                        : QStringLiteral("仓库已存在，复用并校验入口"));

    const std::filesystem::path real_launcher = real_launcher_directory();
    if (real_launcher.empty()) {
        text += QStringLiteral(
            "[未验证] 当前参考路径未定位 Launcher；可通过 STSYNC_LAUNCHER_REFERENCE 显式指定。\n");
    } else {
        std::error_code code;
        QStringList entries;
        std::filesystem::directory_iterator iterator(
            real_launcher, std::filesystem::directory_options::skip_permission_denied, code);
        const std::filesystem::directory_iterator end;
        for (; !code && iterator != end; iterator.increment(code)) {
            entries.append(text_from_utf8(path_to_utf8(iterator->path().filename())));
        }
        text += QStringLiteral("[信息] 真实 Launcher 目录：%1；顶层条目：%2\n")
                    .arg(text_from_utf8(path_to_utf8(real_launcher)), entries.join(QStringLiteral("、")));
        text += QStringLiteral(
            "[未验证] 官方交互式更新及启动脚本未自动调用；脚本适配需要独立版本与平台验收。\n");
        std::string commit;
        std::string branch;
        read_component_git_state(real_launcher, tools.git, &commit, &branch);
        text += QStringLiteral("[信息] Launcher 提交=%1 分支=%2 Windows入口=%3 Shell入口=%4\n")
                    .arg(text_from_utf8(commit), text_from_utf8(branch))
                    .arg(std::filesystem::is_regular_file(real_launcher / "Launcher.bat"))
                    .arg(std::filesystem::is_regular_file(real_launcher / "launcher.sh"));
    }
    return text;
}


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
#if defined(_WIN32)
    const auto npm_invocation = resolve_npm_invocation(tools.npm, tools.node, true);
#else
    const auto npm_invocation = resolve_npm_invocation(tools.npm, tools.node, false);
#endif
    const bool npm_startable = npm_invocation.ok();
    recorder.check(tools.git.ok() && tools.node.ok() && npm_startable,
                   QStringLiteral("定位安装工具：Git、Node 与 npm 启动入口（仅解析）"),
                   QStringLiteral("git=%1 node=%2 npm=%3 解析=%4")
                       .arg(text_from_utf8(path_to_utf8(tools.git.executable)))
                       .arg(text_from_utf8(path_to_utf8(tools.node.executable)))
                       .arg(text_from_utf8(path_to_utf8(tools.npm.executable)))
                       .arg(npm_startable ? QStringLiteral("通过（尚未执行）")
                                          : text_from_utf8(npm_invocation.error)));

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
    // runner the install controller uses, including the mirror setting. An
    // earlier run of the same dedicated directory already holds the checkout, so
    // it is reused instead of downloading the whole repository again.
    const bool checkout_present = std::filesystem::exists(instance_directory / ".git") &&
                                  std::filesystem::exists(instance_directory / "server.js");
    const InstallStep* fetch = plan.find(InstallStage::kFetchSource);
    if (fetch != nullptr && plan.ok() && npm_startable) {
        if (checkout_present) {
            recorder.check(true, QStringLiteral("执行获取步骤：真实检出官方源码"),
                           QStringLiteral("复用专用目录中已存在的检出：%1")
                               .arg(text_from_utf8(path_to_utf8(instance_directory))));
        } else {
            std::filesystem::remove_all(instance_directory, code);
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
        }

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
            while (!text.empty() &&
                   (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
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

        // Git writes a path it has to quote in an octal escape form, and the
        // decoder has to give the real bytes back. The documented target
        // checkout carries no such name, so the quoted form is built from a name
        // and checked against its own bytes.
        const std::string chinese_name = "\xE8\xAF\xB4\xE6\x98\x8E\xE6\x96\x87\xE4\xBB\xB6.txt";
        const std::string quoted_name = quote_git_path(chinese_name);
        const std::string decoded_name = decode_git_path(quoted_name);
        recorder.check(quoted_name != chinese_name && decoded_name == chinese_name,
                       QStringLiteral("路径解码：Git 引号转义还原为真实文件名"),
                       QStringLiteral("原始=%1 解码字节数=%2")
                           .arg(text_from_utf8(quoted_name))
                           .arg(decoded_name.size()));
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

    if (options.run_dependencies && !npm_startable) {
        recorder.check(false, QStringLiteral("执行依赖步骤：npm 无法安全解析，未启动"),
                       text_from_utf8(npm_invocation.error));
    }
    if (options.run_dependencies && npm_startable) {
        write_probe_package(probe_directory);
        InstallStep dependency;
        dependency.stage = InstallStage::kPrepareDependencies;
        dependency.kind = InstallStepKind::kCommand;
        dependency.title = "准备依赖";
        dependency.executable = npm_invocation.executable;
        dependency.working_directory = probe_directory;
        dependency.arguments = npm_invocation.prefix_arguments;
        const auto npm_arguments = dependency_arguments(false);
        dependency.arguments.insert(dependency.arguments.end(), npm_arguments.begin(), npm_arguments.end());
        dependency.environment = build_tool_environment(
            {}, options.npm_registry.empty() ? std::string("https://registry.npmjs.org/")
                                            : options.npm_registry,
            options.mirror_url);
#if defined(_WIN32)
        if (tools.node.ok()) {
            const char* inherited_path = std::getenv("PATH");
            dependency.environment.emplace_back("PATH",
                path_to_utf8(tools.node.executable.parent_path()) + ";" +
                path_to_utf8(tools.git.executable.parent_path()) + ";" +
                (inherited_path != nullptr ? inherited_path : ""));
        }
#endif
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

        const auto cancel_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
        const CommandResult interrupted =
            run_install_step(slow, [cancel_at] { return std::chrono::steady_clock::now() >= cancel_at; });
        recorder.check(interrupted.started && interrupted.cancelled &&
                            interrupted.failure.find("取消") != std::string::npos,
                        QStringLiteral("取消：运行中的安装命令结束并报告为取消"),
                        QStringLiteral("已启动=%1 已取消=%2 退出码=%3")
                            .arg(interrupted.started)
                            .arg(interrupted.cancelled)
                            .arg(interrupted.exit_code));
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

    // 8. The update path: an existing checkout is aligned to a moved branch head
    // and to a fixed commit, local changes and a branch difference are reported,
    // and the Git mirror really rewrites a clone and a fetch. All of it runs
    // against repositories created below the dedicated directory.
    const InstallGitVerificationReport git_report =
        run_install_git_verification(options.root / "git-update", tools.git);
    for (const InstallGitCheck& check : git_report.checks) {
        recorder.check(check.passed, text_from_utf8(check.label), text_from_utf8(check.detail));
    }

    // 9. The Launcher entry: what its plan does today, and whether a real
    // Launcher layout exists to compare against.
    recorder.report.lines.push_back(QStringLiteral("[信息] Launcher 直装入口核对："));
    const QString launcher_text = runInstallLauncherCheck(options.root);
    for (const QString& line : launcher_text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        recorder.report.lines.push_back(QStringLiteral("  %1").arg(line));
    }

    if (std::filesystem::exists(log_file)) {
        recorder.report.lines.push_back(QStringLiteral("[信息] 验收日志：%1")
                                            .arg(text_from_utf8(path_to_utf8(log_file))));
    }
    return recorder.report;
}

}  // namespace stsync::desktop
