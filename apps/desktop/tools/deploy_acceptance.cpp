// DG6 end-to-end acceptance: deploy gate, transactional deployment and recovery.
//
// The tool owns a dedicated acceptance directory (it must live under the
// repository build directory) and starts one real managed Node instance through
// TavernRunner on a free loopback port. It then walks the gate and deployment
// steps in order:
//
//   running without a save confirmation      -> blocked, target unchanged
//   running without a maintenance pause      -> blocked, next step asks to pause
//   manual stop through TavernRunner         -> intent version advances
//   matching maintenance pause confirmation  -> gate passes
//   transactional deployment                  -> backup, digest, journal, receipt,
//                                                consensus for the verified item
//   restart with a new generation             -> old pause and intent stamp fail
//   interrupted journal                      -> recover_transaction restores it
//   repeat and conflict                       -> idempotent / conflict
//
// Every check is written to checks.txt in the evidence directory. The exit code
// is non-zero when a check fails, so the acceptance run cannot be reported as a
// pass by accident.

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QThread>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "engine/deploy_gate.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "runtime/deployment_controller.hpp"
#include "runtime/run_store.hpp"
#include "runtime/service_probe.hpp"
#include "runtime/tavern_runner.hpp"
#include "stsync/core/consensus.hpp"
#include "stsync/core/sha256.hpp"

namespace {

namespace fs = std::filesystem;

using stsync::core::Baseline;
using stsync::core::sha256_hex;
using stsync::desktop::DeployGateDecision;
using stsync::desktop::DeployGateCheckKind;
using stsync::desktop::DeployGateCheckStatus;
using stsync::desktop::DeployGateInput;
using stsync::desktop::DeployGateResult;
using stsync::desktop::DeployInstancePhase;
using stsync::desktop::DeploymentOptions;
using stsync::desktop::DeploymentReceipt;
using stsync::desktop::DeploymentStatus;
using stsync::desktop::InstanceState;
using stsync::desktop::InstanceSnapshot;
using stsync::desktop::MaintenancePauseConfirmation;
using stsync::desktop::PortState;
using stsync::desktop::RunIntent;
using stsync::desktop::RunStore;
using stsync::desktop::SaveConfirmation;
using stsync::desktop::TavernLaunchSpec;
using stsync::desktop::TavernRunner;
using stsync::desktop::TavernStatus;
using stsync::desktop::ToolInfo;
using stsync::desktop::ToolKind;
using stsync::desktop::ToolQuery;
using stsync::desktop::TxEntry;
using stsync::desktop::TxHeader;
using stsync::desktop::TxPhase;

std::string utc_now() {
    const std::time_t seconds = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&parts, &seconds);
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

std::string read_text(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return text;
}

void write_text(const fs::path& file, const std::string& content) {
    std::error_code code;
    fs::create_directories(file.parent_path(), code);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream << content;
}

bool file_equals(const fs::path& file, const std::string& expected) {
    std::error_code code;
    if (!fs::is_regular_file(file, code)) {
        return false;
    }
    return read_text(file) == expected;
}

bool wait_for(const std::function<bool()>& predicate, int timeout_ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_ms) {
        QCoreApplication::processEvents();
        if (predicate()) {
            return true;
        }
        QThread::msleep(20);
    }
    QCoreApplication::processEvents();
    return predicate();
}

bool path_within(const fs::path& root, const fs::path& target) {
    auto root_component = root.begin();
    auto target_component = target.begin();
    for (; root_component != root.end(); ++root_component, ++target_component) {
        if (target_component == target.end() || *root_component != *target_component) {
            return false;
        }
    }
    return true;
}

std::string lower_text(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

// The acceptance directory must stay inside the repository build tree; a run
// against a user material space is exactly what this tool must never do.
bool under_build_directory(const fs::path& path) {
    for (const fs::path& component : path) {
        if (lower_text(stsync::desktop::path_to_utf8(component)) == "build") {
            return true;
        }
    }
    return false;
}

DeployInstancePhase phase_of(InstanceState state) {
    switch (state) {
        case InstanceState::kUnconfigured:
            return DeployInstancePhase::kUnconfigured;
        case InstanceState::kPreparing:
            return DeployInstancePhase::kPreparing;
        case InstanceState::kStopped:
            return DeployInstancePhase::kStopped;
        case InstanceState::kStarting:
            return DeployInstancePhase::kStarting;
        case InstanceState::kRunning:
            return DeployInstancePhase::kRunning;
        case InstanceState::kMaintenancePaused:
            return DeployInstancePhase::kMaintenancePaused;
        case InstanceState::kStopping:
            return DeployInstancePhase::kStopping;
        case InstanceState::kFaulted:
            return DeployInstancePhase::kFaulted;
        case InstanceState::kHostUnavailable:
            return DeployInstancePhase::kHostUnavailable;
    }
    return DeployInstancePhase::kUnconfigured;
}

std::string state_text(InstanceState state) {
    return stsync::desktop::instance_state_label(state).toStdString();
}

std::string status_text(const TavernStatus& status) {
    return state_text(status.state) + (status.process_live ? "，进程存活" : "，无进程") +
           (status.service_reachable ? "，服务可达" : "，服务不可达") + "，启动代次 " +
           std::to_string(status.generation) + "，运行意图版本 " +
           std::to_string(status.intent_version);
}

InstanceSnapshot snapshot_of(TavernRunner& runner) {
    const TavernStatus status = runner.refresh();
    InstanceSnapshot snapshot;
    snapshot.phase = phase_of(status.state);
    snapshot.process_live = status.process_live;
    snapshot.service_reachable = status.service_reachable;
    snapshot.generation = status.generation;
    snapshot.intent_version = status.intent_version;
    snapshot.intent = runner.intent().intent;
    snapshot.detail = status.detail;
    return snapshot;
}

class Checks {
public:
    void check(bool ok, const std::string& name, const std::string& detail = {}) {
        std::string line = std::string(ok ? "[通过] " : "[失败] ") + name;
        if (!detail.empty()) {
            line += " — " + detail;
        }
        lines_.push_back(line);
        std::printf("%s\n", line.c_str());
        if (ok) {
            ++passed_;
        } else {
            ++failed_;
        }
    }

    bool write(const fs::path& file) const {
        std::string text;
        for (const std::string& line : lines_) {
            text += line;
            text += "\n";
        }
        text += std::string("通过 ") + std::to_string(passed_) + " 项，失败 " +
                std::to_string(failed_) + " 项\n";
        std::error_code code;
        fs::create_directories(file.parent_path(), code);
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        if (!stream) {
            return false;
        }
        stream << text;
        return static_cast<bool>(stream);
    }

    int passed() const { return passed_; }
    int failed() const { return failed_; }

private:
    std::vector<std::string> lines_;
    int passed_{0};
    int failed_{0};
};

using stsync::desktop::append_tx_entry;
using stsync::desktop::append_tx_header;
using stsync::desktop::backup_path_for;
using stsync::desktop::check_run_intent_unchanged;
using stsync::desktop::deployment_journal_path;
using stsync::desktop::deployment_receipt_path;
using stsync::desktop::evaluate_deploy_gate;
using stsync::desktop::execute_deployment;
using stsync::desktop::load_deployment_receipt;
using stsync::desktop::locate_tool;
using stsync::desktop::observe_target_space;
using stsync::desktop::path_from_utf8;
using stsync::desktop::path_to_utf8;
using stsync::desktop::probe_port;
using stsync::desktop::read_tx_journal;
using stsync::desktop::recover_deployment;
using stsync::desktop::staging_file_path;
using stsync::desktop::tx_backup_root;
using stsync::desktop::tx_staging_root;

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    const QStringList arguments = application.arguments();
    if (arguments.size() != 2) {
        std::fprintf(stderr, "用法: stsync_deploy_acceptance <证据目录（位于仓库 build 下）>\n");
        return 2;
    }
    std::error_code code;
    const fs::path evidence =
        fs::absolute(path_from_utf8(arguments[1].toStdString()), code).lexically_normal();
    if (code || !under_build_directory(evidence)) {
        std::fprintf(stderr, "证据目录必须位于仓库 build 目录下: %s\n",
                     path_to_utf8(evidence).c_str());
        return 2;
    }
    const fs::path work = evidence / "work";
    fs::remove_all(work, code);
    fs::create_directories(work / "instance", code);
    fs::create_directories(work / "staging", code);
    fs::create_directories(work / "material", code);
    fs::create_directories(work / "runs", code);
    fs::create_directories(work / "logs", code);

    Checks checks;
    checks.check(under_build_directory(evidence), "验收目录位于仓库 build 下",
                 path_to_utf8(evidence));
    checks.check(fs::is_directory(work), "专用验收目录已重建", path_to_utf8(work));

    ToolQuery query;
    query.kind = ToolKind::kNode;
    const ToolInfo node = locate_tool(query);
    checks.check(node.ok(), "定位专用 Node 运行组件",
                 node.ok() ? path_to_utf8(node.executable) : "未在 PATH 或已知位置找到 Node");
    if (!node.ok()) {
        checks.write(evidence / "checks.txt");
        std::printf("通过 %d 项，失败 %d 项\n", checks.passed(), checks.failed());
        return 1;
    }

    // The ephemeral range of this host can contain excluded reservations, so the
    // port is taken from a real loopback bind on port 0 instead of a guessed
    // number. The listener is closed immediately; the managed instance binds it
    // next and the run fails visibly if another program wins the race.
    std::uint16_t port = 0;
    {
        QTcpServer probe_listener;
        if (probe_listener.listen(QHostAddress::LocalHost, 0)) {
            port = probe_listener.serverPort();
            probe_listener.close();
        }
    }
    checks.check(port != 0, "通过本地绑定选择专用空闲端口", std::to_string(port));
    if (port == 0) {
        checks.write(evidence / "checks.txt");
        std::printf("通过 %d 项，失败 %d 项\n", checks.passed(), checks.failed());
        return 1;
    }

    const std::string service_script =
        "const http = require('http');\n"
        "const port = Number(process.argv[2]);\n"
        "const server = http.createServer((request, response) => {\n"
        "  response.writeHead(200, {'Content-Type': 'text/plain; charset=utf-8'});\n"
        "  response.end('dg6-ok');\n"
        "});\n"
        "server.listen(port, '127.0.0.1');\n";
    write_text(work / "instance" / "service.js", service_script);

    RunStore store(work / "runs");
    TavernRunner runner(store);
    TavernLaunchSpec spec;
    spec.instance_id = "dg6-node-minimal";
    spec.instance_directory = work / "instance";
    spec.executable = node.executable;
    spec.arguments = {"service.js", std::to_string(port)};
    spec.port = port;
    spec.entry_relative_path = "service.js";
    spec.log_file = work / "logs" / "instance.log";
    runner.set_spec(spec);

    const fs::path material = work / "material";
    const fs::path target = material / path_from_utf8("tavern/data/dg6-sample.json");
    const std::string old_content = "{\"user\":\"old\"}\n";
    write_text(target, old_content);

    const QString start_error = runner.start(false);
    const bool running_ready = wait_for(
        [&runner]() {
            const TavernStatus status = runner.refresh();
            return status.state == InstanceState::kRunning && status.service_reachable;
        },
        12000);
    const InstanceSnapshot running_snapshot = snapshot_of(runner);
    checks.check(start_error.isEmpty() && running_ready, "专用 Node 实例启动且服务可达",
                 status_text(runner.status()));
    checks.check(running_snapshot.process_live && running_snapshot.service_reachable,
                 "运行中快照包含进程存活与服务可达", status_text(runner.status()));
    if (!running_ready) {
        if (runner.status().process_live) {
            runner.stop(true);
        }
        checks.write(evidence / "checks.txt");
        std::printf("通过 %d 项，失败 %d 项\n", checks.passed(), checks.failed());
        return 1;
    }

    const std::string task_id = "dg6-task-primary";
    const std::string sample_content =
        "{\"dg6\":\"phone-sample\",\"kind\":\"verified-staging\",\"version\":1}\n";
    const std::string sample_digest = sha256_hex(sample_content);
    const fs::path staged = work / "staging" / "dg6-sample.json";
    write_text(staged, sample_content);
    const std::string task_time = utc_now();
    const stsync::desktop::TargetSpaceFacts target_space =
        observe_target_space(path_to_utf8(material));
    checks.check(target_space.writable, "专用目标资料空间可写", path_to_utf8(material));

    const auto gate_input = [&](const InstanceSnapshot& instance, bool with_save, bool with_pause,
                                const std::string& identity, const std::string& staged_path,
                                const std::string& digest, std::uint64_t size,
                                const std::string& verified_utc,
                                const std::string& confirmed_utc) {
        DeployGateInput input;
        input.task.task_id = identity;
        input.task.device_pair = "dg6-device-phone";
        input.task.mapping_id = "dg6-mapping";
        input.task.mapping_relative_root = "tavern";
        input.task.relative_path = "data/dg6-sample.json";
        input.task.size_bytes = size;
        input.task.digest = digest;
        input.task.staged_content_path = staged_path;
        input.task.verified_utc = verified_utc;
        input.association.valid = true;
        input.association.device_authorized = true;
        input.association.mapping_enabled = true;
        input.association.mapping_id = "dg6-mapping";
        input.target_space = target_space;
        input.instance = instance;
        if (with_save) {
            input.save.present = true;
            input.save.saved = true;
            input.save.receipt_id = "dg6-save-1";
            input.save.task_id = identity;
            input.save.confirmed_utc = confirmed_utc;
        }
        if (with_pause) {
            input.pause.paused = true;
            input.pause.generation = instance.generation;
            input.pause.intent_version = instance.intent_version;
            input.pause.confirmed_utc = confirmed_utc;
        }
        return input;
    };

    const std::string staged_text = path_to_utf8(staged);

    // 1. Running without a save confirmation: the gate blocks before any write.
    const DeployGateInput running_no_save =
        gate_input(running_snapshot, false, false, task_id, staged_text, sample_digest,
                   sample_content.size(), task_time, task_time);
    const DeployGateResult gate_without_save = evaluate_deploy_gate(running_no_save);
    const auto* save_check = gate_without_save.find(DeployGateCheckKind::kSaveConfirmation);
    checks.check(gate_without_save.decision == DeployGateDecision::kBlocked &&
                     save_check != nullptr &&
                     save_check->status == DeployGateCheckStatus::kBlocked,
                 "运行中且无保存确认时闸门阻断",
                 save_check != nullptr ? save_check->detail : std::string());
    checks.check(file_equals(target, old_content) &&
                     !fs::exists(deployment_journal_path(material, task_id)) &&
                     !fs::exists(deployment_receipt_path(material, task_id)),
                 "无保存确认的阻断未写入目标、事务日志与回执");

    // 2. Saved but still running: the gate still blocks and asks for a pause.
    const DeployGateInput running_with_save =
        gate_input(running_snapshot, true, false, task_id, staged_text, sample_digest,
                   sample_content.size(), task_time, utc_now());
    const DeployGateResult gate_without_pause = evaluate_deploy_gate(running_with_save);
    const auto* pause_check = gate_without_pause.find(DeployGateCheckKind::kMaintenancePause);
    checks.check(gate_without_pause.decision == DeployGateDecision::kBlocked &&
                     pause_check != nullptr &&
                     pause_check->status == DeployGateCheckStatus::kBlocked,
                 "运行中虽已保存确认但未维护暂停时闸门阻断",
                 pause_check != nullptr ? pause_check->detail : std::string());
    checks.check(pause_check != nullptr &&
                     pause_check->next_step.find("暂停") != std::string::npos,
                 "阻断下一步提示暂停服务",
                 pause_check != nullptr ? pause_check->next_step : std::string());
    DeploymentOptions blocked_options;
    blocked_options.data_space_root = material;
    const DeploymentReceipt blocked_attempt =
        execute_deployment(running_with_save, blocked_options);
    checks.check(blocked_attempt.status == DeploymentStatus::kBlocked &&
                     file_equals(target, old_content) &&
                     !fs::exists(deployment_journal_path(material, task_id)),
                 "被阻断的部署调用不写目标与事务");

    // 3. Manual stop through the run store: the intent version advances.
    const QString stop_error = runner.stop(true);
    const bool stopped = wait_for(
        [&runner]() {
            const TavernStatus status = runner.refresh();
            return status.state == InstanceState::kStopped && !status.process_live &&
                   !status.service_reachable;
        },
        12000);
    const InstanceSnapshot stopped_snapshot = snapshot_of(runner);
    checks.check(stop_error.isEmpty() && stopped, "通过 TavernRunner 手动停止实例",
                 status_text(runner.status()));
    checks.check(stopped_snapshot.intent_version > running_snapshot.intent_version,
                 "手动停止推进运行意图版本",
                 std::to_string(running_snapshot.intent_version) + " -> " +
                     std::to_string(stopped_snapshot.intent_version));
    checks.check(stopped_snapshot.generation == running_snapshot.generation,
                 "停止不改变启动代次", std::to_string(stopped_snapshot.generation));
    checks.check(stopped_snapshot.intent == RunIntent::kStopped, "用户运行意图为停止");

    InstanceSnapshot paused_snapshot = stopped_snapshot;
    paused_snapshot.phase = DeployInstancePhase::kMaintenancePaused;
    paused_snapshot.process_live = false;
    paused_snapshot.service_reachable = false;
    const std::string pause_time = utc_now();
    const DeployGateInput paused_input =
        gate_input(paused_snapshot, true, true, task_id, staged_text, sample_digest,
                   sample_content.size(), task_time, pause_time);
    const DeployGateResult paused_gate = evaluate_deploy_gate(paused_input);
    checks.check(paused_gate.decision == DeployGateDecision::kDeploy,
                 "维护暂停确认匹配代次与意图版本后闸门通过", paused_gate.summary);
    checks.check(paused_gate.stamp.generation == paused_snapshot.generation &&
                     paused_gate.stamp.intent_version == paused_snapshot.intent_version,
                 "闸门记录运行意图基线",
                 std::to_string(paused_gate.stamp.generation) + "/" +
                     std::to_string(paused_gate.stamp.intent_version));

    // 4. Transactional deployment of the verified staging task.
    Baseline baseline;
    baseline.mapping_id = "dg6-mapping";
    baseline.device_pair = "dg6-device-phone";
    DeploymentOptions options;
    options.data_space_root = material;
    options.baseline = &baseline;
    const auto stable_snapshot = [&paused_snapshot]() { return paused_snapshot; };
    const DeploymentReceipt deployed = execute_deployment(paused_input, options, stable_snapshot);
    checks.check(deployed.status == DeploymentStatus::kDeployed, "事务化部署成功",
                 stsync::desktop::to_string(deployed.status));
    checks.check(file_equals(target, sample_content), "目标内容为已校验暂存样本");
    checks.check(sha256_hex(read_text(target)) == sample_digest,
                 "目标文件摘要与登记摘要一致", sha256_hex(read_text(target)));
    checks.check(!deployed.items.empty() && deployed.items.front().post_verified,
                 "部署后摘要复验通过");
    const fs::path backup = deployed.items.empty()
                                ? fs::path()
                                : path_from_utf8(deployed.items.front().backup_path);
    checks.check(!backup.empty() && file_equals(backup, old_content), "旧目标内容已备份",
                 path_to_utf8(backup));
    const auto journal = read_tx_journal(deployment_journal_path(material, task_id));
    checks.check(journal.has_value() && journal->finished, "部署事务日志已结束");
    const auto receipt = load_deployment_receipt(material, task_id);
    checks.check(receipt.has_value() &&
                     receipt->status == DeploymentStatus::kDeployed &&
                     receipt->digest == sample_digest,
                 "部署回执可读且摘要一致", receipt.has_value() ? receipt->task_id : std::string());
    const auto baseline_entry = baseline.entries.find("data/dg6-sample.json");
    checks.check(baseline.entries.size() == 1 && baseline_entry != baseline.entries.end() &&
                     baseline_entry->second.content.digest.hex == sample_digest,
                 "共识只推进已验证的部署条目");

    // 5. A restart advances the generation and the intent version; the old
    // pause confirmation and the old intent stamp must not be accepted.
    const QString restart_error = runner.start(false);
    const bool restarted = wait_for(
        [&runner]() {
            const TavernStatus status = runner.refresh();
            return status.state == InstanceState::kRunning && status.service_reachable;
        },
        12000);
    const InstanceSnapshot running_again = snapshot_of(runner);
    checks.check(restart_error.isEmpty() && restarted, "重新启动实例并等待服务可达",
                 status_text(runner.status()));
    checks.check(running_again.generation > paused_snapshot.generation &&
                     running_again.intent_version > paused_snapshot.intent_version,
                 "重新启动推进启动代次与运行意图版本",
                 std::to_string(paused_snapshot.generation) + "/" +
                     std::to_string(paused_snapshot.intent_version) + " -> " +
                     std::to_string(running_again.generation) + "/" +
                     std::to_string(running_again.intent_version));
    std::string intent_detail;
    checks.check(!check_run_intent_unchanged(paused_gate.stamp, running_again, &intent_detail),
                 "旧运行意图基线不再匹配", intent_detail);
    const DeployGateInput stale_input =
        gate_input(running_again, true, true, task_id, staged_text, sample_digest,
                   sample_content.size(), task_time, utc_now());
    const DeployGateResult stale_gate = evaluate_deploy_gate(stale_input);
    checks.check(stale_gate.decision == DeployGateDecision::kBlocked,
                 "重新启动后旧暂停确认的部署请求被阻断", stale_gate.summary);
    const DeploymentReceipt stale_deploy =
        execute_deployment(stale_input, options, [&running_again]() { return running_again; });
    checks.check(stale_deploy.status == DeploymentStatus::kBlocked &&
                     file_equals(target, sample_content),
                 "旧部署请求未改写已部署目标");

    const QString second_stop = runner.stop(true);
    const bool stopped_again = wait_for(
        [&runner]() {
            const TavernStatus status = runner.refresh();
            return status.state == InstanceState::kStopped && !status.process_live;
        },
        12000);
    checks.check(second_stop.isEmpty() && stopped_again, "再次手动停止实例");
    InstanceSnapshot final_paused = snapshot_of(runner);
    final_paused.phase = DeployInstancePhase::kMaintenancePaused;

    // 6. Recovery of an interrupted transaction: the target is missing, the
    // backup and the uncommitted staging file are recorded.
    const std::string recovery_task = "dg6-recover";
    const std::string recovery_relative = "tavern/data/recovery-target.json";
    const fs::path recovery_target = material / path_from_utf8(recovery_relative);
    const std::string recovery_original = "{\"recovery\":\"original\"}\n";
    write_text(recovery_target, recovery_original);
    const fs::path recovery_journal = deployment_journal_path(material, recovery_task);
    TxHeader header;
    header.task_id = recovery_task;
    header.mapping_id = "dg6-mapping";
    header.device_pair = "dg6-device-phone";
    header.target_root = path_to_utf8(material);
    header.created_utc = utc_now();
    header.generation = final_paused.generation;
    const bool header_written = append_tx_header(recovery_journal, header);
    const fs::path recovery_backup =
        backup_path_for(tx_backup_root(material, recovery_task + "-deploy"), recovery_relative);
    write_text(recovery_backup, recovery_original);
    TxEntry backed_up;
    backed_up.path = recovery_relative;
    backed_up.action = "deploy_target";
    backed_up.phase = TxPhase::kBackedUp;
    backed_up.backup_path = path_to_utf8(recovery_backup);
    const bool backup_written = append_tx_entry(recovery_journal, header, backed_up);
    const fs::path recovery_staged =
        staging_file_path(tx_staging_root(material, recovery_task + "-deploy"), recovery_relative);
    write_text(recovery_staged, "interrupted-content");
    TxEntry staged_entry;
    staged_entry.path = recovery_relative;
    staged_entry.action = "deploy_target";
    staged_entry.phase = TxPhase::kStaged;
    staged_entry.staged_path = path_to_utf8(recovery_staged);
    staged_entry.digest =
        "0000000000000000000000000000000000000000000000000000000000000000";
    staged_entry.size_bytes = 19;
    const bool staged_written = append_tx_entry(recovery_journal, header, staged_entry);
    fs::remove(recovery_target, code);
    checks.check(header_written && backup_written && staged_written,
                 "构造未完成部署事务（已备份、已暂存、目标缺失）");
    const DeploymentReceipt recovery = recover_deployment(material, recovery_task);
    checks.check(recovery.status == DeploymentStatus::kRecovered,
                 "未完成事务恢复为一致状态", recovery.failure);
    checks.check(file_equals(recovery_target, recovery_original), "恢复从备份写回原内容");
    checks.check(!fs::exists(recovery_staged), "恢复清理未提交暂存内容");
    checks.check(file_equals(target, sample_content), "恢复不误删已完成部署内容");
    const auto recovery_receipt = load_deployment_receipt(material, recovery_task);
    checks.check(recovery_receipt.has_value() && recovery_receipt->recovered,
                 "恢复回执可读");

    // 7. Repeat and conflict with the same task identity.
    const std::size_t baseline_size = baseline.entries.size();
    const DeployGateInput repeat_input =
        gate_input(final_paused, true, true, task_id, staged_text, sample_digest,
                   sample_content.size(), task_time, utc_now());
    const DeploymentReceipt repeat =
        execute_deployment(repeat_input, options, [&final_paused]() { return final_paused; });
    checks.check(repeat.status == DeploymentStatus::kAlreadyDeployed,
                 "同任务同内容重复部署幂等", stsync::desktop::to_string(repeat.status));
    checks.check(baseline.entries.size() == baseline_size && file_equals(target, sample_content),
                 "重复部署不重复推进共识且目标不变");

    const std::string conflict_content = "{\"dg6\":\"different\",\"version\":2}\n";
    const fs::path conflict_staged = work / "staging" / "dg6-conflict.json";
    write_text(conflict_staged, conflict_content);
    const std::string conflict_verified = utc_now();
    const DeployGateInput conflict_input =
        gate_input(final_paused, true, true, task_id, path_to_utf8(conflict_staged),
                   sha256_hex(conflict_content), conflict_content.size(), conflict_verified,
                   utc_now());
    const DeploymentReceipt conflict =
        execute_deployment(conflict_input, options, [&final_paused]() { return final_paused; });
    checks.check(conflict.status == DeploymentStatus::kConflict,
                 "同任务不同内容报告冲突", conflict.failure);
    checks.check(file_equals(target, sample_content) &&
                     baseline.entries.size() == baseline_size,
                 "冲突不改写目标与共识");

    // 8. Every write stayed inside the dedicated acceptance directory.
    checks.check(path_within(work, target), "目标文件位于专用验收目录", path_to_utf8(target));
    checks.check(!backup.empty() && path_within(work, backup), "备份位于专用事务目录",
                 path_to_utf8(backup));
    checks.check(receipt.has_value() &&
                     path_within(work, path_from_utf8(receipt->receipt_path)),
                 "部署回执位于专用事务目录");
    checks.check(fs::exists(work / "logs" / "instance.log"), "实例输出写入专用日志",
                 path_to_utf8(work / "logs" / "instance.log"));
    checks.check(path_within(work, material) && fs::exists(target),
                 "全部写入限制在专用资料空间", path_to_utf8(material));

    if (runner.status().process_live) {
        runner.stop(true);
    }
    const bool written = checks.write(evidence / "checks.txt");
    if (!written) {
        std::printf("[失败] 无法写入 checks.txt\n");
        return 1;
    }
    std::printf("通过 %d 项，失败 %d 项\n", checks.passed(), checks.failed());
    return checks.failed() == 0 ? 0 : 1;
}