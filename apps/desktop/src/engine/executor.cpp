#include "engine/executor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

std::string join_absolute(const std::string& root, const std::string& relative) {
    if (relative.empty()) {
        return root;
    }
    if (root.empty()) {
        return relative;
    }
    const char last = root.back();
    if (last == '/' || last == '\\') {
        return root + relative;
    }
#if defined(_WIN32)
    return root + "\\" + relative;
#else
    return root + "/" + relative;
#endif
}

std::string utc_now() {
    const std::time_t seconds = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

std::int64_t unix_now() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

bool hash_file(const fs::path& file, std::uint64_t* size_bytes, std::string* digest,
               std::string* error) {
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
            *error = "无法创建目录: " + path_to_utf8(destination.parent_path());
        }
        return false;
    }

    std::ifstream input(source, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "无法打开源文件: " + path_to_utf8(source);
        }
        return false;
    }
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        if (error != nullptr) {
            *error = "无法写入暂存文件: " + path_to_utf8(destination);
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
                *error = "写入暂存文件失败: " + path_to_utf8(destination);
            }
            return false;
        }
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
        total += static_cast<std::uint64_t>(got);
    }
    if (input.bad()) {
        if (error != nullptr) {
            *error = "读取源文件时出错: " + path_to_utf8(source);
        }
        return false;
    }
    output.flush();
    output.close();
    if (!output) {
        if (error != nullptr) {
            *error = "关闭暂存文件失败: " + path_to_utf8(destination);
        }
        return false;
    }

    *size_bytes = total;
    *digest = core::to_lower_hex(hasher.finish());
    return true;
}

// Replaces `target` with `staged` in one step from the caller's point of view.
// Windows refuses a rename onto an existing file, so the existing file is removed
// first; the content is already safe under the backup at that moment.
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
    if (error != nullptr) *error = "无法原子替换目标文件: " + path_to_utf8(target);
    return false;
#else
    std::error_code second_code;
    fs::rename(staged, target, second_code);
    if (second_code) {
        if (error != nullptr) {
            *error = "无法替换目标文件: " + path_to_utf8(target);
        }
        return false;
    }
    return true;
#endif
}

bool move_or_copy(const fs::path& source, const fs::path& destination, std::string* error) {
    std::error_code code;
    fs::create_directories(destination.parent_path(), code);
    std::error_code rename_code;
    fs::rename(source, destination, rename_code);
    if (!rename_code) {
        return true;
    }
    std::error_code copy_code;
    fs::copy_file(source, destination, fs::copy_options::overwrite_existing, copy_code);
    if (copy_code) {
        if (error != nullptr) {
            *error = "无法移动或复制: " + path_to_utf8(source);
        }
        return false;
    }
    std::error_code remove_code;
    fs::remove(source, remove_code);
    return true;
}

void copy_mtime(const fs::path& source, const fs::path& destination) {
    std::error_code code;
    const fs::file_time_type time = fs::last_write_time(source, code);
    if (code) {
        return;
    }
    fs::last_write_time(destination, time, code);
}

std::string leaf_of(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Builds a recycle name that never collides: timestamp, running number and the
// original leaf name, so a person can still recognize what was removed.
std::string recycle_name(const std::string& relative_path, std::size_t sequence) {
    char stamp[24] = {};
    std::snprintf(stamp, sizeof(stamp), "%lld", static_cast<long long>(unix_now()));
    return std::string(stamp) + "-" + std::to_string(sequence) + "-" + leaf_of(relative_path);
}

// The action a resolved entry will really run.
//
// The shared core resolves a decision from the change kind it derived earlier.
// At execution time the two observed states are the ground truth: "keep local"
// means "make the peer look like this end", which is a push while this end still
// has content and a deletion when it does not, and the reverse for "keep
// remote". Deriving it here keeps the desktop execution exact while the shared
// contract stays untouched.
core::SyncAction resolved_action(const core::PlanEntry& entry) {
    if (entry.decision == core::DecisionChoice::kSkip) {
        return core::SyncAction::kNone;
    }
    if (!core::is_conflict(entry)) {
        return entry.judgement.action;
    }
    const bool local_present = entry.judgement.local_change != core::ChangeKind::kDeleted;
    const bool remote_present = entry.judgement.remote_change != core::ChangeKind::kDeleted;

    switch (entry.decision) {
        case core::DecisionChoice::kUnresolved:
            return entry.judgement.action;
        case core::DecisionChoice::kKeepLocal:
            return local_present ? core::SyncAction::kCopyLocalToRemote
                                 : core::SyncAction::kPropagateDeleteToRemote;
        case core::DecisionChoice::kKeepRemote:
            return remote_present ? core::SyncAction::kCopyRemoteToLocal
                                  : core::SyncAction::kPropagateDeleteToLocal;
        case core::DecisionChoice::kKeepBothRenamed:
            return core::SyncAction::kCopyLocalToRemote;
        case core::DecisionChoice::kSkip:
            return core::SyncAction::kNone;
    }
    return entry.judgement.action;
}

ExecuteFailure source_changed_detail(const ExecuteOp& op, const fs::path& path, std::string* detail) {
    std::uint64_t size = 0;
    std::string digest;
    std::string error;
    if (!hash_file(path, &size, &digest, &error)) {
        *detail = "源文件不可读: " + op.path;
        return ExecuteFailure::kSourceMissing;
    }
    if (size != op.expected_size || digest != op.expected_digest) {
        *detail = "源文件在预览后变化: " + op.path;
        return ExecuteFailure::kSourceChanged;
    }
    return ExecuteFailure::kNone;
}

}  // namespace

const char* to_string(ExecuteFailure failure) {
    switch (failure) {
        case ExecuteFailure::kNone:
            return "none";
        case ExecuteFailure::kExecuted:
            return "executed";
        case ExecuteFailure::kSourceChanged:
            return "source_changed";
        case ExecuteFailure::kTargetChanged:
            return "target_changed";
        case ExecuteFailure::kSourceMissing:
            return "source_missing";
        case ExecuteFailure::kDigestMismatch:
            return "digest_mismatch";
        case ExecuteFailure::kJournalFailed:
            return "journal_failed";
        case ExecuteFailure::kCancelled:
            return "cancelled";
        case ExecuteFailure::kUnresolved:
            return "unresolved";
        case ExecuteFailure::kIoFailure:
            return "io_failure";
    }
    return "unknown";
}

const char* to_string(ExecuteOpKind kind) {
    switch (kind) {
        case ExecuteOpKind::kNone:
            return "none";
        case ExecuteOpKind::kCopy:
            return "copy";
        case ExecuteOpKind::kDelete:
            return "delete";
        case ExecuteOpKind::kConfirm:
            return "confirm";
        case ExecuteOpKind::kSkip:
            return "skip";
    }
    return "unknown";
}

const char* to_string(RecoveryAction action) {
    switch (action) {
        case RecoveryAction::kNone:
            return "none";
        case RecoveryAction::kRestoredBackup:
            return "restored_backup";
        case RecoveryAction::kRemovedStaged:
            return "removed_staged";
        case RecoveryAction::kRecycledBack:
            return "recycled_back";
        case RecoveryAction::kCompleted:
            return "completed";
        case RecoveryAction::kNeedsAttention:
            return "needs_attention";
    }
    return "unknown";
}

std::size_t ExecutePlan::count(ExecuteOpKind kind) const {
    std::size_t total = 0;
    for (const ExecuteOp& op : ops) {
        if (op.kind == kind) {
            ++total;
        }
    }
    return total;
}

bool ExecutePlan::executable() const {
    for (const ExecuteOp& op : ops) {
        if (op.blocked == ExecuteFailure::kNone && op.kind != ExecuteOpKind::kNone &&
            op.kind != ExecuteOpKind::kSkip) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> ExecuteOutcome::failed_paths() const {
    std::vector<std::string> paths;
    for (const ExecuteItemResult& item : items) {
        if (!item.ok && item.failure != ExecuteFailure::kCancelled &&
            item.failure != ExecuteFailure::kNone) {
            paths.push_back(item.path);
        }
    }
    return paths;
}

ExecutePlan plan_execution(const SyncSession& session, const std::string& task_id,
                           const std::string& source_root, const std::string& target_root) {
    ExecutePlan plan;
    plan.task_id = task_id;
    plan.mapping_id = session.mapping_id;
    plan.device_pair = session.device_pair;
    plan.source_root = source_root;
    plan.target_root = target_root;

    for (const SyncItem& item : session.items) {
        ExecuteOp op;
        op.path = item.path;
        if (item.managed_program) {
            op.kind = ExecuteOpKind::kSkip;
            op.detail = "受管理程序需要版本对齐，未执行文件写入";
            plan.ops.push_back(std::move(op));
            continue;
        }
        if (!session.ok()) {
            op.blocked = ExecuteFailure::kUnresolved;
            op.detail = "预览存在阻塞项，未执行";
            plan.ops.push_back(std::move(op));
            continue;
        }

        // The observation at the write position, taken from the preview. What
        // counts as "the write position" depends on the direction, so it is
        // derived from the states instead of from the root names.
        const core::EntrySnapshot* write_position = nullptr;

        const core::SyncAction action = resolved_action(item.entry);
        if (item.changed_since_preview) {
            op.blocked = ExecuteFailure::kTargetChanged;
            op.detail = item.change_detail.empty() ? ("预览后内容变化: " + item.path)
                                                   : item.change_detail;
            plan.ops.push_back(std::move(op));
            continue;
        }
        if (item.entry.decision == core::DecisionChoice::kSkip) {
            op.kind = ExecuteOpKind::kSkip;
            op.detail = "已跳过: " + item.path;
            plan.ops.push_back(std::move(op));
            continue;
        }

        switch (action) {
            case core::SyncAction::kCopyLocalToRemote: {
                op.kind = ExecuteOpKind::kCopy;
                // A keep-both decision writes the local content under the chosen
                // name; every other push keeps the path.
                const bool renamed = item.entry.decision == core::DecisionChoice::kKeepBothRenamed &&
                                     !item.entry.peer_path.empty();
                op.target_relative_path = renamed ? item.entry.peer_path : item.path;
                op.read_from = join_absolute(source_root, item.path);
                op.write_to_source_root = false;
                op.expected_digest = item.states.local.content.digest.hex;
                op.expected_size = item.states.local.content.size_bytes;
                if (!renamed) {
                    write_position = &item.states.remote;
                }
                op.backup_before_overwrite =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kBackupBeforeOverwrite);
                op.recycle_before_delete = false;
                op.stage_and_verify =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kStageAndVerify);
                break;
            }
            case core::SyncAction::kCopyRemoteToLocal: {
                op.kind = ExecuteOpKind::kCopy;
                const bool renamed = item.entry.decision == core::DecisionChoice::kKeepBothRenamed &&
                                     !item.entry.peer_path.empty();
                op.target_relative_path = renamed ? item.entry.peer_path : item.path;
                op.read_from = join_absolute(target_root, item.path);
                op.write_to_source_root = true;
                op.expected_digest = item.states.remote.content.digest.hex;
                op.expected_size = item.states.remote.content.size_bytes;
                if (!renamed) {
                    write_position = &item.states.local;
                }
                op.backup_before_overwrite =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kBackupBeforeOverwrite);
                op.stage_and_verify =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kStageAndVerify);
                break;
            }
            case core::SyncAction::kPropagateDeleteToRemote: {
                op.kind = ExecuteOpKind::kDelete;
                op.target_relative_path = item.path;
                // The peer loses the path.
                op.write_to_source_root = false;
                write_position = &item.states.remote;
                op.recycle_before_delete =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kRecycleBeforeDelete);
                break;
            }
            case core::SyncAction::kPropagateDeleteToLocal: {
                op.kind = ExecuteOpKind::kDelete;
                op.target_relative_path = item.path;
                // This end loses the path.
                op.write_to_source_root = true;
                write_position = &item.states.local;
                op.recycle_before_delete =
                    core::has_flag(item.entry.protection, core::ProtectionFlag::kRecycleBeforeDelete);
                break;
            }
            case core::SyncAction::kConfirmIdentical: {
                op.kind = ExecuteOpKind::kConfirm;
                op.target_relative_path = item.path;
                op.expected_digest = item.states.local.content.digest.hex;
                op.expected_size = item.states.local.content.size_bytes;
                write_position = &item.states.remote;
                break;
            }
            case core::SyncAction::kConfirmDeletion: {
                op.kind = ExecuteOpKind::kConfirm;
                op.target_relative_path = item.path;
                op.expected_digest = item.states.local.content.digest.hex;
                op.expected_size = item.states.local.content.size_bytes;
                break;
            }
            case core::SyncAction::kConflictContent:
            case core::SyncAction::kConflictSameName:
            case core::SyncAction::kConflictDeleteModify: {
                op.blocked = ExecuteFailure::kUnresolved;
                op.detail = "冲突未裁决: " + item.path;
                break;
            }
            case core::SyncAction::kNone: {
                op.kind = ExecuteOpKind::kSkip;
                break;
            }
        }

        // A resolved conflict that became a copy follows the same rule: the
        // observation belongs to the position the chosen action writes to. A
        // keep-both decision writes under a name that did not exist at preview
        // time, so it has no existing observation and must stay without one.
        if (op.kind == ExecuteOpKind::kCopy && write_position == nullptr &&
            core::is_conflict(item.entry) &&
            item.entry.decision != core::DecisionChoice::kKeepBothRenamed) {
            const bool keep_local = item.entry.decision == core::DecisionChoice::kKeepLocal;
            write_position = keep_local ? &item.states.remote : &item.states.local;
        }
        if (write_position != nullptr) {
            op.observed_target_present = write_position->is_present();
            if (op.observed_target_present) {
                op.observed_target_digest = write_position->content.digest.hex;
                op.observed_target_size = write_position->content.size_bytes;
            }
        }

        plan.ops.push_back(std::move(op));
    }
    return plan;
}

ExecuteOutcome confirm_entries(const ExecutePlan& plan) {
    ExecuteOutcome outcome;
    outcome.task_id = plan.task_id;
    outcome.ok = true;
    for (const ExecuteOp& op : plan.ops) {
        if (op.kind != ExecuteOpKind::kConfirm) {
            continue;
        }
        ExecuteItemResult result;
        result.path = op.path;
        result.kind = ExecuteOpKind::kConfirm;
        result.ok = true;
        result.digest = op.expected_digest;
        result.size_bytes = op.expected_size;
        result.detail = "确认一致";
        outcome.items.push_back(std::move(result));
        ++outcome.confirmed;
    }
    return outcome;
}

ExecuteOutcome execute_plan(const ExecutePlan& plan, const std::filesystem::path& data_space_root,
                            const ExecuteOptions& options, const ExecuteProgressFn& progress,
                            const ScanCancelFn& cancelled) {
    ExecuteOutcome outcome;
    outcome.task_id = plan.task_id;
    outcome.journal = path_to_utf8(tx_journal_path(data_space_root, plan.task_id));

    std::size_t total = 0;
    for (const ExecuteOp& op : plan.ops) {
        if (op.blocked == ExecuteFailure::kNone && op.kind != ExecuteOpKind::kNone) {
            ++total;
        }
    }

    if (options.dry_run) {
        for (const ExecuteOp& op : plan.ops) {
            if (op.kind == ExecuteOpKind::kNone) {
                continue;
            }
            ExecuteItemResult result;
            result.path = op.path;
            result.kind = op.kind;
            result.ok = op.blocked == ExecuteFailure::kNone &&
                        op.kind != ExecuteOpKind::kSkip;
            result.failure = op.blocked;
            result.detail = op.detail.empty() ? "试运行，不写入" : op.detail;
            outcome.items.push_back(std::move(result));
        }
        outcome.ok = true;
        return outcome;
    }

    TxHeader header;
    header.task_id = plan.task_id;
    header.mapping_id = plan.mapping_id;
    header.device_pair = plan.device_pair;
    header.source_root = plan.source_root;
    header.target_root = plan.target_root;
    header.created_utc = utc_now();
    header.generation = options.generation;

    const fs::path journal = tx_journal_path(data_space_root, plan.task_id);
    std::error_code existing_journal;
    if (fs::exists(journal, existing_journal) || existing_journal) {
        outcome.failure = "事务身份已经存在，请使用新任务身份";
        outcome.failed = 1;
        return outcome;
    }
    if (!append_tx_header(journal, header)) {
        outcome.failure = "无法写入事务日志: " + path_to_utf8(journal);
        outcome.ok = false;
        return outcome;
    }

    const fs::path backup_root = tx_backup_root(data_space_root, plan.task_id);
    const fs::path staging_root = tx_staging_root(data_space_root, plan.task_id);
    const fs::path recycle_root = tx_recycle_root(data_space_root);
    std::size_t recycle_sequence = 0;
    std::size_t done = 0;

    for (const ExecuteOp& op : plan.ops) {
        if (cancelled && cancelled()) {
            TxEntry entry;
            entry.path = op.path;
            entry.action = to_string(op.kind);
            entry.phase = TxPhase::kSkipped;
            entry.detail = "任务取消，未执行";
            append_tx_entry(journal, header, entry);
            ExecuteItemResult result;
            result.path = op.path;
            result.kind = op.kind;
            result.failure = ExecuteFailure::kCancelled;
            result.detail = entry.detail;
            outcome.items.push_back(std::move(result));
            ++outcome.skipped;
            outcome.cancelled = true;
            continue;
        }

        ExecuteItemResult result;
        result.path = op.path;
        result.kind = op.kind;
        result.digest = op.expected_digest;
        result.consensus_verified = op.target_relative_path == op.path;
        result.size_bytes = op.expected_size;

        // A blocked operation is reported before anything else: the plan said
        // this path could not run, so it is never silently dropped.
        if (op.blocked != ExecuteFailure::kNone) {
            TxEntry blocked_entry;
            blocked_entry.path = op.path;
            blocked_entry.action = to_string(op.kind);
            blocked_entry.phase = TxPhase::kFailed;
            blocked_entry.detail = op.detail;
            append_tx_entry(journal, header, blocked_entry);
            result.failure = op.blocked;
            result.detail = op.detail;
            outcome.items.push_back(std::move(result));
            if (op.blocked == ExecuteFailure::kUnresolved) {
                ++outcome.skipped;
            } else {
                ++outcome.failed;
            }
            outcome.failure = op.detail;
            continue;
        }

        if (op.kind == ExecuteOpKind::kNone) {
            continue;
        }

        TxEntry entry;
        entry.path = op.target_relative_path.empty() ? op.path : op.target_relative_path;
        entry.action = to_string(op.kind);
        entry.phase = TxPhase::kPlanned;
        entry.write_to_source_root = op.write_to_source_root;

        const fs::path target_path = path_from_utf8(
            join_absolute(op.write_to_source_root ? plan.source_root : plan.target_root,
                          op.target_relative_path));
        const fs::path source_path = path_from_utf8(op.read_from);

        if (op.kind == ExecuteOpKind::kSkip) {
            entry.phase = TxPhase::kSkipped;
            entry.detail = op.detail.empty() ? "已跳过" : op.detail;
            append_tx_entry(journal, header, entry);
            result.detail = entry.detail;
            outcome.items.push_back(std::move(result));
            ++outcome.skipped;
            continue;
        }

        if (op.kind == ExecuteOpKind::kConfirm) {
            // A confirmation is only valid while the peer still holds what the
            // preview compared; otherwise the agreement would be recorded for
            // content that no longer exists on one side.
            if (op.observed_target_size != 0 || !op.observed_target_digest.empty()) {
                std::uint64_t size = 0;
                std::string digest;
                std::string read_error;
                if (!hash_file(target_path, &size, &digest, &read_error) ||
                    digest != op.observed_target_digest || size != op.observed_target_size) {
                    entry.phase = TxPhase::kFailed;
                    entry.detail = "确认前对端内容变化: " + op.path;
                    append_tx_entry(journal, header, entry);
                    result.failure = ExecuteFailure::kTargetChanged;
                    result.detail = entry.detail;
                    outcome.items.push_back(std::move(result));
                    ++outcome.failed;
                    outcome.failure = entry.detail;
                    continue;
                }
            }
            entry.phase = TxPhase::kCommitted;
            entry.size_bytes = op.expected_size;
            entry.detail = "确认一致";
            if (!append_tx_entry(journal, header, entry)) {
                result.failure = ExecuteFailure::kJournalFailed;
                result.detail = "事务日志写入失败";
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = result.detail;
                break;
            }
            result.ok = true;
            result.detail = entry.detail;
            outcome.items.push_back(std::move(result));
            ++outcome.confirmed;
            ++done;
            if (progress) {
                progress(done, total, op.path);
            }
            continue;
        }

        // The source is read first: a change there is reported before anything
        // about the target is trusted, which is the order the safety properties
        // depend on (no write happens on a stale source).
        if (op.kind == ExecuteOpKind::kCopy) {
            std::string detail;
            const ExecuteFailure change = source_changed_detail(op, source_path, &detail);
            if (change != ExecuteFailure::kNone) {
                entry.phase = TxPhase::kFailed;
                entry.detail = detail;
                append_tx_entry(journal, header, entry);
                result.failure = change;
                result.detail = detail;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = detail;
                continue;
            }
        }

        // The target is replaced by this operation, so its content is checked
        // against what the preview observed. A target that changed in the
        // meantime is reported instead of being overwritten, which is what keeps
        // a preview from silently discarding work done after it was shown.
        if ((op.kind == ExecuteOpKind::kCopy || op.kind == ExecuteOpKind::kDelete) &&
            !op.observed_target_digest.empty()) {
            std::error_code exists_code;
            const bool target_exists = fs::is_regular_file(target_path, exists_code);
            std::uint64_t size = 0;
            std::string digest;
            std::string read_error;
            const bool unchanged =
                target_exists && hash_file(target_path, &size, &digest, &read_error) &&
                digest == op.observed_target_digest && size == op.observed_target_size;
            if (!unchanged) {
                entry.phase = TxPhase::kFailed;
                entry.detail = (target_exists ? "目标内容在预览后变化: " : "目标内容在预览后消失: ") +
                               op.path;
                append_tx_entry(journal, header, entry);
                result.failure = ExecuteFailure::kTargetChanged;
                result.detail = entry.detail;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = entry.detail;
                continue;
            }
        }

        if (op.kind == ExecuteOpKind::kCopy) {
            if (!op.observed_target_present) {
                std::error_code target_code;
                if (fs::exists(target_path, target_code) || target_code) {
                    result.failure = ExecuteFailure::kTargetChanged;
                    result.detail = "目标在预览后出现，保留现有内容: " + op.path;
                    ++outcome.failed;
                    outcome.failure = result.detail;
                    outcome.items.push_back(std::move(result));
                    continue;
                }
            }
            // Backup before the target can be replaced. Without a successful
            // backup the step stops, because the plan promised a recoverable
            // overwrite.
            if (op.backup_before_overwrite) {
                std::error_code exists_code;
                const bool target_exists = fs::is_regular_file(target_path, exists_code);
                if (target_exists) {
                    const fs::path backup = backup_path_for(backup_root, op.target_relative_path);
                    std::string backup_error;
                    fs::create_directories(backup.parent_path(), exists_code);
                    std::error_code copy_code;
                    const bool backed_up = fs::copy_file(
                        target_path, backup, fs::copy_options::none, copy_code) && !copy_code;
                    if (!backed_up) {
                        entry.phase = TxPhase::kFailed;
                        entry.detail = "覆盖前备份失败: " + backup_error;
                        append_tx_entry(journal, header, entry);
                        result.failure = ExecuteFailure::kIoFailure;
                        result.detail = entry.detail;
                        outcome.items.push_back(std::move(result));
                        ++outcome.failed;
                        outcome.failure = entry.detail;
                        continue;
                    }
                    entry.phase = TxPhase::kBackedUp;
                    entry.backup_path = path_to_utf8(backup);
                    entry.detail = "已备份原内容";
                    if (!append_tx_entry(journal, header, entry)) {
                        result.failure = ExecuteFailure::kJournalFailed;
                        result.detail = "事务日志写入失败";
                        outcome.items.push_back(std::move(result));
                        ++outcome.failed;
                        outcome.failure = result.detail;
                        break;
                    }
                    result.backup_path = entry.backup_path;
                }
            }

            const fs::path staged = staging_file_path(staging_root, op.target_relative_path);
            std::uint64_t staged_size = 0;
            std::string staged_digest;
            std::string copy_error;
            if (!stream_copy(source_path, staged, options.limits.copy_chunk_bytes, &staged_size,
                             &staged_digest, &copy_error)) {
                entry.phase = TxPhase::kFailed;
                entry.detail = copy_error;
                append_tx_entry(journal, header, entry);
                result.failure = ExecuteFailure::kIoFailure;
                result.detail = copy_error;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = copy_error;
                continue;
            }

            entry.phase = TxPhase::kStaged;
            entry.staged_path = path_to_utf8(staged);
            entry.digest = staged_digest;
            entry.size_bytes = staged_size;
            entry.detail = "已暂存并校验";
            if (!append_tx_entry(journal, header, entry)) {
                std::error_code remove_code;
                fs::remove(staged, remove_code);
                result.failure = ExecuteFailure::kJournalFailed;
                result.detail = "事务日志写入失败";
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = result.detail;
                break;
            }

            if (op.stage_and_verify && (staged_size != op.expected_size ||
                                        staged_digest != op.expected_digest)) {
                std::error_code remove_code;
                fs::remove(staged, remove_code);
                entry.phase = TxPhase::kFailed;
                entry.detail = "暂存内容校验失败";
                append_tx_entry(journal, header, entry);
                result.failure = ExecuteFailure::kDigestMismatch;
                result.detail = entry.detail;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = entry.detail;
                continue;
            }

            std::string replace_error;
            if (!replace_with_staged(staged, target_path, &replace_error)) {
                entry.phase = TxPhase::kFailed;
                entry.detail = replace_error;
                append_tx_entry(journal, header, entry);
                result.failure = ExecuteFailure::kIoFailure;
                result.detail = replace_error;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = replace_error;
                continue;
            }
            copy_mtime(source_path, target_path);

            entry.phase = TxPhase::kCommitted;
            entry.detail = "已落盘";
            if (!append_tx_entry(journal, header, entry)) {
                result.failure = ExecuteFailure::kJournalFailed;
                result.detail = "事务日志写入失败";
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = result.detail;
                break;
            }

            result.ok = true;
            result.digest = staged_digest;
            result.size_bytes = staged_size;
            result.detail = entry.detail;
            outcome.items.push_back(std::move(result));
            ++outcome.copied;
            ++done;
            if (progress) {
                progress(done, total, op.path);
            }
            continue;
        }

        if (op.kind == ExecuteOpKind::kDelete) {
            std::error_code exists_code;
            if (!fs::exists(target_path, exists_code)) {
                entry.phase = TxPhase::kCommitted;
                entry.detail = "目标已不存在，按完成记录";
                append_tx_entry(journal, header, entry);
                result.ok = true;
                result.detail = entry.detail;
                outcome.items.push_back(std::move(result));
                ++outcome.deleted;
                ++done;
                if (progress) {
                    progress(done, total, op.path);
                }
                continue;
            }

            if (op.recycle_before_delete) {
                const fs::path recycled =
                    recycle_root / path_from_utf8(plan.task_id) /
                    path_from_utf8(recycle_name(op.target_relative_path,
                                                               recycle_sequence));
                ++recycle_sequence;
                entry.backup_path = path_to_utf8(recycled);
                entry.phase = TxPhase::kBackedUp;
                entry.detail = "准备移入回收站";
                if (!append_tx_entry(journal, header, entry)) {
                    result.failure = ExecuteFailure::kJournalFailed;
                    ++outcome.failed;
                    outcome.failure = "回收前事务日志写入失败";
                    outcome.items.push_back(std::move(result));
                    break;
                }
                std::string move_error;
                if (!move_or_copy(target_path, recycled, &move_error)) {
                    entry.phase = TxPhase::kFailed;
                    entry.detail = "移入回收站失败: " + move_error;
                    append_tx_entry(journal, header, entry);
                    result.failure = ExecuteFailure::kIoFailure;
                    result.detail = entry.detail;
                    outcome.items.push_back(std::move(result));
                    ++outcome.failed;
                    outcome.failure = entry.detail;
                    continue;
                }
                entry.backup_path = path_to_utf8(recycled);
                entry.phase = TxPhase::kCommitted;
                entry.detail = "已移入回收站";
                if (!append_tx_entry(journal, header, entry)) {
                    result.failure = ExecuteFailure::kJournalFailed;
                    result.detail = "事务日志写入失败";
                    outcome.items.push_back(std::move(result));
                    ++outcome.failed;
                    outcome.failure = result.detail;
                    break;
                }
                result.ok = true;
                result.recycle_path = entry.backup_path;
                result.detail = entry.detail;
                outcome.items.push_back(std::move(result));
                ++outcome.deleted;
                ++done;
                if (progress) {
                    progress(done, total, op.path);
                }
                continue;
            }

            std::error_code remove_code;
            fs::remove(target_path, remove_code);
            if (remove_code) {
                entry.phase = TxPhase::kFailed;
                entry.detail = "删除失败: " + path_to_utf8(target_path);
                append_tx_entry(journal, header, entry);
                result.failure = ExecuteFailure::kIoFailure;
                result.detail = entry.detail;
                outcome.items.push_back(std::move(result));
                ++outcome.failed;
                outcome.failure = entry.detail;
                continue;
            }
            entry.phase = TxPhase::kCommitted;
            entry.detail = "已删除";
            append_tx_entry(journal, header, entry);
            result.ok = true;
            result.detail = entry.detail;
            outcome.items.push_back(std::move(result));
            ++outcome.deleted;
            ++done;
            if (progress) {
                progress(done, total, op.path);
            }
            continue;
        }
    }

    if (!append_tx_finish(journal, header, outcome.cancelled, outcome.failure)) {
        ++outcome.failed;
        outcome.failure = "事务结束记录写入失败";
    }
    outcome.ok = outcome.failed == 0;
    return outcome;
}

RecoveryOutcome recover_transaction(const std::filesystem::path& data_space_root,
                                   const std::filesystem::path& journal) {
    (void)data_space_root;
    RecoveryOutcome outcome;
    const auto record = read_tx_journal(journal);
    if (!record) {
        outcome.failure = "无法读取事务日志: " + path_to_utf8(journal);
        return outcome;
    }
    outcome.task_id = record->header.task_id;
    if (record->corrupted) {
        outcome.failure = "事务日志中间记录损坏，保留现场并等待核对";
        return outcome;
    }
    if (record->finished) {
        outcome.consistent = true;
        outcome.finished = true;
        return outcome;
    }

    // Gather the last state of every path the journal mentions.
    std::vector<std::string> paths;
    for (const TxEntry& entry : record->entries) {
        if (std::find(paths.begin(), paths.end(), entry.path) == paths.end()) {
            paths.push_back(entry.path);
        }
    }

    bool consistent = true;
    for (const std::string& path : paths) {
        auto last = last_entry_for(*record, path);
        if (!last) {
            continue;
        }
        // Older journals may record staging without repeating the backup path.
        for (const TxEntry& previous : record->entries) {
            if (previous.path == path && !previous.backup_path.empty() &&
                last->backup_path.empty()) {
                last->backup_path = previous.backup_path;
            }
        }
        RecoveryItem item;
        item.path = path;

        switch (last->phase) {
            case TxPhase::kCommitted: {
                if (!last->digest.empty()) {
                    std::uint64_t size = 0;
                    std::string digest;
                    const fs::path target = path_from_utf8(join_absolute(
                        last->write_to_source_root ? record->header.source_root
                                                   : record->header.target_root, path));
                    if (!hash_file(target, &size, &digest, nullptr) ||
                        digest != last->digest || size != last->size_bytes) {
                        item.action = RecoveryAction::kNeedsAttention;
                        item.detail = "已提交内容与记录不符，保留现场";
                        consistent = false;
                        break;
                    }
                }
                item.action = RecoveryAction::kCompleted;
                item.detail = "已提交，保留现场";
                break;
            }
            case TxPhase::kStaged: {
                const fs::path target = path_from_utf8(join_absolute(
                    last->write_to_source_root ? record->header.source_root
                                               : record->header.target_root, path));
                std::error_code target_code;
                if (!fs::exists(target, target_code) && !last->backup_path.empty()) {
                    fs::copy_file(path_from_utf8(last->backup_path), target,
                                  fs::copy_options::none, target_code);
                    if (target_code) {
                        item.action = RecoveryAction::kNeedsAttention;
                        item.detail = "暂存期间目标缺失，备份恢复失败";
                        consistent = false;
                        break;
                    }
                }
                if (!last->staged_path.empty()) {
                    std::error_code code;
                    fs::remove(path_from_utf8(last->staged_path), code);
                    if (code) {
                        item.action = RecoveryAction::kNeedsAttention;
                        item.detail = "暂存文件清理失败，保留恢复入口";
                        consistent = false;
                        break;
                    }
                }
                item.action = RecoveryAction::kRemovedStaged;
                item.detail = "未提交的暂存内容已清理，目标未改动";
                break;
            }
            case TxPhase::kBackedUp: {
                if (last->backup_path.empty()) {
                    item.action = RecoveryAction::kNeedsAttention;
                    item.detail = "记录了备份但没有备份路径，需要人工核对";
                    consistent = false;
                    break;
                }
                const fs::path backup = path_from_utf8(last->backup_path);
                // The write went to this end for a pull, so the recovery restores
                // into the same root the backup came from.
                const std::string write_root = last->write_to_source_root
                                                   ? record->header.source_root
                                                   : record->header.target_root;
                const fs::path target =
                    path_from_utf8(join_absolute(write_root, path));
                std::error_code code;
                if (!fs::exists(backup, code)) {
                    item.action = RecoveryAction::kNeedsAttention;
                    item.detail = "备份文件不存在，需要人工核对";
                    consistent = false;
                    break;
                }
                std::uint64_t backup_size = 0;
                std::string backup_digest;
                if (!hash_file(backup, &backup_size, &backup_digest, nullptr)) {
                    item.action = RecoveryAction::kNeedsAttention;
                    item.detail = "备份文件无法核验，需要人工核对";
                    consistent = false;
                    break;
                }
                const bool target_exists = fs::exists(target, code);
                if (code) {
                    item.action = RecoveryAction::kNeedsAttention;
                    item.detail = "目标状态无法核验，需要人工核对";
                    consistent = false;
                    break;
                }
                if (target_exists) {
                    std::uint64_t target_size = 0;
                    std::string target_digest;
                    if (!hash_file(target, &target_size, &target_digest, nullptr)) {
                        item.action = RecoveryAction::kNeedsAttention;
                        item.detail = "现有目标无法读取，保留现场等待人工核对";
                        consistent = false;
                        break;
                    }
                    if (target_size != backup_size || target_digest != backup_digest) {
                        item.action = RecoveryAction::kNeedsAttention;
                        item.detail = "目标在恢复期间发生变化，保留现场等待人工核对";
                        consistent = false;
                        break;
                    }
                } else {
                    fs::create_directories(target.parent_path(), code);
                    if (!code) fs::copy_file(backup, target, fs::copy_options::none, code);
                }
                if (code) {
                    item.action = RecoveryAction::kNeedsAttention;
                    item.detail = "无法从备份恢复，需要人工核对";
                    consistent = false;
                    break;
                }
                item.action = RecoveryAction::kRestoredBackup;
                item.detail = "已用备份恢复原内容";
                break;
            }
            case TxPhase::kPlanned:
            case TxPhase::kFailed:
            case TxPhase::kSkipped:
            case TxPhase::kRolledBack: {
                item.action = RecoveryAction::kNone;
                item.detail = "该路径没有产生写入";
                break;
            }
            case TxPhase::kFinished: {
                item.action = RecoveryAction::kNone;
                break;
            }
        }
        outcome.items.push_back(std::move(item));
    }

    outcome.consistent = consistent;
    if (consistent) {
        if (record->truncated_tail_bytes != 0) {
            fs::path partial = journal;
            partial += ".incomplete";
            std::error_code tail_code;
            fs::copy_file(journal, partial, fs::copy_options::overwrite_existing, tail_code);
            if (!tail_code) {
                const auto bytes = fs::file_size(journal, tail_code);
                if (!tail_code) fs::resize_file(journal, bytes - record->truncated_tail_bytes, tail_code);
            }
            if (tail_code) {
                outcome.consistent = false;
                outcome.failure = "截断日志尾部未能保留与整理";
                return outcome;
            }
        }
        outcome.finished = append_tx_finish(journal, record->header, record->cancelled,
                                             record->failure);
        if (!outcome.finished) {
            outcome.consistent = false;
            outcome.failure = "恢复完成记录写入失败，保留恢复入口";
        }
    } else {
        outcome.failure = "存在待核对内容，事务保持未完成";
    }
    return outcome;
}

std::vector<RecoveryOutcome> recover_pending(const std::filesystem::path& data_space_root) {
    std::vector<RecoveryOutcome> outcomes;
    for (const fs::path& journal : find_unfinished_journals(data_space_root)) {
        // Deployment recovery also owns its durable receipt and source scope.
        // Leave these journals to the deployment controller.
        const std::string name = path_to_utf8(journal.filename());
        const std::string suffix = "-deploy.jsonl";
        if (name.size() >= suffix.size() &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            continue;
        }
        outcomes.push_back(recover_transaction(data_space_root, journal));
    }
    return outcomes;
}

RetentionOutcome apply_retention(const std::filesystem::path& data_space_root,
                                 const RetentionPolicy& policy, std::int64_t now_unix_seconds) {
    (void)now_unix_seconds;
    RetentionOutcome outcome;
    // Age is compared in the file clock that last_write_time reports, so a host
    // whose file clock has a different epoch cannot make everything look either
    // brand new or decades old.
    const fs::file_time_type now = fs::file_time_type::clock::now();
    const auto older_than = [&now](const fs::file_time_type& time, std::uint32_t days) {
        return now - time > std::chrono::hours(24 * static_cast<std::int64_t>(days));
    };

    auto remove_tree_older_than = [&](const fs::path& root, std::uint32_t days,
                                      std::size_t limit, std::size_t* removed) {
        std::error_code code;
        if (!fs::is_directory(root, code)) {
            return;
        }
        // One task keeps one directory. Its age is the newest write inside it,
        // because adding a file does not reliably update the directory itself.
        struct Candidate {
            fs::file_time_type newest;
            fs::path path;
        };
        std::vector<Candidate> candidates;
        for (const fs::directory_entry& entry : fs::directory_iterator(root, code)) {
            if (code) {
                break;
            }
            const auto record = read_tx_journal(
                tx_journal_path(data_space_root, path_to_utf8(entry.path().filename())));
            if (!record || !record->finished || record->corrupted) continue;
            // Only the files inside decide the age of a task: touching a
            // directory (adding or renaming an entry in it) updates the
            // directory's own timestamp, so a directory would always look fresh.
            fs::file_time_type newest{};
            std::error_code walk_code;
            for (const fs::directory_entry& nested :
                 fs::recursive_directory_iterator(entry.path(), walk_code)) {
                if (walk_code) {
                    break;
                }
                std::error_code kind_code;
                if (!nested.is_regular_file(kind_code)) {
                    continue;
                }
                const fs::file_time_type time = nested.last_write_time(walk_code);
                if (!walk_code && (newest == fs::file_time_type{} || time > newest)) {
                    newest = time;
                }
            }
            if (newest == fs::file_time_type{}) {
                // A task directory without files has no age of its own; fall back
                // to the directory timestamp.
                newest = entry.last_write_time(walk_code);
            }
            candidates.push_back(Candidate{newest, entry.path()});
        }
        if (candidates.empty()) {
            return;
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& left, const Candidate& right) {
                      return left.newest < right.newest;
                  });

        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const bool too_old = older_than(candidates[index].newest, days);
            const bool beyond_limit = candidates.size() - index > limit;
            if (!too_old && !beyond_limit) {
                continue;
            }
            std::error_code remove_code;
            const std::uintmax_t size = fs::is_directory(candidates[index].path)
                                            ? 0
                                            : fs::file_size(candidates[index].path, remove_code);
            std::error_code tree_code;
            fs::remove_all(candidates[index].path, tree_code);
            if (tree_code) {
                outcome.failure = "无法清理: " + path_to_utf8(candidates[index].path);
                continue;
            }
            outcome.bytes_freed += size;
            ++(*removed);
        }
    };

    const fs::path backup = tx_work_root(data_space_root) / "backup";
    remove_tree_older_than(backup, policy.backup_days, policy.max_backup_tasks,
                           &outcome.backups_removed);

    const fs::path recycle = tx_recycle_root(data_space_root);
    // The recycle area holds files, not task directories: remove the oldest
    // entries beyond the limit or older than the policy.
    std::error_code code;
    if (fs::is_directory(recycle, code) && find_unfinished_journals(data_space_root).empty()) {
        std::vector<std::pair<fs::file_time_type, fs::path>> entries;
        for (const fs::directory_entry& entry : fs::directory_iterator(recycle, code)) {
            if (code) {
                break;
            }
            entries.emplace_back(entry.last_write_time(code), entry.path());
        }
        std::sort(entries.begin(), entries.end(),
                  [](const auto& left, const auto& right) { return left.first < right.first; });
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const bool too_old = older_than(entries[index].first, policy.recycle_days);
            const bool beyond_limit =
                entries.size() - index > policy.max_recycle_entries;
            if (!too_old && !beyond_limit) {
                continue;
            }
            std::error_code size_code;
            const std::uintmax_t size = fs::is_directory(entries[index].second)
                                            ? 0
                                            : fs::file_size(entries[index].second, size_code);
            std::error_code remove_code;
            fs::remove_all(entries[index].second, remove_code);
            if (remove_code) {
                outcome.failure = "无法清理回收站: " + path_to_utf8(entries[index].second);
                continue;
            }
            outcome.bytes_freed += size;
            ++outcome.recycle_removed;
        }
    }

    return outcome;
}

}  // namespace stsync::desktop
