#include <test_support.hpp>

#include <atomic>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include "runtime/install_controller.hpp"
#include "engine/profile_store.hpp"
#include "engine/git_mirror_policy.hpp"
#include "runtime/run_store.hpp"
#include "runtime/verification_policy.hpp"
#include "test_harness_helpers.hpp"

namespace {
using namespace stsync::desktop;
namespace fs = std::filesystem;

void application() {
    if (QCoreApplication::instance()) return;
    static int argc = 1;
    static char name[] = "install-recovery-tests";
    static char* argv[] = {name, nullptr};
    static QCoreApplication app(argc, argv);
}

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream stream(file, std::ios::binary);
    stream << text;
    STSYNC_CHECK(stream.good());
}

std::string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {(std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>()};
}

InstallRequest request_at(const fs::path& root, bool download) {
    InstallRequest r;
    r.source = download ? InstallSource::kOfficialGit : InstallSource::kExistingDirectory;
    r.instance_id = "recovery-fixture";
    r.data_space_root = root / "destination";
    r.instance_directory = r.data_space_root / "SillyTavern";
    r.repository_url = path_to_utf8(root / "source");
    r.entry_relative_path = "server.js";
    return r;
}

void seed_source(const fs::path& root) {
    const auto source = root / "source";
    write(source / "server.js", "// deterministic local fixture\n");
    write(source / "package.json", "{\"name\":\"fixture\",\"version\":\"1.0.0\"}");
    write(source / "package-lock.json", "{\"lockfileVersion\":3}");
    write(source / ".gitignore", "node_modules/\ndata/\n");
    ToolQuery query;
    query.kind = ToolKind::kGit;
    const auto git = locate_tool(query);
    STSYNC_CHECK(git.ok());
    for (const std::vector<std::string>& args : {
            std::vector<std::string>{"init", "-q", "-b", "release"},
            {"add", "."},
            {"-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
             "-c", "commit.gpgsign=false", "commit", "-q", "-m", "fixture"}}) {
        Command c;
        c.executable = git.executable;
        c.arguments = args;
        c.working_directory = source;
        c.environment = {{"GIT_CONFIG_NOSYSTEM", "1"},
                         {"GIT_CONFIG_GLOBAL", path_to_utf8(root / "empty-gitconfig")}};
        STSYNC_CHECK(run_command_capture(c).ok());
    }
}

CommandResult success() {
    CommandResult result;
    result.started = true;
    result.exit_code = 0;
    return result;
}

std::string dependency_operation(const InstallStep& step) {
    STSYNC_CHECK(step.stage == InstallStage::kPrepareDependencies);
    InstallRequest request;
    request.instance_directory = step.working_directory;
    const auto tools = locate_install_tools(request);
#if defined(_WIN32)
    constexpr bool windows = true;
#else
    constexpr bool windows = false;
#endif
    const auto invocation = resolve_npm_invocation(tools.npm, tools.node, windows);
    STSYNC_CHECK(invocation.ok());
    STSYNC_CHECK(step.executable == invocation.executable);
    const auto operation = test_harness::npm_dependency_operation(step.arguments, invocation.prefix_arguments);
    STSYNC_CHECK(!operation.empty());
    if (!invocation.ok() || step.executable != invocation.executable) return {};
    return std::string(operation);
}

CommandResult fake_dependencies(const InstallStep& step, const std::function<bool()>& cancel) {
    if (step.stage != InstallStage::kPrepareDependencies) return run_install_step(step, cancel);
    if (dependency_operation(step).empty()) return {};
    write(step.working_directory / "node_modules" / "complete", "ready");
    return success();
}

void wait_install(InstallController& controller) {
    QElapsedTimer timer;
    timer.start();
    while (controller.running() && timer.elapsed() < 30000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!controller.running());
}

InstallOutcome execute(InstallController& controller, const InstallRequest& request) {
    InstallOutcome result;
    bool finished = false;
    const auto connection = QObject::connect(&controller, &InstallController::finished,
        [&](const InstallOutcome& outcome) { result = outcome; finished = true; });
    STSYNC_CHECK(controller.start(request));
    wait_install(controller);
    QObject::disconnect(connection);
    STSYNC_CHECK(finished);
    return result;
}

QString journal_at(const fs::path& root) {
    return QString::fromStdString(path_to_utf8(root / "state" / "install.json"));
}
}

// This mode is only used by the subprocess tests. _Exit models a terminated
// application without running controller destructors or completion callbacks.
int run_install_crash_fixture(int argc, char** argv) {
    if (argc != 4 || std::string(argv[1]) != "--install-crash-fixture") return -1;
    application();
    const auto root = path_from_utf8(argv[2]);
    const bool clone = std::string(argv[3]) == "clone";
    const bool update = std::string(argv[3]) == "update";
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(journal_at(root));
    controller.set_step_runner([&](const InstallStep& step, const std::function<bool()>& cancel) {
        if (clone && !step.arguments.empty() && step.arguments.front() == "clone") {
            write(path_from_utf8(step.arguments.back()) / "partial", "interrupted download");
            std::_Exit(73);
        }
        if (!clone && step.stage == InstallStage::kPrepareDependencies) {
            write(step.working_directory / "node_modules" / "partial", "interrupted npm");
            std::_Exit(73);
        }
        return fake_dependencies(step, cancel);
    });
    execute(controller, request_at(root, clone || update));
    return 74;
}

// A separate process for every stage: no window, default profile, socket or
// child process is needed. The initial JSON is frozen schema-1 input rather
// than output produced by the serializer under test.
int run_release_state_fixture(int argc, char** argv) {
    if (argc != 4 || std::string(argv[1]) != "--release-state-fixture") return -1;
    verification::enable_offline();
    application();
    const auto root = path_from_utf8(argv[2]);
    const std::string mode = argv[3];
    if (!root.is_absolute() || (mode != "fail" && mode != "recover" && mode != "verify")) return 2;
    stsync::test::current_case() = "release-state-" + mode;
    const auto request = request_at(root, false);
    ProfileStore profiles(root / "state" / "profile.json");
    RunStore runs(root / "state" / "run");
    if (mode == "fail") {
        // Refuse to seed over any existing directory, including user data.
        if (fs::exists(root)) return 2;
        write(root / "fixture.marker", "synthetic-release-state-v1");
        write(request.instance_directory / "server.js", "// locally modified fixture\n");
        write(request.instance_directory / "package-lock.json", "{\"lockfileVersion\":3}");
        write(request.instance_directory / "data" / "user.txt", "synthetic data: preserve\n");
        write(request.instance_directory / "config.yaml", "synthetic: preserve\n");
        auto legacy = QJsonDocument::fromJson(R"({"schema_version":1,
          "profile_id":"legacy-fixture","display_name":"Legacy fixture",
          "created_utc":"2026-10-28T00:00:00Z","updated_utc":"2026-10-28T00:00:00Z",
          "instances":[{"instance_id":"recovery-fixture","display_name":"Local fixture",
            "relative_path":"SillyTavern","entry_relative_path":"server.js",
            "data_relative_path":"data","version_hint":"legacy","active":true}],
          "scope":{"kind":"tavern","tavern_relative_path":"SillyTavern",
                   "extras":["extras"],"exclusions":["private"]},"mappings":[]})").object();
        legacy.insert("data_space_root", QString::fromStdString(path_to_utf8(request.data_space_root)));
        legacy.insert("launcher_root", "");
        write(profiles.file(), QJsonDocument(legacy).toJson().toStdString());
        write(root / "legacy-profile.json", read(profiles.file()));
        write(runs.file_for(request.instance_id), R"({"schema_version":1,
          "intent":{"intent":"stopped","intent_version":2,"last_generation":3,
                    "updated_utc":"2026-10-28T00:00:00Z"}})");
    } else if (read(root / "fixture.marker") != "synthetic-release-state-v1") {
        return 2;
    }
    const auto loaded = profiles.load();
    STSYNC_CHECK(loaded.has_value());
    if (!loaded) return 1;
    STSYNC_CHECK_EQ(loaded->profile.profile_id, std::string("legacy-fixture"));
    STSYNC_CHECK_EQ(loaded->profile.data_space_root, path_to_utf8(request.data_space_root));
    STSYNC_CHECK_EQ(loaded->profile.instances.size(), std::size_t(1));
    STSYNC_CHECK(loaded->profile.scope.extras == std::vector<std::string>({"extras"}));
    STSYNC_CHECK(loaded->profile.scope.exclusions == std::vector<std::string>({"private"}));
    const auto run = runs.load(request.instance_id);
    STSYNC_CHECK(run.intent_present && !run.record_present);
    STSYNC_CHECK(!run.intent.wants_running());
    STSYNC_CHECK_EQ(run.intent.intent_version, std::uint64_t(2));
    STSYNC_CHECK_EQ(run.intent.last_generation, std::uint64_t(3));
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(journal_at(root));
    std::vector<std::string> commands;
    controller.set_step_runner([&](const InstallStep& step, const std::function<bool()>&) {
        STSYNC_CHECK(step.stage == InstallStage::kPrepareDependencies);
        CommandResult result;
        if (step.stage != InstallStage::kPrepareDependencies || step.arguments.empty()) return result;
        const auto operation = dependency_operation(step);
        commands.push_back(operation);
        result.started = true;
        result.exit_code = 1;
        if (mode == "fail") {
            write(step.working_directory / "node_modules" / "partial", "incomplete");
        } else if (operation == "ci") {
            write(step.working_directory / "node_modules" / "complete", "ready");
            return success();
        }
        return result;
    });
    if (mode == "fail") {
        const auto outcome = execute(controller, request);
        STSYNC_CHECK(!outcome.ok && outcome.failed_stage == InstallStage::kPrepareDependencies);
        STSYNC_CHECK(commands == std::vector<std::string>({"ci"}));
        STSYNC_CHECK(controller.pending_request().has_value());
        STSYNC_CHECK_EQ(read(profiles.file()), read(root / "legacy-profile.json"));
    } else if (mode == "recover") {
        const auto pending = controller.pending_request();
        STSYNC_CHECK(pending.has_value());
        if (!pending) return 1;
        STSYNC_CHECK(pending->instance_directory == request.instance_directory);
        const auto outcome = execute(controller, *pending);
        STSYNC_CHECK(outcome.ok && outcome.dependencies_ready);
        STSYNC_CHECK(commands == std::vector<std::string>({"ls", "ci"}));
        STSYNC_CHECK(controller.pending_request().has_value());
        // Saving the loaded legacy profile retains identity and scope; the
        // controller must not acknowledge completion before this save.
        STSYNC_CHECK(profiles.save(loaded->profile).ok);
        STSYNC_CHECK_EQ(read(profiles.backup_file()), read(root / "legacy-profile.json"));
        STSYNC_CHECK(runs.save_intent(request.instance_id, run.intent));
        STSYNC_CHECK(controller.acknowledge_profile_saved());
    } else {
        STSYNC_CHECK(!controller.pending_request().has_value());
        STSYNC_CHECK_EQ(read(request.instance_directory / "node_modules" / "complete"), std::string("ready"));
        STSYNC_CHECK(commands.empty());
    }
    STSYNC_CHECK_EQ(read(request.instance_directory / "server.js"), std::string("// locally modified fixture\n"));
    STSYNC_CHECK_EQ(read(request.instance_directory / "data" / "user.txt"), std::string("synthetic data: preserve\n"));
    STSYNC_CHECK_EQ(read(request.instance_directory / "config.yaml"), std::string("synthetic: preserve\n"));
    STSYNC_CHECK_EQ(verification::denied_process.load(), std::uint64_t(0));
    STSYNC_CHECK_EQ(verification::denied_network.load(), std::uint64_t(0));
    for (const auto& failure : stsync::test::failures()) std::cerr << failure << '\n';
    std::cout << "release-state " << mode << ": " << stsync::test::failures().size() << " failure(s)\n";
    return stsync::test::failures().empty() ? 0 : 1;
}

STSYNC_TEST(install_recovery_legacy_state_survives_three_processes) {
    application();
    QTemporaryDir temporary;
    STSYNC_CHECK(temporary.isValid());
    const auto root = temporary.path() + QStringLiteral("/legacy state");
    for (const QString& mode : {QStringLiteral("fail"), QStringLiteral("recover"), QStringLiteral("verify")}) {
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--release-state-fixture"), root, mode});
        const bool finished = child.waitForFinished(20000);
        if (!finished) { child.kill(); child.waitForFinished(5000); }
        STSYNC_CHECK(finished);
        STSYNC_CHECK_EQ(child.exitCode(), 0);
        if (child.exitCode() != 0) {
            std::cerr << child.readAllStandardOutput().toStdString() << child.readAllStandardError().toStdString();
            break;
        }
    }
}

STSYNC_TEST(install_recovery_download_failure_preserves_partial_and_retries_idempotently) {
    application();
    QTemporaryDir temporary;
    STSYNC_CHECK(temporary.isValid());
    const auto root = path_from_utf8(temporary.path().toStdString());
    seed_source(root);
    const auto request = request_at(root, true);
    TaskController tasks;
    fs::path partial;
    {
        InstallController failed(&tasks);
        failed.set_journal_file(journal_at(root));
        failed.set_step_runner([&](const InstallStep& step, const std::function<bool()>& cancel) {
            if (!step.arguments.empty() && step.arguments.front() == "clone") {
                partial = path_from_utf8(step.arguments.back());
                write(partial / "partial", "failed download");
                CommandResult result;
                result.failure = "injected transfer failure";
                return result;
            }
            return fake_dependencies(step, cancel);
        });
        const auto outcome = execute(failed, request);
        STSYNC_CHECK(!outcome.ok && outcome.failed_stage == InstallStage::kFetchSource);
        STSYNC_CHECK(!fs::exists(request.instance_directory));
    }
    InstallController restored(&tasks);
    restored.set_journal_file(journal_at(root));
    restored.set_step_runner(fake_dependencies);
    const auto pending = restored.pending_request();
    STSYNC_CHECK(pending.has_value());
    if (!pending) return;
    STSYNC_CHECK(execute(restored, *pending).ok);
    STSYNC_CHECK(fs::exists(request.instance_directory / "server.js"));
    bool retained = false;
    for (const auto& item : fs::directory_iterator(partial.parent_path())) {
        if (item.path().filename().string().find(".incomplete-") != std::string::npos) {
            retained = read(item.path() / "partial") == "failed download";
        }
    }
    STSYNC_CHECK(retained);
    write(request.instance_directory / "data" / "user.txt", "keep");
    STSYNC_CHECK(execute(restored, *pending).ok);
    STSYNC_CHECK_EQ(read(request.instance_directory / "data" / "user.txt"), std::string("keep"));
    STSYNC_CHECK(restored.pending_request().has_value());
    STSYNC_CHECK(restored.acknowledge_profile_saved());
    STSYNC_CHECK(!restored.pending_request().has_value());
}

STSYNC_TEST(install_recovery_dependency_failure_repairs_partial_tree_after_restart) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    const auto request = request_at(root, false);
    write(request.instance_directory / "server.js", "entry");
    write(request.instance_directory / "package-lock.json", "{\"lockfileVersion\":3}");
    write(request.instance_directory / "data" / "user.txt", "keep");
    TaskController tasks;
    {
        InstallController failed(&tasks);
        failed.set_journal_file(journal_at(root));
        failed.set_step_runner([&](const InstallStep& step, const std::function<bool()>& cancel) {
            if (step.stage != InstallStage::kPrepareDependencies) return run_install_step(step, cancel);
            STSYNC_CHECK_EQ(dependency_operation(step), std::string("ci"));
            write(request.instance_directory / "node_modules" / "partial", "incomplete");
            CommandResult result;
            result.started = true;
            result.exit_code = 1;
            return result;
        });
        STSYNC_CHECK(!execute(failed, request).ok);
    }
    InstallController restored(&tasks);
    restored.set_journal_file(journal_at(root));
    std::vector<std::string> commands;
    restored.set_step_runner([&](const InstallStep& step, const std::function<bool()>& cancel) {
        if (step.stage != InstallStage::kPrepareDependencies) return run_install_step(step, cancel);
        const auto operation = dependency_operation(step);
        commands.push_back(operation);
        if (operation == "ls") {
            CommandResult failure;
            failure.started = true;
            failure.exit_code = 1;
            return failure;
        }
        return fake_dependencies(step, cancel);
    });
    const auto pending = restored.pending_request();
    STSYNC_CHECK(pending.has_value());
    if (!pending) return;
    STSYNC_CHECK(execute(restored, *pending).ok);
    STSYNC_CHECK(commands == std::vector<std::string>({"ls", "ci"}));
    STSYNC_CHECK_EQ(read(request.instance_directory / "data" / "user.txt"), std::string("keep"));
}

STSYNC_TEST(install_recovery_retry_update_preserves_local_changes_and_unknown_target) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    seed_source(root);
    const auto request = request_at(root, true);
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(journal_at(root));
    controller.set_step_runner(fake_dependencies);
    STSYNC_CHECK(execute(controller, request).ok);
    write(request.instance_directory / "server.js", "user modified code");
    const auto update = execute(controller, request);
    STSYNC_CHECK(!update.ok && update.failed_stage == InstallStage::kCheckoutVersion);
    STSYNC_CHECK_EQ(read(request.instance_directory / "server.js"), std::string("user modified code"));
    auto unknown = request;
    unknown.instance_directory = request.data_space_root / "unknown";
    write(unknown.instance_directory / "user.txt", "unknown content");
    const auto refused = execute(controller, unknown);
    STSYNC_CHECK(!refused.ok && refused.failed_stage == InstallStage::kFetchSource);
    STSYNC_CHECK_EQ(read(unknown.instance_directory / "user.txt"), std::string("unknown content"));
    STSYNC_CHECK(!fs::exists(unknown.instance_directory / ".git"));
}

STSYNC_TEST(install_recovery_process_exit_at_download_and_dependencies) {
    application();
    for (const QString& mode : {QStringLiteral("clone"), QStringLiteral("dependencies"), QStringLiteral("update")}) {
        const bool clone = mode == QLatin1String("clone");
        const bool update = mode == QLatin1String("update");
        QTemporaryDir temporary;
        const auto root = path_from_utf8(temporary.path().toStdString());
        seed_source(root);
        const auto request = request_at(root, clone || update);
        if (update) {
            TaskController setup_tasks;
            InstallController setup(&setup_tasks);
            setup.set_step_runner(fake_dependencies);
            STSYNC_CHECK(execute(setup, request).ok);
        }
        if (!clone) {
            if (!update) write(request.instance_directory / "server.js", "entry");
            write(request.instance_directory / "data" / "user.txt", "keep");
        }
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {
            QStringLiteral("--install-crash-fixture"), temporary.path(),
            mode});
        STSYNC_CHECK(child.waitForFinished(20000));
        STSYNC_CHECK_EQ(child.exitCode(), 73);
        TaskController tasks;
        InstallController restored(&tasks);
        restored.set_journal_file(journal_at(root));
        restored.set_step_runner(fake_dependencies);
        const auto pending = restored.pending_request();
        STSYNC_CHECK(pending.has_value());
        if (!pending) continue;
        STSYNC_CHECK(!restored.running());
        STSYNC_CHECK(execute(restored, *pending).ok);
        STSYNC_CHECK(fs::exists(request.instance_directory / "server.js"));
        if (!clone) STSYNC_CHECK_EQ(read(request.instance_directory / "data" / "user.txt"), std::string("keep"));
    }
}

STSYNC_TEST(install_recovery_journal_failure_blocks_work_and_corruption_is_reported) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    const auto request = request_at(root, false);
    write(request.instance_directory / "server.js", "entry");
    write(root / "not-directory", "keep");
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(QString::fromStdString(path_to_utf8(root / "not-directory" / "install.json")));
    int commands = 0;
    controller.set_step_runner([&](const InstallStep&, const std::function<bool()>&) {
        ++commands;
        return success();
    });
    STSYNC_CHECK(!execute(controller, request).ok);
    STSYNC_CHECK_EQ(commands, 0);
    write(root / "state" / "install.json", "{broken");
    controller.set_journal_file(journal_at(root));
    QString error;
    STSYNC_CHECK(!controller.pending_request(&error));
    STSYNC_CHECK(!error.isEmpty());
    STSYNC_CHECK_EQ(read(root / "state" / "install.json"), std::string("{broken"));
}

STSYNC_TEST(install_recovery_cancel_and_journal_never_persist_connection_credentials) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    auto request = request_at(root, false);
    write(request.instance_directory / "server.js", "entry");
    request.repository_url = "https://user:secret@example.invalid/repo?token=secret";
    request.proxy = "http://user:secret@127.0.0.1:99";
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(journal_at(root));
    bool cancelled = false;
    QObject::connect(&controller, &InstallController::finished,
                     [&](const InstallOutcome& result) { cancelled = result.cancelled; });
    STSYNC_CHECK(controller.start(request));
    controller.cancel();
    wait_install(controller);
    STSYNC_CHECK(cancelled);
    const auto saved = read(root / "state" / "install.json");
    STSYNC_CHECK(saved.find("secret") == std::string::npos);
    STSYNC_CHECK(controller.pending_request().has_value());
    STSYNC_CHECK(!fs::exists(request.instance_directory / "node_modules"));
}

STSYNC_TEST(install_worker_keeps_event_loop_live_and_cancels_exclusively) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    const auto request = request_at(root, false);
    write(request.instance_directory / "server.js", "// fixture");
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_journal_file(journal_at(root));
    std::atomic_bool entered{false};
    bool workerThread = false;
    bool callbackOnGui = false;
    int completions = 0;
    int stages = 0;
    controller.set_step_runner([&](const InstallStep&, const std::function<bool()>& cancel) {
        workerThread = QThread::currentThread() != QCoreApplication::instance()->thread();
        entered.store(true);
        QElapsedTimer timer;
        timer.start();
        while (!cancel() && timer.elapsed() < 5000) QThread::msleep(1);
        CommandResult result;
        result.started = true;
        result.exit_code = 1;
        return result;
    });
    const auto completionConnection = QObject::connect(&controller, &InstallController::finished, [&](const InstallOutcome& result) {
        ++completions;
        callbackOnGui = QThread::currentThread() == QCoreApplication::instance()->thread();
        STSYNC_CHECK(result.cancelled);
    });
    QObject::connect(&tasks, &TaskController::stage_changed, &tasks,
                     [&](const QString&, const QString&, TaskStageState, const QString&) { ++stages; });
    STSYNC_CHECK(controller.start(request));
    STSYNC_CHECK(tasks.busy());
    STSYNC_CHECK(!controller.start(request));
    InstallController competing(&tasks);
    STSYNC_CHECK(!competing.start(request));
    STSYNC_CHECK(!tasks.run_single(QStringLiteral("competing"), QString(), [] { return TaskStepResult{}; }).ok);
    QElapsedTimer timer;
    timer.start();
    while (!entered.load() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        QThread::msleep(1);
    }
    STSYNC_CHECK(entered.load());
    bool heartbeat = false;
    QTimer::singleShot(0, &tasks, [&] {
        heartbeat = true;
        STSYNC_CHECK(controller.running());
        tasks.request_cancel(tasks.active_task_id());
    });
    wait_install(controller);
    STSYNC_CHECK(heartbeat && workerThread && callbackOnGui);
    STSYNC_CHECK(stages > 0 && completions == 1 && !tasks.busy());
    STSYNC_CHECK(controller.pending_request().has_value());
    QObject::disconnect(completionConnection);
    controller.set_step_runner(fake_dependencies);
    STSYNC_CHECK(execute(controller, request).ok);
    STSYNC_CHECK(!tasks.busy());
}

STSYNC_TEST(install_real_runner_rejects_missing_manifest_before_npm) {
    application();
    QTemporaryDir temporary(QDir::currentPath() + "/install-missing-XXXXXX");
    STSYNC_CHECK(temporary.isValid());
    const auto request = request_at(path_from_utf8(temporary.path().toStdString()), false);
    write(request.instance_directory / "server.js", "// fixture");
    TaskController tasks;
    InstallController controller(&tasks);
    const auto outcome = execute(controller, request);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK(outcome.failed_stage == InstallStage::kPrepareDependencies);
    STSYNC_CHECK(outcome.error.contains(QStringLiteral("package.json")));
    STSYNC_CHECK(!fs::exists(request.instance_directory / "node_modules"));
}

STSYNC_TEST(command_rejects_missing_working_directory_before_launch) {
    application();
    QTemporaryDir temporary(QDir::currentPath() + "/command-cwd-XXXXXX");
    Command command;
    command.executable = path_from_utf8(QCoreApplication::applicationFilePath().toStdString());
    command.working_directory = path_from_utf8(temporary.path().toStdString()) / "missing";
    const auto outcome = run_command_capture(command);
    STSYNC_CHECK(!outcome.started);
    STSYNC_CHECK(outcome.failure.find("工作目录") != std::string::npos);
}

STSYNC_TEST(install_real_takeover_preserves_extensions_and_partial_dependencies) {
    application();
    QTemporaryDir temporary(QDir::currentPath() + "/接管 空格-XXXXXX");
    STSYNC_CHECK(temporary.isValid());
    const auto request = request_at(path_from_utf8(temporary.path().toStdString()), false);
    write(request.instance_directory / "server.js", "// fixture");
    write(request.instance_directory / "package.json", "{\"devDependencies\":{\"missing-dev\":\"1.0.0\"}}");
    write(request.instance_directory / "package-lock.json", "{}");
    const auto extension = request.instance_directory / "node_modules/user-extension/keep";
    write(extension, "preserved");
    TaskController tasks;
    InstallController controller(&tasks);
    const auto incomplete = execute(controller, request);
    STSYNC_CHECK(!incomplete.ok);
    STSYNC_CHECK(incomplete.error.contains(QStringLiteral("已保留")));
    STSYNC_CHECK(read(extension) == "preserved");
    write(request.instance_directory / "node_modules/express/package.json", "{\"main\":\"index.js\"}");
    write(request.instance_directory / "node_modules/express/index.js", "throw new Error('must not execute');");
    STSYNC_CHECK(execute(controller, request).ok);
    STSYNC_CHECK(read(extension) == "preserved");
    STSYNC_CHECK(read(request.instance_directory / "package-lock.json") == "{}");
}

STSYNC_TEST(install_failure_summarizes_windows_merged_output) {
    application();
    QTemporaryDir temporary(QDir::currentPath() + "/install-errors-XXXXXX");
    const auto request = request_at(path_from_utf8(temporary.path().toStdString()), false);
    write(request.instance_directory / "server.js", "// fixture");
    TaskController tasks;
    InstallController controller(&tasks);
    for (const auto& item : std::vector<std::pair<std::string, QString>>{
            {"errno -4058 ENOENT", QStringLiteral("不存在")},
            {"EPERM -4048", QStringLiteral("占用")},
            {"EACCES", QStringLiteral("权限")},
            {"EBUSY", QStringLiteral("占用")},
            {"ETIMEDOUT", QStringLiteral("网络")},
            {"ECONNRESET", QStringLiteral("网络")},
            {"EUSAGE lock not in sync", QStringLiteral("锁定文件")}}) {
        controller.set_step_runner([&](const InstallStep&, const std::function<bool()>&) {
            auto result = success();
            result.exit_code = 1;
            result.standard_output = "npm error " + item.first + "\nprivate-stack-trace";
            return result;
        });
        const auto outcome = execute(controller, request);
        STSYNC_CHECK(!outcome.ok && outcome.error.contains(item.second));
        STSYNC_CHECK(!outcome.error.contains(QStringLiteral("private-stack-trace")));
    }
}

STSYNC_TEST(install_worker_destruction_joins_and_releases_task) {
    application();
    QTemporaryDir temporary;
    const auto root = path_from_utf8(temporary.path().toStdString());
    const auto request = request_at(root, false);
    write(request.instance_directory / "server.js", "// fixture");
    TaskController tasks;
    std::atomic_bool entered{false};
    std::atomic_bool exited{false};
    {
        InstallController controller(&tasks);
        controller.set_step_runner([&](const InstallStep&, const std::function<bool()>& cancel) {
            entered.store(true);
            QElapsedTimer timer;
            timer.start();
            while (!cancel() && timer.elapsed() < 5000) QThread::msleep(1);
            exited.store(true);
            CommandResult result;
            result.started = true;
            result.exit_code = 1;
            return result;
        });
        STSYNC_CHECK(controller.start(request));
        QElapsedTimer timer;
        timer.start();
        while (!entered.load() && timer.elapsed() < 5000) QThread::msleep(1);
        STSYNC_CHECK(entered.load());
    }
    STSYNC_CHECK(exited.load() && !tasks.busy());
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}

STSYNC_TEST(install_detection_launcher_and_standalone) {
    QTemporaryDir temporary(QDir::currentPath() + "/detection-XXXXXX");
    STSYNC_CHECK(temporary.isValid());
    const auto root = path_from_utf8(temporary.path().toStdString());
    const auto launcher = root / "Launcher";
    const auto instance = launcher / "SillyTavern";
    write(instance / "server.js", "");
    STSYNC_CHECK(!detect_tavern_directory(instance).valid);
    write(instance / "package.json", "{}");
    auto detection = detect_tavern_directory(instance);
    STSYNC_CHECK(detection.valid && !detection.is_launcher_managed);
    STSYNC_CHECK(detection.data_space_root == launcher);
    write(launcher / "LaUnChEr.BaT", "");
    for (const auto& selected : {root, launcher, instance}) {
        detection = detect_tavern_directory(selected);
        STSYNC_CHECK(detection.valid && detection.is_launcher_managed);
        STSYNC_CHECK(detection.instance_directory == instance);
        STSYNC_CHECK(detection.launcher_directory == launcher);
        STSYNC_CHECK(detection.data_space_root == (selected == root ? root : launcher));
    }
}

STSYNC_TEST(install_launcher_update_preserves_named_branch) {
    QTemporaryDir temporary(QDir::currentPath() + "/launcher-plan-XXXXXX");
    STSYNC_CHECK(temporary.isValid());
    const auto root = path_from_utf8(temporary.path().toStdString());
    auto request = request_at(root, true);
    request.source = InstallSource::kLauncherInstall;
    request.launcher_directory = request.data_space_root;
    fs::create_directories(request.instance_directory);
    const auto tools = locate_install_tools(request);
    for (const bool git : {false, true}) {
        if (git) fs::create_directories(request.launcher_directory / ".git");
        const auto plan = plan_install(request, tools, true, false);
        const auto launcher = plan.find(InstallStage::kFetchLauncher);
        STSYNC_CHECK((launcher != nullptr) == git);
        if (launcher) {
            STSYNC_CHECK(launcher->arguments == (std::vector<std::string>{"pull", "--ff-only"}));
            STSYNC_CHECK(launcher->working_directory == request.launcher_directory);
            STSYNC_CHECK(launcher->resumable && !launcher->destructive);
        }
        const auto source = plan.find(InstallStage::kFetchSource);
        STSYNC_CHECK(source);
        STSYNC_CHECK(source->arguments == (std::vector<std::string>{"pull", "--rebase", "--autostash"}));
        STSYNC_CHECK(source->working_directory == request.instance_directory);
        STSYNC_CHECK(source->resumable && !source->destructive);
        STSYNC_CHECK(!plan.find(InstallStage::kCheckoutVersion));
        STSYNC_CHECK(plan.find(InstallStage::kPrepareDependencies));
    }
}

STSYNC_TEST(install_takeover_records_launcher_root) {
    application();
    QTemporaryDir temporary(QDir::currentPath() + "/launcher-profile-XXXXXX");
    STSYNC_CHECK(temporary.isValid());
    auto request = request_at(path_from_utf8(temporary.path().toStdString()), false);
    write(request.instance_directory / "server.js", "");
    write(request.instance_directory / "package.json", "{}");
    write(request.data_space_root / "menu.bat", "");
    TaskController tasks;
    InstallController controller(&tasks);
    controller.set_step_runner(fake_dependencies);
    const auto outcome = execute(controller, request);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK(outcome.instance.launcher_relative_path == ".");
}

STSYNC_TEST(install_launcher_mirror_merges_without_detaching) {
    QTemporaryDir temporary(QDir::currentPath() + "/launcher-mirror-XXXXXX");
    auto request = request_at(path_from_utf8(temporary.path().toStdString()), true);
    request.source = InstallSource::kLauncherInstall;
    request.repository_url = "https://github.com/SillyTavern/SillyTavern.git";
    request.mirror_url = kBuiltinGitMirror;
    request.launcher_directory = request.data_space_root;
    const auto plan = plan_install(request, {}, true, false);
    const auto fetch = plan.find(InstallStage::kFetchSource);
    const auto checkout = plan.find(InstallStage::kCheckoutVersion);
    STSYNC_CHECK(fetch && checkout);
    STSYNC_CHECK(fetch->arguments.front() == "fetch");
    STSYNC_CHECK(fetch->arguments.back() == "+refs/heads/*:refs/remotes/origin/*");
    STSYNC_CHECK(checkout->arguments.size() == 3);
    STSYNC_CHECK(checkout->arguments[0] == "merge");
    STSYNC_CHECK(checkout->arguments[1] == "--ff-only");
}
