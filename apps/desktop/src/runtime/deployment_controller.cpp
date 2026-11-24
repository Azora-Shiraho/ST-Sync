#include "runtime/deployment_controller.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "engine/executor.hpp"
#include "engine/baseline_store.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

constexpr const char* kDeploymentAction = "deploy_target";
constexpr const char* kDeploymentJournalSuffix = "-deploy";
constexpr const char* kReceiptDirectory = "deployments";
constexpr std::uint32_t kReceiptSchemaVersion = 1;

std::string utc_now() {
    const std::time_t seconds = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    if (gmtime_s(&parts, &seconds) != 0) return {};
#else
    if (gmtime_r(&seconds, &parts) == nullptr) return {};
#endif
    char buffer[32] = {};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &parts) == 0) return {};
    return buffer;
}

std::string lower_digest(std::string value) {
    for (char& character : value) {
        if (character >= 'A' && character <= 'F') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return value;
}

// True when "target" is "root" itself or lies below it. Compared component by
// component, so a string prefix cannot be mistaken for directory containment.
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

bool hash_file(const fs::path& file, std::uint64_t* size_bytes, std::string* digest,
               std::string* error, std::optional<std::uint64_t> maximum = std::nullopt) {
    std::error_code code;
    if (!fs::is_regular_file(file, code)) {
        if (error != nullptr) {
            *error = "文件不存在: " + path_to_utf8(file);
        }
        return false;
    }
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        if (error != nullptr) {
            *error = "无法打开文件: " + path_to_utf8(file);
        }
        return false;
    }
    core::Sha256 hasher;
    std::vector<char> buffer(1u << 20);
    std::uint64_t total = 0;
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = stream.gcount();
        if (got <= 0) {
            break;
        }
        if (maximum && static_cast<std::uint64_t>(got) > *maximum - total) return false;
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
        total += static_cast<std::uint64_t>(got);
    }
    if (stream.bad()) {
        if (error != nullptr) {
            *error = "读取文件时出错: " + path_to_utf8(file);
        }
        return false;
    }
    *size_bytes = total;
    *digest = core::to_lower_hex(hasher.finish());
    return true;
}

// Copies one file while hashing it. The staged file is the only file written
// before the replacement, so a failure here leaves the target untouched.
bool stream_copy(const fs::path& source, const fs::path& destination, std::size_t chunk_bytes,
                 std::uint64_t* size_bytes, std::string* digest, std::string* error) {
    std::error_code code;
    fs::create_directories(destination.parent_path(), code);
    if (code) {
        if (error != nullptr) {
            *error = "无法创建暂存目录: " + path_to_utf8(destination.parent_path());
        }
        return false;
    }
    std::ifstream input(source, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "无法打开暂存内容: " + path_to_utf8(source);
        }
        return false;
    }
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        if (error != nullptr) {
            *error = "无法写入事务暂存文件: " + path_to_utf8(destination);
        }
        return false;
    }
    core::Sha256 hasher;
    std::vector<char> buffer(chunk_bytes == 0 ? (1u << 20) : chunk_bytes);
    std::uint64_t total = 0;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got <= 0) {
            break;
        }
        output.write(buffer.data(), got);
        if (!output) {
            if (error != nullptr) {
                *error = "写入事务暂存文件失败: " + path_to_utf8(destination);
            }
            return false;
        }
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
        total += static_cast<std::uint64_t>(got);
    }
    if (input.bad()) {
        if (error != nullptr) {
            *error = "读取暂存内容时出错: " + path_to_utf8(source);
        }
        return false;
    }
    output.flush();
    output.close();
    if (!output) {
        if (error != nullptr) {
            *error = "关闭事务暂存文件失败: " + path_to_utf8(destination);
        }
        return false;
    }
    *size_bytes = total;
    *digest = core::to_lower_hex(hasher.finish());
    return true;
}

// Replaces "target" with "staged" in one step from the caller's point of view.
// Windows refuses a rename onto an existing file, so MoveFileEx is used there;
// the previous content is already safe under the backup at that moment.
bool replace_with_staged(const fs::path& staged, const fs::path& target, std::string* error) {
    std::error_code code;
    fs::create_directories(target.parent_path(), code);

    std::error_code first_code;
    fs::rename(staged, target, first_code);
    if (!first_code) {
        return true;
    }
#if defined(_WIN32)
    if (MoveFileExW(staged.c_str(), target.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    if (error != nullptr) {
        *error = "无法原子替换目标文件: " + path_to_utf8(target);
    }
    return false;
#else
    if (error != nullptr) {
        *error = "无法替换目标文件: " + path_to_utf8(target);
    }
    return false;
#endif
}

bool write_text_atomic(const fs::path& file, const std::string& text, std::string* error) {
    std::error_code code;
    fs::create_directories(file.parent_path(), code);
    if (code) {
        if (error != nullptr) {
            *error = "无法创建回执目录: " + path_to_utf8(file.parent_path());
        }
        return false;
    }
    fs::path temporary = file;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            if (error != nullptr) {
                *error = "无法写入回执: " + path_to_utf8(temporary);
            }
            return false;
        }
        stream << text;
        stream.flush();
        const bool written = static_cast<bool>(stream);
        stream.close();
        if (!written) {
            fs::remove(temporary, code);
            if (error != nullptr) {
                *error = "写入回执失败: " + path_to_utf8(temporary);
            }
            return false;
        }
    }
    if (!replace_with_staged(temporary, file, error)) {
        fs::remove(temporary, code);
        return false;
    }
    return true;
}

std::string deployment_journal_id(const std::string& task_id) {
    return task_id + kDeploymentJournalSuffix;
}

const char* phase_code(DeployInstancePhase phase) {
    switch (phase) {
        case DeployInstancePhase::kUnconfigured:
            return "unconfigured";
        case DeployInstancePhase::kPreparing:
            return "preparing";
        case DeployInstancePhase::kStopped:
            return "stopped";
        case DeployInstancePhase::kStarting:
            return "starting";
        case DeployInstancePhase::kRunning:
            return "running";
        case DeployInstancePhase::kMaintenancePaused:
            return "maintenance_paused";
        case DeployInstancePhase::kStopping:
            return "stopping";
        case DeployInstancePhase::kFaulted:
            return "faulted";
        case DeployInstancePhase::kHostUnavailable:
            return "host_unavailable";
    }
    return "unknown";
}

std::optional<DeployInstancePhase> parse_phase_code(std::string_view text) {
    if (text == "unconfigured") return DeployInstancePhase::kUnconfigured;
    if (text == "preparing") return DeployInstancePhase::kPreparing;
    if (text == "stopped") return DeployInstancePhase::kStopped;
    if (text == "starting") return DeployInstancePhase::kStarting;
    if (text == "running") return DeployInstancePhase::kRunning;
    if (text == "maintenance_paused") return DeployInstancePhase::kMaintenancePaused;
    if (text == "stopping") return DeployInstancePhase::kStopping;
    if (text == "faulted") return DeployInstancePhase::kFaulted;
    if (text == "host_unavailable") return DeployInstancePhase::kHostUnavailable;
    return std::nullopt;
}

const char* consensus_outcome_code(core::ConsensusOutcome outcome) {
    return core::to_string(outcome);
}

std::optional<core::ConsensusOutcome> parse_consensus_outcome(std::string_view text) {
    if (text == "unchanged") return core::ConsensusOutcome::kUnchanged;
    if (text == "added") return core::ConsensusOutcome::kAdded;
    if (text == "updated") return core::ConsensusOutcome::kUpdated;
    if (text == "cleared") return core::ConsensusOutcome::kCleared;
    if (text == "rejected") return core::ConsensusOutcome::kRejected;
    return std::nullopt;
}

std::string receipt_text(const protocol::JsonValue& value) {
    return protocol::write_canonical(value) + "\n";
}

}  // namespace

const char* to_string(DeploymentStatus status) {
    switch (status) {
        case DeploymentStatus::kDeployed:
            return "deployed";
        case DeploymentStatus::kAlreadyDeployed:
            return "already_deployed";
        case DeploymentStatus::kBlocked:
            return "blocked";
        case DeploymentStatus::kFailed:
            return "failed";
        case DeploymentStatus::kAborted:
            return "aborted";
        case DeploymentStatus::kNeedsRecovery:
            return "needs_recovery";
        case DeploymentStatus::kConflict:
            return "conflict";
        case DeploymentStatus::kRecovered:
            return "recovered";
    }
    return "unknown";
}

std::optional<DeploymentStatus> parse_deployment_status(std::string_view text) {
    if (text == "deployed") return DeploymentStatus::kDeployed;
    if (text == "already_deployed") return DeploymentStatus::kAlreadyDeployed;
    if (text == "blocked") return DeploymentStatus::kBlocked;
    if (text == "failed") return DeploymentStatus::kFailed;
    if (text == "aborted") return DeploymentStatus::kAborted;
    if (text == "needs_recovery") return DeploymentStatus::kNeedsRecovery;
    if (text == "conflict") return DeploymentStatus::kConflict;
    if (text == "recovered") return DeploymentStatus::kRecovered;
    return std::nullopt;
}

std::filesystem::path deployment_journal_path(const std::filesystem::path& data_space_root,
                                              const std::string& task_id) {
    return tx_journal_path(data_space_root, deployment_journal_id(task_id));
}

std::filesystem::path deployment_receipt_path(const std::filesystem::path& data_space_root,
                                              const std::string& task_id) {
    return tx_work_root(data_space_root) / kReceiptDirectory / (task_id + ".json");
}

std::vector<std::filesystem::path> deployment_receipts(
    const std::filesystem::path& data_space_root) {
    std::vector<std::filesystem::path> result;
    const fs::path directory = tx_work_root(data_space_root) / kReceiptDirectory;
    std::error_code code;
    if (!fs::is_directory(directory, code) || code) {
        return result;
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() != ".json") {
            continue;
        }
        result.push_back(entry.path());
    }
    std::sort(result.begin(), result.end());
    return result;
}

protocol::JsonValue deployment_receipt_to_json(const DeploymentReceipt& receipt) {
    protocol::JsonObject object;
    object.emplace_back("schema_version",
                        protocol::JsonValue::integer(kReceiptSchemaVersion));
    object.emplace_back("task_id", protocol::JsonValue::string(receipt.task_id));
    object.emplace_back("source_task_id", protocol::JsonValue::string(receipt.source_task_id));
    object.emplace_back("scope_id", protocol::JsonValue::string(receipt.scope_id));
    object.emplace_back("device_pair", protocol::JsonValue::string(receipt.device_pair));
    object.emplace_back("mapping_id", protocol::JsonValue::string(receipt.mapping_id));
    protocol::set_int64(object, "generation", static_cast<std::int64_t>(receipt.generation));
    protocol::set_int64(object, "intent_version",
                        static_cast<std::int64_t>(receipt.intent_version));
    object.emplace_back("instance_phase",
                        protocol::JsonValue::string(phase_code(receipt.instance_phase)));
    object.emplace_back("target_space_root",
                        protocol::JsonValue::string(receipt.target_space_root));
    object.emplace_back("mapping_relative_root",
                        protocol::JsonValue::string(receipt.mapping_relative_root));
    object.emplace_back("relative_path", protocol::JsonValue::string(receipt.relative_path));
    object.emplace_back("target_relative_path",
                        protocol::JsonValue::string(receipt.target_relative_path));
    protocol::set_int64(object, "size_bytes", static_cast<std::int64_t>(receipt.size_bytes));
    object.emplace_back("digest", protocol::JsonValue::string(receipt.digest));
    object.emplace_back("started_utc", protocol::JsonValue::string(receipt.started_utc));
    object.emplace_back("finished_utc", protocol::JsonValue::string(receipt.finished_utc));
    object.emplace_back("status", protocol::JsonValue::string(to_string(receipt.status)));
    object.emplace_back("committed", protocol::JsonValue::boolean(receipt.committed));
    object.emplace_back("aborted", protocol::JsonValue::boolean(receipt.aborted));
    object.emplace_back("recovered", protocol::JsonValue::boolean(receipt.recovered));
    object.emplace_back("gate_summary", protocol::JsonValue::string(receipt.gate_summary));
    object.emplace_back("failure", protocol::JsonValue::string(receipt.failure));
    object.emplace_back("journal", protocol::JsonValue::string(receipt.journal));
    object.emplace_back("receipt_path", protocol::JsonValue::string(receipt.receipt_path));

    protocol::JsonArray items;
    for (const DeploymentItemResult& item : receipt.items) {
        protocol::JsonObject entry;
        entry.emplace_back("path", protocol::JsonValue::string(item.path));
        entry.emplace_back("status", protocol::JsonValue::string(to_string(item.status)));
        entry.emplace_back("post_verified", protocol::JsonValue::boolean(item.post_verified));
        entry.emplace_back("digest", protocol::JsonValue::string(item.digest));
        protocol::set_int64(entry, "size_bytes", static_cast<std::int64_t>(item.size_bytes));
        entry.emplace_back("backup_path", protocol::JsonValue::string(item.backup_path));
        entry.emplace_back("detail", protocol::JsonValue::string(item.detail));
        items.push_back(protocol::JsonValue::object(std::move(entry)));
    }
    object.emplace_back("items", protocol::JsonValue::array(std::move(items)));

    object.emplace_back("consensus_advanced",
                        protocol::JsonValue::boolean(receipt.consensus_advanced));
    protocol::JsonArray changes;
    for (const core::ConsensusChange& change : receipt.consensus_changes) {
        protocol::JsonObject entry;
        entry.emplace_back("path", protocol::JsonValue::string(change.path));
        entry.emplace_back("outcome",
                           protocol::JsonValue::string(consensus_outcome_code(change.outcome)));
        entry.emplace_back("reason", protocol::JsonValue::string(change.reason));
        changes.push_back(protocol::JsonValue::object(std::move(entry)));
    }
    object.emplace_back("consensus_changes", protocol::JsonValue::array(std::move(changes)));
    return protocol::JsonValue::object(std::move(object));
}

std::optional<DeploymentReceipt> deployment_receipt_from_json(
    const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    if (const protocol::JsonValue* schema = value.find("schema_version")) {
        if (schema->as_int(0) != static_cast<std::int64_t>(kReceiptSchemaVersion)) {
            return std::nullopt;
        }
    }
    DeploymentReceipt receipt;
    const auto read_string = [&value](const char* key, std::string fallback = {}) {
        if (const protocol::JsonValue* field = value.find(key)) {
            if (field->is_string()) {
                return std::string(field->as_string());
            }
        }
        return fallback;
    };
    receipt.task_id = read_string("task_id");
    receipt.source_task_id = read_string("source_task_id");
    receipt.scope_id = read_string("scope_id");
    receipt.device_pair = read_string("device_pair");
    receipt.mapping_id = read_string("mapping_id");
    receipt.generation =
        static_cast<std::uint64_t>(protocol::json_int64(value.find("generation"), 0));
    receipt.intent_version =
        static_cast<std::uint64_t>(protocol::json_int64(value.find("intent_version"), 0));
    if (const auto phase = parse_phase_code(read_string("instance_phase"))) {
        receipt.instance_phase = *phase;
    }
    receipt.target_space_root = read_string("target_space_root");
    receipt.mapping_relative_root = read_string("mapping_relative_root");
    receipt.relative_path = read_string("relative_path");
    receipt.target_relative_path = read_string("target_relative_path");
    receipt.size_bytes =
        static_cast<std::uint64_t>(protocol::json_int64(value.find("size_bytes"), 0));
    receipt.digest = read_string("digest");
    receipt.started_utc = read_string("started_utc");
    receipt.finished_utc = read_string("finished_utc");
    if (const auto status = parse_deployment_status(read_string("status"))) {
        receipt.status = *status;
    }
    if (const protocol::JsonValue* field = value.find("committed")) {
        receipt.committed = field->as_bool(false);
    }
    if (const protocol::JsonValue* field = value.find("aborted")) {
        receipt.aborted = field->as_bool(false);
    }
    if (const protocol::JsonValue* field = value.find("recovered")) {
        receipt.recovered = field->as_bool(false);
    }
    receipt.gate_summary = read_string("gate_summary");
    receipt.failure = read_string("failure");
    receipt.journal = read_string("journal");
    receipt.receipt_path = read_string("receipt_path");

    if (const protocol::JsonValue* items = value.find("items")) {
        if (items->is_array()) {
            for (const protocol::JsonValue& element : items->as_array()) {
                if (!element.is_object()) {
                    continue;
                }
                DeploymentItemResult item;
                if (const protocol::JsonValue* field = element.find("path")) {
                    item.path = std::string(field->as_string());
                }
                if (const protocol::JsonValue* field = element.find("status")) {
                    if (const auto status = parse_deployment_status(field->as_string())) {
                        item.status = *status;
                    }
                }
                if (const protocol::JsonValue* field = element.find("post_verified")) {
                    item.post_verified = field->as_bool(false);
                }
                if (const protocol::JsonValue* field = element.find("digest")) {
                    item.digest = std::string(field->as_string());
                }
                item.size_bytes = static_cast<std::uint64_t>(
                    protocol::json_int64(element.find("size_bytes"), 0));
                if (const protocol::JsonValue* field = element.find("backup_path")) {
                    item.backup_path = std::string(field->as_string());
                }
                if (const protocol::JsonValue* field = element.find("detail")) {
                    item.detail = std::string(field->as_string());
                }
                receipt.items.push_back(std::move(item));
            }
        }
    }

    if (const protocol::JsonValue* field = value.find("consensus_advanced")) {
        receipt.consensus_advanced = field->as_bool(false);
    }
    if (const protocol::JsonValue* changes = value.find("consensus_changes")) {
        if (changes->is_array()) {
            for (const protocol::JsonValue& element : changes->as_array()) {
                if (!element.is_object()) {
                    continue;
                }
                core::ConsensusChange change;
                if (const protocol::JsonValue* field = element.find("path")) {
                    change.path = std::string(field->as_string());
                }
                if (const protocol::JsonValue* field = element.find("outcome")) {
                    if (const auto outcome = parse_consensus_outcome(field->as_string())) {
                        change.outcome = *outcome;
                    }
                }
                if (const protocol::JsonValue* field = element.find("reason")) {
                    change.reason = std::string(field->as_string());
                }
                receipt.consensus_changes.push_back(std::move(change));
            }
        }
    }
    return receipt;
}

std::optional<DeploymentReceipt> load_deployment_receipt(
    const std::filesystem::path& data_space_root, const std::string& task_id) {
    const fs::path file = deployment_receipt_path(data_space_root, task_id);
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    protocol::JsonError error;
    const auto parsed = protocol::parse_json(buffer.str(), &error);
    if (!parsed) {
        return std::nullopt;
    }
    return deployment_receipt_from_json(*parsed);
}

namespace {

bool write_receipt_file(const fs::path& file, const DeploymentReceipt& receipt) {
    return write_text_atomic(file, receipt_text(deployment_receipt_to_json(receipt)), nullptr);
}

DeploymentStatus item_status_from_recovery(RecoveryAction action) {
    switch (action) {
        case RecoveryAction::kRestoredBackup:
        case RecoveryAction::kRemovedStaged:
        case RecoveryAction::kRecycledBack:
        case RecoveryAction::kNone:
            return DeploymentStatus::kRecovered;
        case RecoveryAction::kCompleted:
            return DeploymentStatus::kDeployed;
        case RecoveryAction::kNeedsAttention:
            return DeploymentStatus::kFailed;
    }
    return DeploymentStatus::kFailed;
}

}  // namespace

bool verify_paired_deployment_receipt(const DeploymentOptions& options,
                                      const StagedDeployTask& expected,
                                      const std::string& target_space_root,
                                      const std::string& target_relative_path) {
    if (options.data_space_root.empty() || !options.paired_write_scope_current ||
        !options.paired_write_scope_current() || expected.task_id.empty() ||
        expected.source_task_id.empty() || expected.scope_id.empty() || expected.mapping_id.empty() ||
        expected.device_pair.empty() || target_space_root.empty()) return false;
    const auto actual = load_deployment_receipt(options.data_space_root, expected.task_id);
    if (!actual || !actual->ok() || !actual->committed || actual->scope_id != expected.scope_id ||
        actual->source_task_id != expected.source_task_id || actual->device_pair != expected.device_pair ||
        actual->mapping_id != expected.mapping_id || actual->target_space_root != target_space_root ||
        actual->target_relative_path != target_relative_path || actual->relative_path != expected.relative_path ||
        actual->size_bytes != expected.size_bytes || lower_digest(actual->digest) != lower_digest(expected.digest))
        return false;
    const auto normalized = core::normalize_relative_path(target_relative_path, core::PathRules::windows());
    if (!normalized.ok() || normalized.path.value != target_relative_path) return false;
    const auto target = path_from_utf8(target_space_root) / path_from_utf8(target_relative_path);
    std::error_code code;
    if (!fs::is_regular_file(fs::symlink_status(target, code)) || code) return false;
    std::uint64_t size = 0;
    std::string digest;
    return hash_file(target, &size, &digest, nullptr, expected.size_bytes) &&
           size == expected.size_bytes && lower_digest(digest) == lower_digest(expected.digest) &&
           options.paired_write_scope_current();
}

DeploymentReceipt execute_deployment(const DeployGateInput& input,
                                     const DeploymentOptions& options,
                                     const DeploymentSnapshotProvider& snapshot,
                                     const DeploymentProgressFn& progress,
                                     const DeploymentCancelFn& cancelled) {
    DeploymentReceipt receipt;
    receipt.task_id = input.task.task_id;
    receipt.source_task_id = input.task.source_task_id.empty()
                                 ? input.task.task_id
                                 : input.task.source_task_id;
    receipt.scope_id = input.task.scope_id;
    receipt.device_pair = input.task.device_pair;
    receipt.mapping_id = input.task.mapping_id;
    receipt.generation = input.instance.generation;
    receipt.intent_version = input.instance.intent_version;
    receipt.instance_phase = input.instance.phase;
    receipt.target_space_root = input.target_space.root;
    receipt.size_bytes = input.task.size_bytes;
    receipt.digest = lower_digest(input.task.digest);
    receipt.started_utc = utc_now();

    const DeployGateResult gate = evaluate_deploy_gate(input);
    receipt.gate_summary = gate.summary;

    DeploymentItemResult item;
    item.path = input.task.relative_path;
    item.size_bytes = receipt.size_bytes;
    item.digest = receipt.digest;

    // The gate is the only entry point: a blocked gate returns before any write,
    // including the receipt file.
    if (!gate.deployable()) {
        receipt.status = DeploymentStatus::kBlocked;
        receipt.failure = gate.summary;
        receipt.finished_utc = receipt.started_utc;
        item.status = DeploymentStatus::kBlocked;
        item.detail = gate.next_step.empty() ? gate.summary : gate.next_step;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    receipt.mapping_relative_root = gate.mapping_relative_root;
    receipt.relative_path = gate.relative_path;
    receipt.target_relative_path = gate.target_relative_path;
    receipt.generation = gate.stamp.generation;
    receipt.intent_version = gate.stamp.intent_version;
    receipt.receipt_path =
        path_to_utf8(deployment_receipt_path(options.data_space_root, receipt.task_id));
    receipt.journal =
        path_to_utf8(deployment_journal_path(options.data_space_root, receipt.task_id));

    if (options.data_space_root.empty() || input.target_space.root.empty()) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "未设置事务数据空间根或目标资料空间根";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    // The controller repeats the containment check on its own: the gate already
    // normalised the path, but the only path the controller may write must be
    // provably below the supplied target root.
    const fs::path target_root = path_from_utf8(input.target_space.root).lexically_normal();
    const fs::path target_path = path_from_utf8(gate.target_absolute_path).lexically_normal();
    if (gate.target_relative_path.find("..") != std::string::npos ||
        !path_within(target_root, target_path)) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "目标路径越出目标资料空间根，拒绝部署";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    const bool paired = options.paired_expected_target.has_value();
    const auto paired_target_matches = [&target_path](const core::EntrySnapshot& expected) {
        std::error_code ec;
        const auto status = fs::symlink_status(target_path, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        if (status.type() == fs::file_type::not_found) return expected.state == core::EntryState::kDeleted;
        if (ec || !fs::is_regular_file(status) || !expected.has_identity()) return false;
        std::uint64_t size = 0;
        std::string digest;
        return fs::file_size(target_path, ec) == expected.content.size_bytes && !ec &&
               hash_file(target_path, &size, &digest, nullptr, expected.content.size_bytes) &&
               size == expected.content.size_bytes &&
               lower_digest(digest) == expected.content.digest.hex;
    };
    if (paired && (!snapshot || !options.paired_write_scope_current ||
        !options.paired_write_scope_current() || options.allow_group_bundle_replacements ||
        options.allow_settings_merge_replacement || options.baseline ||
        options.paired_expected_target->state == core::EntryState::kUnknown ||
        (options.paired_expected_target->is_present() && !options.paired_expected_target->has_identity()))) {
        receipt.status = DeploymentStatus::kBlocked;
        receipt.failure = "配对同步写入条件不可用";
        receipt.finished_utc = utc_now();
        item.status = receipt.status;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    const fs::path journal = deployment_journal_path(options.data_space_root, receipt.task_id);
    const fs::path receipt_file =
        deployment_receipt_path(options.data_space_root, receipt.task_id);
    const auto write_receipt = [&receipt_file, &receipt]() {
        return write_receipt_file(receipt_file, receipt);
    };

    // Idempotency and conflict: the task identity is the receipt identity.
    const auto existing = load_deployment_receipt(options.data_space_root, receipt.task_id);
    std::error_code code;
    if (existing) {
        const bool same_content =
            existing->committed && existing->device_pair == receipt.device_pair &&
            existing->mapping_id == receipt.mapping_id &&
            existing->target_relative_path == receipt.target_relative_path &&
            lower_digest(existing->digest) == receipt.digest &&
            existing->size_bytes == receipt.size_bytes;
        const auto paired_committed_content = core::EntrySnapshot::present(
            {receipt.size_bytes, core::ContentDigest::from_hex(receipt.digest), 0});
        const bool paired_repeat_ok = !paired ||
            (existing->scope_id == receipt.scope_id && existing->source_task_id == receipt.source_task_id &&
             existing->target_space_root == receipt.target_space_root &&
             options.paired_write_scope_current() && paired_target_matches(paired_committed_content));
        if (same_content && existing->ok() && paired_repeat_ok) {
            DeploymentReceipt repeat = *existing;
            repeat.status = DeploymentStatus::kAlreadyDeployed;
            repeat.failure.clear();
            if (!repeat.items.empty()) {
                repeat.items.front().detail = "该任务此前已部署且校验通过，本次不重复写入";
            }
            return repeat;
        }
        if (existing->committed) {
            receipt.status = DeploymentStatus::kConflict;
            receipt.failure =
                "同一任务身份已部署为不同内容（目标路径、大小或摘要不同），请使用新的任务身份";
            receipt.finished_utc = utc_now();
            item.status = DeploymentStatus::kConflict;
            item.detail = receipt.failure;
            receipt.items.push_back(std::move(item));
            return receipt;
        }
        if (fs::exists(journal, code) && !code) {
            const auto record = read_tx_journal(journal);
            if (!record || !record->finished) {
                receipt.status = DeploymentStatus::kNeedsRecovery;
                receipt.failure = "存在未完成的部署事务，请先执行恢复核对后再部署";
            } else {
                receipt.status = DeploymentStatus::kConflict;
                receipt.failure = "该任务存在已结束但未确认的部署事务，请先执行恢复核对";
            }
            receipt.finished_utc = utc_now();
            item.status = receipt.status;
            item.detail = receipt.failure;
            receipt.items.push_back(std::move(item));
            return receipt;
        }
    } else if (fs::exists(journal, code) && !code) {
        const auto record = read_tx_journal(journal);
        if (!record || !record->finished) {
            receipt.status = DeploymentStatus::kNeedsRecovery;
            receipt.failure = "存在未完成的部署事务，请先执行恢复核对后再部署";
        } else {
            receipt.status = DeploymentStatus::kConflict;
            receipt.failure = "该任务存在已结束但未确认的部署事务，请先执行恢复核对";
        }
        receipt.finished_utc = utc_now();
        item.status = receipt.status;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    // A backup is a recovery path, not conflict resolution. When the current
    // target differs from both the incoming bytes and the last shared baseline,
    // stop before creating a transaction so a concurrent local edit is kept.
    const core::BaselineEntry* previous =
        options.baseline != nullptr ? options.baseline->find(gate.relative_path) : nullptr;
    const bool settings_merge_replacement = options.allow_settings_merge_replacement &&
                                            gate.relative_path == "settings.json";
    std::error_code target_code;
    const bool target_exists = fs::exists(target_path, target_code);
    bool target_conflict = static_cast<bool>(target_code);
    std::string target_conflict_detail = target_conflict ? "无法核对目标文件状态" : std::string{};
    if (paired) {
        target_conflict = !paired_target_matches(*options.paired_expected_target);
        target_conflict_detail = target_conflict ? "目标文件已偏离本次同步计划" : std::string{};
    } else if (target_exists && !target_code) {
        if (!fs::is_regular_file(target_path, target_code) || target_code) {
            target_conflict = true;
            target_conflict_detail = "目标位置不是可核对的普通文件";
        } else {
            std::uint64_t current_size = 0;
            std::string current_digest;
            std::string read_error;
            if (!hash_file(target_path, &current_size, &current_digest, &read_error)) {
                target_conflict = true;
                target_conflict_detail = "无法读取目标文件进行冲突核对";
            } else {
                const bool matches_incoming = current_size == input.task.size_bytes &&
                                              lower_digest(current_digest) == receipt.digest;
                const bool matches_baseline = previous != nullptr &&
                                              previous->state == core::EntryState::kPresent &&
                                              previous->content.size_bytes == current_size &&
                                              lower_digest(previous->content.digest.hex) ==
                                                  lower_digest(current_digest);
                if (!matches_incoming && !matches_baseline &&
                    !options.allow_group_bundle_replacements && !settings_merge_replacement) {
                    target_conflict = true;
                    target_conflict_detail = previous == nullptr
                                                 ? "目标已有内容，但没有可比较的同步记录"
                                                 : "目标文件已在上次同步后修改";
                }
            }
        }
    } else if (!target_exists && !target_code && previous != nullptr &&
               !options.allow_group_bundle_replacements &&
               !settings_merge_replacement &&
               previous->state == core::EntryState::kPresent) {
        target_conflict = true;
        target_conflict_detail = "目标文件在上次同步后被删除";
    }
    if (target_conflict) {
        receipt.status = DeploymentStatus::kConflict;
        receipt.failure = target_conflict_detail + "，已阻止覆盖；暂存文件仍保留";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kConflict;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    const auto verify_intent = [&snapshot, &gate](std::string* detail) {
        if (!snapshot) {
            return true;
        }
        const InstanceSnapshot current = snapshot();
        return check_run_intent_unchanged(gate.stamp, current, detail);
    };

    // Intent re-check before the first write. A changed generation or intent
    // version means the user asked for something else; nothing is written.
    {
        std::string detail;
        if (!verify_intent(&detail)) {
            receipt.status = DeploymentStatus::kAborted;
            receipt.aborted = true;
            receipt.failure = detail;
            receipt.finished_utc = utc_now();
            item.status = DeploymentStatus::kAborted;
            item.detail = detail;
            receipt.items.push_back(std::move(item));
            write_receipt();
            return receipt;
        }
    }

    // Persist task association before the first journal entry: an abrupt exit
    // must not lose the source identity or the scope needed by the native UI.
    receipt.status = DeploymentStatus::kNeedsRecovery;
    if (!write_receipt()) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "无法保存部署任务记录，尚未写入目标";
        return receipt;
    }

    TxHeader header;
    header.task_id = receipt.task_id;
    header.mapping_id = receipt.mapping_id;
    header.device_pair = receipt.device_pair;
    header.target_root = input.target_space.root;
    header.created_utc = receipt.started_utc;
    header.generation = receipt.generation;
    if (!append_tx_header(journal, header)) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "无法写入部署事务日志: " + receipt.journal;
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        return receipt;
    }

    const auto fail_with_journal =
        [&](const std::string& detail, bool close_journal) -> DeploymentReceipt {
        TxEntry entry;
        entry.path = gate.target_relative_path;
        entry.action = kDeploymentAction;
        entry.phase = TxPhase::kFailed;
        entry.detail = detail;
        append_tx_entry(journal, header, entry);
        if (close_journal) {
            append_tx_finish(journal, header, false, detail);
        }
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = detail;
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = detail;
        receipt.items.push_back(item);
        write_receipt();
        return receipt;
    };

    // Cancellation is checked before any file is touched.
    if (cancelled && cancelled()) {
        TxEntry skipped;
        skipped.path = gate.target_relative_path;
        skipped.action = kDeploymentAction;
        skipped.phase = TxPhase::kSkipped;
        skipped.detail = "任务取消，未执行";
        append_tx_entry(journal, header, skipped);
        receipt.status = DeploymentStatus::kAborted;
        receipt.aborted = true;
        receipt.failure = "任务取消，部署未开始";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kAborted;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        write_receipt();
        return receipt;
    }

    // Re-verify the staging content immediately before the copy. The gate checked
    // presence and size; the digest is the contract the receive task confirmed.
    std::uint64_t source_size = 0;
    std::string source_digest;
    std::string source_error;
    if (!hash_file(path_from_utf8(input.task.staged_content_path), &source_size, &source_digest,
                   &source_error)) {
        return fail_with_journal("部署前复验暂存内容失败：" + source_error, true);
    }
    if (source_size != input.task.size_bytes || lower_digest(source_digest) != receipt.digest) {
        return fail_with_journal("暂存内容与登记的摘要或大小不符，拒绝部署", true);
    }

    TxEntry entry;
    entry.path = gate.target_relative_path;
    entry.action = kDeploymentAction;
    entry.write_to_source_root = false;
    entry.phase = TxPhase::kPlanned;

    const fs::path backup_root =
        tx_backup_root(options.data_space_root, deployment_journal_id(receipt.task_id));
    const fs::path staging_root =
        tx_staging_root(options.data_space_root, deployment_journal_id(receipt.task_id));

    // Backup first: without a successful backup the replacement must not happen.
    std::error_code exists_code;
    if (fs::is_directory(target_path, exists_code)) {
        return fail_with_journal("目标位置是目录，不能作为文件部署", true);
    }
    if (fs::is_regular_file(target_path, exists_code)) {
        const fs::path backup = backup_path_for(backup_root, gate.target_relative_path);
        fs::create_directories(backup.parent_path(), exists_code);
        std::error_code copy_code;
        fs::copy_file(target_path, backup, fs::copy_options::none, copy_code);
        if (copy_code) {
            return fail_with_journal("覆盖前备份失败: " + path_to_utf8(backup), true);
        }
        entry.phase = TxPhase::kBackedUp;
        entry.backup_path = path_to_utf8(backup);
        entry.detail = "已备份原内容";
        if (!append_tx_entry(journal, header, entry)) {
            return fail_with_journal("备份已生成但事务日志写入失败，请执行恢复核对", false);
        }
        item.backup_path = entry.backup_path;
    }

    // Stage and verify the new content inside the transaction area.
    const fs::path staged = staging_file_path(staging_root, gate.target_relative_path);
    std::uint64_t staged_size = 0;
    std::string staged_digest;
    std::string copy_error;
    if (!stream_copy(path_from_utf8(input.task.staged_content_path), staged,
                     options.copy_chunk_bytes, &staged_size, &staged_digest, &copy_error)) {
        return fail_with_journal(copy_error, true);
    }
    entry.phase = TxPhase::kStaged;
    entry.staged_path = path_to_utf8(staged);
    entry.digest = staged_digest;
    entry.size_bytes = staged_size;
    entry.detail = "已暂存并校验";
    if (!append_tx_entry(journal, header, entry)) {
        std::error_code remove_code;
        fs::remove(staged, remove_code);
        return fail_with_journal("事务日志写入失败，未替换目标", false);
    }
    if (staged_size != input.task.size_bytes ||
        lower_digest(staged_digest) != receipt.digest) {
        std::error_code remove_code;
        fs::remove(staged, remove_code);
        return fail_with_journal("事务暂存内容校验失败", true);
    }

    // Re-check intent and cancellation at the last pre-commit boundary. A
    // cancellation during hashing or staging must not replace the target.
    // After replacement, keep reporting the actual committed result instead.
    {
        std::string detail;
        const bool intent_unchanged = verify_intent(&detail);
        const bool cancel_requested = cancelled && cancelled();
        if (!intent_unchanged || cancel_requested) {
            if (intent_unchanged) detail = "任务取消，目标未替换";
            // The last journal entry stays kStaged: the target was not replaced,
            // so the recovery treats the staged content as uncommitted and
            // removes it. The receipt records why the run stopped.
            receipt.status = DeploymentStatus::kAborted;
            receipt.aborted = true;
            receipt.failure = detail;
            receipt.finished_utc = utc_now();
            item.status = DeploymentStatus::kAborted;
            item.detail = detail + "；目标未替换，暂存与备份保留以便恢复";
            receipt.items.push_back(std::move(item));
            write_receipt();
            return receipt;
        }
    }

    if (paired && (!options.paired_write_scope_current() ||
        !paired_target_matches(*options.paired_expected_target))) {
        return fail_with_journal("配对同步范围或目标内容已变化，未替换目标", false);
    }

    std::string replace_error;
    if (!replace_with_staged(staged, target_path, &replace_error)) {
        return fail_with_journal(replace_error, true);
    }
    entry.phase = TxPhase::kCommitted;
    entry.detail = "已落盘";
    if (!append_tx_entry(journal, header, entry)) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "部署内容已替换但提交记录写入失败，请执行恢复核对";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        write_receipt();
        return receipt;
    }

    // Post-deployment digest check: a committed write is only a deployment when
    // the target really carries the verified bytes.
    std::uint64_t deployed_size = 0;
    std::string deployed_digest;
    std::string deployed_error;
    const bool read_back =
        hash_file(target_path, &deployed_size, &deployed_digest, &deployed_error);
    const bool post_verified = read_back && deployed_size == input.task.size_bytes &&
                               lower_digest(deployed_digest) == receipt.digest;
    if (!post_verified) {
        append_tx_finish(journal, header, false, "部署后复验失败");
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure =
            read_back ? "部署后复验摘要不符" : "部署后无法读取目标内容：" + deployed_error;
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kFailed;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        write_receipt();
        return receipt;
    }

    item.digest = deployed_digest;
    item.size_bytes = deployed_size;

    // A change after the replacement is reported and preserved: the target now
    // carries verified content, but the run intent it was deployed for is gone.
    {
        std::string detail;
        if (!verify_intent(&detail)) {
            append_tx_finish(journal, header, true, detail);
            receipt.status = DeploymentStatus::kAborted;
            receipt.aborted = true;
            receipt.failure = detail;
            receipt.finished_utc = utc_now();
            item.status = DeploymentStatus::kAborted;
            item.post_verified = true;
            item.detail = "部署完成但运行意图已改变：" + detail;
            receipt.items.push_back(std::move(item));
            write_receipt();
            return receipt;
        }
    }

    // Only an item that was deployed and post-verified advances the consensus.
    if (options.baseline != nullptr) {
        core::TaskResultSet result_set;
        result_set.task_id = receipt.task_id;
        result_set.mapping_id = receipt.mapping_id;
        result_set.device_pair = receipt.device_pair;
        result_set.generation = receipt.generation;
        core::ItemResult consensus_item;
        consensus_item.path = gate.relative_path;
        consensus_item.outcome = core::VerificationOutcome::kDeployed;
        consensus_item.detail = "已部署并通过摘要复验";
        core::ContentId content;
        content.size_bytes = deployed_size;
        content.digest = core::ContentDigest::from_hex(deployed_digest);
        consensus_item.result_state = core::EntrySnapshot::present(content);
        result_set.items.push_back(std::move(consensus_item));
        receipt.consensus_changes = core::apply_task_result(
            *options.baseline, result_set, core::ConsensusOptions{});
        receipt.consensus_advanced =
            std::any_of(receipt.consensus_changes.begin(), receipt.consensus_changes.end(),
                        [](const core::ConsensusChange& change) {
                            return change.outcome == core::ConsensusOutcome::kAdded ||
                                   change.outcome == core::ConsensusOutcome::kUpdated ||
                                   change.outcome == core::ConsensusOutcome::kCleared;
                        });
        std::string baseline_error;
        const BaselineStore baseline_store(options.data_space_root);
        if (!baseline_store.save(*options.baseline, &baseline_error)) {
            receipt.status = DeploymentStatus::kNeedsRecovery;
            receipt.failure = "文件已写入并通过复验，但同步共识未能保存：" + baseline_error;
            receipt.finished_utc = utc_now();
            item.status = DeploymentStatus::kNeedsRecovery;
            item.post_verified = true;
            item.detail = receipt.failure;
            receipt.items.push_back(std::move(item));
            write_receipt();
            return receipt;
        }
    }

    if (!append_tx_finish(journal, header, false, "")) {
        receipt.status = DeploymentStatus::kNeedsRecovery;
        receipt.failure = "文件已写入并复验，但事务完成记录未能保存；请执行恢复核对";
        receipt.finished_utc = utc_now();
        item.status = DeploymentStatus::kNeedsRecovery;
        item.post_verified = true;
        item.detail = receipt.failure;
        receipt.items.push_back(std::move(item));
        write_receipt();
        return receipt;
    }

    receipt.status = DeploymentStatus::kDeployed;
    receipt.committed = true;
    receipt.finished_utc = utc_now();
    item.status = DeploymentStatus::kDeployed;
    item.post_verified = true;
    item.detail = "已部署并通过摘要复验";
    receipt.items.push_back(std::move(item));
    if (!write_receipt()) {
        receipt.status = DeploymentStatus::kNeedsRecovery;
        receipt.committed = false;
        receipt.failure = "文件已写入、复验并更新共识，但完成回执未能保存；请重新核对任务记录";
        if (!receipt.items.empty()) {
            receipt.items.back().status = DeploymentStatus::kNeedsRecovery;
            receipt.items.back().detail = receipt.failure;
        }
    }
    if (progress) {
        progress(gate.relative_path, "已部署并通过摘要复验");
    }
    return receipt;
}

DeploymentReceipt recover_deployment(const std::filesystem::path& data_space_root,
                                     const std::string& task_id) {
    DeploymentReceipt receipt;
    receipt.task_id = task_id;
    if (const auto previous = load_deployment_receipt(data_space_root, task_id)) {
        receipt.source_task_id = previous->source_task_id.empty()
                                     ? previous->task_id
                                     : previous->source_task_id;
        receipt.scope_id = previous->scope_id;
        receipt.relative_path = previous->relative_path;
        receipt.mapping_relative_root = previous->mapping_relative_root;
        receipt.digest = previous->digest;
        receipt.size_bytes = previous->size_bytes;
        receipt.intent_version = previous->intent_version;
        receipt.instance_phase = previous->instance_phase;
        receipt.gate_summary = previous->gate_summary;
    }
    receipt.recovered = true;
    receipt.started_utc = utc_now();
    receipt.journal = path_to_utf8(deployment_journal_path(data_space_root, task_id));
    receipt.receipt_path = path_to_utf8(deployment_receipt_path(data_space_root, task_id));

    const fs::path journal = deployment_journal_path(data_space_root, task_id);
    std::error_code code;
    if (!fs::exists(journal, code) || code) {
        receipt.status = DeploymentStatus::kFailed;
        receipt.failure = "找不到部署事务记录，无法恢复";
        receipt.finished_utc = utc_now();
        return receipt;
    }

    const auto record = read_tx_journal(journal);
    if (record) {
        receipt.mapping_id = record->header.mapping_id;
        receipt.device_pair = record->header.device_pair;
        receipt.generation = record->header.generation;
        receipt.target_space_root = record->header.target_root;
        for (const TxEntry& entry : record->entries) {
            if (entry.action != kDeploymentAction) {
                continue;
            }
            receipt.target_relative_path = entry.path;
            if (!entry.digest.empty()) {
                receipt.digest = lower_digest(entry.digest);
            }
            if (entry.size_bytes != 0) {
                receipt.size_bytes = entry.size_bytes;
            }
        }
    }

    const RecoveryOutcome recovery = recover_transaction(data_space_root, journal);
    receipt.finished_utc = utc_now();
    receipt.status = recovery.consistent && recovery.finished
                         ? DeploymentStatus::kRecovered
                         : DeploymentStatus::kNeedsRecovery;
    receipt.failure = recovery.failure;
    for (const RecoveryItem& recovered : recovery.items) {
        DeploymentItemResult item;
        item.path = recovered.path;
        item.status = item_status_from_recovery(recovered.action);
        item.detail = recovered.detail;
        receipt.items.push_back(std::move(item));
    }
    write_receipt_file(deployment_receipt_path(data_space_root, task_id), receipt);
    return receipt;
}

std::vector<DeploymentReceipt> recover_pending_deployments(
    const std::filesystem::path& data_space_root) {
    std::vector<DeploymentReceipt> results;
    const std::string suffix = std::string(kDeploymentJournalSuffix) + ".jsonl";
    for (const fs::path& journal : find_unfinished_journals(data_space_root)) {
        const std::string name = path_to_utf8(journal.filename());
        if (name.size() <= suffix.size()) {
            continue;
        }
        if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        const std::string task_id = name.substr(0, name.size() - suffix.size());
        results.push_back(recover_deployment(data_space_root, task_id));
    }
    return results;
}

}  // namespace stsync::desktop
