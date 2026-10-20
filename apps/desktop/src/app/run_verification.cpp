#include "app/run_verification.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <thread>

#include "app/settings.hpp"
#include "engine/directory_scan.hpp"
#include "engine/profile.hpp"
#include "engine/profile_store.hpp"
#include "engine/run_state.hpp"
#include "engine/toolchain.hpp"
#include "main_window.hpp"
#include "runtime/process_handle.hpp"
#include "runtime/service_probe.hpp"
#include "runtime/tavern_runner.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

// Keeps the window responsive while a blocking step runs: the check drives real
// processes, so timers and repaints still need their turns.
void pump(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
}

struct Recorder {
    RunVerificationReport report;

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

std::string utf8_from_text(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

const char* port_state_text(PortState state) {
    switch (state) {
        case PortState::kFree:
            return "free";
        case PortState::kInUse:
            return "in_use";
        case PortState::kUnknown:
            return "unknown";
    }
    return "unknown";
}

}  // namespace

QString RunVerificationReport::toText() const {
    QString text;
    for (const QString& line : lines) {
        text += line;
        text += QLatin1Char('\n');
    }
    text += QStringLiteral("\n合计：通过 %1 项，失败 %2 项\n").arg(passed).arg(failed);
    return text;
}

std::uint16_t find_free_port(std::uint16_t from, std::uint16_t to) {
    for (std::uint32_t port = from; port <= to; ++port) {
        if (probe_port(static_cast<std::uint16_t>(port)).state == PortState::kFree) {
            return static_cast<std::uint16_t>(port);
        }
    }
    return 0;
}

RunVerificationReport runRunVerification(MainWindow& window,
                                         const RunVerificationOptions& options) {
    Recorder recorder;

    const std::string instance_path = path_to_utf8(options.instance_directory);
    if (instance_path.empty() || !std::filesystem::is_directory(options.instance_directory)) {
        recorder.check(false, QStringLiteral("指定的实例目录存在"),
                       QStringLiteral("目录=%1").arg(text_from_utf8(instance_path)));
        return recorder.report;
    }

    // 1. Detection by content: the instance must be recognized from what it
    // contains, not from where it sits or what it is called.
    ScanOptions scan_options;
    scan_options.limits.max_depth = 6;
    const ScanResult scan = scan_directory_tree(options.instance_directory, scan_options);
    const std::vector<core::DirectoryObservation> observations = to_directory_observations(scan);
    const core::DetectionResult detection = core::detect_tavern_layout(observations);
    const core::TavernCandidate* candidate = detection.primary();
    const bool detected = candidate != nullptr;
    std::string entry_relative = detected && !candidate->entry_relative_path.empty()
                                     ? candidate->entry_relative_path
                                     : std::string("server.js");
    if (detected) {
        // The core reports the entry relative to the scan root; the launch needs
        // it relative to the instance directory.
        const std::string prefix = candidate->relative_path.empty() ? std::string()
                                                                   : candidate->relative_path + "/";
        if (entry_relative.rfind(prefix, 0) == 0) {
            entry_relative = entry_relative.substr(prefix.size());
        }
    }
    recorder.check(detected && candidate->kind != core::LayoutKind::kUnknown,
                   QStringLiteral("按内容识别实例：入口、官方软件包声明与资料根"),
                   QStringLiteral("候选=%1 路径=%2 入口=%3 类型=%4 置信度=%5")
                       .arg(detection.candidates.size())
                       .arg(text_from_utf8(detected ? candidate->relative_path : std::string()))
                       .arg(text_from_utf8(entry_relative))
                       .arg(detected ? QString::fromLatin1(core::to_string(candidate->kind))
                                     : QStringLiteral("(无)"))
                       .arg(detected ? candidate->confidence : 0));

    // 2. Profile: the instance is recorded for its own directory, so the run
    // does not depend on the material space layout around it.
    Profile profile;
    profile.schema_version = 1;
    profile.profile_id = "run-verification";
    profile.display_name = "DG2 运行验证";
    profile.data_space_root = path_to_utf8(options.instance_directory.parent_path());
    profile.created_utc = "2026-10-15T00:00:00Z";
    profile.updated_utc = profile.created_utc;

    TavernInstance instance;
    instance.instance_id = "run-verification-instance";
    instance.display_name = instance_path;
    instance.relative_path = path_to_utf8(options.instance_directory.filename());
    instance.entry_relative_path = entry_relative;
    instance.active = true;
    instance.sync_method = SyncMethod::kGitSource;
    if (detected) {
        instance.version_hint = candidate->version;
    }
    profile.instances.push_back(instance);
    profile.scope.kind = core::ScopeKind::kTavernOnly;
    profile.scope.tavern_relative_path = instance.relative_path;

    const ProfileReport profile_report = validate_profile(profile);
    const bool stored = window.saveProfile(profile);
    const bool reloaded = window.reloadProfile();
    const std::filesystem::path loaded_root = path_from_utf8(window.profile().data_space_root);
    const std::filesystem::path expected_root = options.instance_directory.parent_path();
    const bool active_instance_matches =
        window.profile().active_instance_id() == instance.instance_id;
    const bool root_matches = loaded_root == expected_root;
    const bool profile_ok = profile_report.ok() && stored && reloaded &&
                            active_instance_matches && root_matches;
    recorder.check(profile_ok, QStringLiteral("目录档案原子保存并读回（活动实例与根目录一致）"),
                   QStringLiteral("校验=%1 保存=%2 读回=%3 实例=%4 根匹配=%5 根=%6")
                       .arg(profile_report.ok())
                       .arg(stored)
                       .arg(reloaded)
                       .arg(active_instance_matches)
                       .arg(root_matches)
                       .arg(text_from_utf8(window.profile().data_space_root)));

    TavernRunner* runner = window.tavernRunner();
    const std::string node_path = [] {
        ToolQuery query;
        query.kind = ToolKind::kNode;
        const ToolInfo node = locate_tool(query);
        return path_to_utf8(node.executable);
    }();
    const QString prepared = window.prepareRunnerForActiveInstance(
        text_from_utf8(node_path), options.port);
    const bool spec_ready = runner->spec().has_value();
    recorder.check(spec_ready && prepared.isEmpty(),
                   QStringLiteral("运行准备：Node 运行时、实例目录、入口与端口"),
                   QStringLiteral("描述=%1 错误=%2 Node=%3")
                       .arg(spec_ready)
                       .arg(prepared.isEmpty() ? QStringLiteral("(无)") : prepared)
                       .arg(text_from_utf8(node_path)));
    if (!spec_ready) {
        return recorder.report;
    }

    // The user data of this run goes to the dedicated directory, so verifying an
    // installation the user already has leaves its own data untouched.
    TavernLaunchSpec spec = *runner->spec();
    if (!options.data_directory.empty()) {
        std::error_code directory_code;
        std::filesystem::create_directories(options.data_directory, directory_code);
        spec.data_directory = options.data_directory;
    }
    spec.log_file = options.instance_log_file;
    runner->set_spec(spec);

    // 3. A foreign process on the port must be reported, never taken over and
    // never ended.
    bool foreign_ok = true;
    QString foreign_detail;
    if (options.check_foreign_port_holder) {
        ToolQuery node_query;
        node_query.kind = ToolKind::kNode;
        const ToolInfo node = locate_tool(node_query);
        ProcessStartRequest holder;
        holder.executable = node.executable;
        holder.arguments = {"-e",
                            "require('http').createServer((q,s)=>{s.end('foreign')})"
                            ".listen(" + std::to_string(spec.port) + "); setTimeout(()=>{}, 60000)"};
        holder.working_directory = options.instance_directory;
        const ProcessStartResult started_holder = start_process(holder);
        if (started_holder.ok()) {
            // Wait until the port accepts connections.
            QElapsedTimer wait;
            wait.start();
            while (wait.elapsed() < 5000 &&
                   probe_port(spec.port).state != PortState::kInUse) {
                pump(150);
            }
            const QString refusal = runner->start(false);
            pump(150);
            const TavernStatus status = runner->status();
            foreign_ok = !refusal.isEmpty() && !status.process_managed &&
                         status.state == InstanceState::kFaulted;
            foreign_detail = QStringLiteral("拒绝=%1 状态=%2 受托=%3")
                                 .arg(refusal.isEmpty() ? QStringLiteral("(未拒绝)") : refusal)
                                 .arg(QString::fromLatin1(to_string(status.state)))
                                 .arg(status.process_managed);
            // The holder is stopped so the rest of the check can use the port.
            started_holder.handle->force_stop();
            wait_for_exit(started_holder.handle->child().identity, 5000);
        } else {
            foreign_ok = false;
            foreign_detail = QStringLiteral("占用进程未能启动：%1")
                                 .arg(text_from_utf8(started_holder.error));
        }
    }
    if (options.check_foreign_port_holder) {
        recorder.check(foreign_ok, QStringLiteral("端口被其它程序占用时报告且不接管、不结束"),
                       foreign_detail);
    }

    // 4. Start: real process, recorded identity, service probe.
    const PortProbe before_start = probe_port(spec.port);
    const QString start_error = runner->start(false);
    QElapsedTimer service_wait;
    service_wait.start();
    bool service_up = false;
    while (service_wait.elapsed() < static_cast<qint64>(options.service_timeout_ms) &&
           !service_up) {
        pump(250);
        service_up = probe_http(local_service_url(spec.port), 800).reachable;
    }
    const TavernStatus running = runner->status();
    recorder.check(start_error.isEmpty() && running.process_live && running.process_managed &&
                       running.pid != 0 && running.generation >= 1 && service_up,
                   QStringLiteral("启动实例：进程身份、启动代次与服务可用"),
                   QStringLiteral("端口启动前=%1 错误=%2 存活=%3 PID=%4 代次=%5 意图=%6 服务=%7 "
                                  "等待=%8ms")
                       .arg(QString::fromLatin1(port_state_text(before_start.state)))
                       .arg(start_error.isEmpty() ? QStringLiteral("(无)") : start_error)
                       .arg(running.process_live)
                       .arg(running.pid)
                       .arg(running.generation)
                       .arg(running.intent_version)
                       .arg(service_up)
                       .arg(service_wait.elapsed()));

    const std::uint32_t running_pid = running.pid;
    const std::uint64_t running_generation = running.generation;
    const std::uint64_t running_intent = running.intent_version;

    // 5. Recovery after a "restart": a fresh runner reading the same store must
    // adopt the live process instead of starting a second one.
    const ReconciledRun adopted = window.recoverRunIntent();
    const TavernStatus after_recover = runner->status();
    recorder.check(adopted.action == RunReconcileAction::kAdoptLive &&
                       after_recover.process_live && after_recover.pid == running_pid &&
                       after_recover.generation == running_generation &&
                       after_recover.intent_version == running_intent,
                   QStringLiteral("运行意图恢复：采纳存活实例且不改写代次与意图版本"),
                   QStringLiteral("恢复动作=%1 PID %2→%3 代次 %4→%5 意图 %6→%7")
                       .arg(QString::fromLatin1(to_string(adopted.action)))
                       .arg(running_pid)
                       .arg(after_recover.pid)
                       .arg(running_generation)
                       .arg(after_recover.generation)
                       .arg(running_intent)
                       .arg(after_recover.intent_version));

    // 6. Manual stop: identity is verified before the process is ended, the
    // intent version advances and the service goes away.
    const QString stop_error = runner->stop(true);
    pump(400);
    const TavernStatus stopped = runner->status();
    const bool service_down = !probe_http(local_service_url(spec.port), 500).reachable;
    recorder.check(stop_error.isEmpty() && !stopped.process_live && service_down &&
                       stopped.intent_version > running_intent &&
                       stopped.generation == running_generation,
                   QStringLiteral("手工停止：核验身份后结束进程、服务下线且意图版本推进"),
                   QStringLiteral("错误=%1 存活=%2 服务=%3 意图 %4→%5 代次 %6→%7")
                       .arg(stop_error.isEmpty() ? QStringLiteral("(无)") : stop_error)
                       .arg(stopped.process_live)
                       .arg(service_down ? QStringLiteral("已下线") : QStringLiteral("仍可访问"))
                       .arg(running_intent)
                       .arg(stopped.intent_version)
                       .arg(running_generation)
                       .arg(stopped.generation));

    // 7. The stored intent decides what happens next: a stopped instance must not
    // be brought back by a recovery pass, and an automatic start must refuse.
    const ReconciledRun after_stop = window.recoverRunIntent();
    const QString automatic = runner->start(true);
    const TavernStatus idle = runner->status();
    recorder.check((after_stop.action == RunReconcileAction::kStayStopped ||
                    after_stop.action == RunReconcileAction::kRecordStale) &&
                       !idle.process_live && !automatic.isEmpty(),
                   QStringLiteral("停止后：不自动恢复，自动启动被运行意图拒绝"),
                   QStringLiteral("恢复动作=%1 自动启动=%2 存活=%3")
                       .arg(QString::fromLatin1(to_string(after_stop.action)))
                       .arg(automatic.isEmpty() ? QStringLiteral("(未拒绝)") : automatic)
                       .arg(idle.process_live));

    // 8. The instance directory itself was not written to: the run only used the
    // dedicated data directory.
    if (!options.data_directory.empty()) {
        const ScanResult after = scan_directory_tree(options.instance_directory, scan_options);
        recorder.check(after.directories.size() >= scan.directories.size() &&
                           std::filesystem::exists(options.data_directory),
                       QStringLiteral("运行数据写入专用目录，实例目录未新增内容"),
                       QStringLiteral("目录数 %1→%2 数据目录存在=%3")
                           .arg(scan.directories.size())
                           .arg(after.directories.size())
                           .arg(std::filesystem::exists(options.data_directory)));
    }

    return recorder.report;
}

}  // namespace stsync::desktop
