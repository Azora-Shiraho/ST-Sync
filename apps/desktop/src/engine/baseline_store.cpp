#include "engine/baseline_store.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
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

#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

constexpr const char* kBaselineDirectory = ".stsync";
constexpr const char* kBaselinesSubdirectory = "baselines";
constexpr const char* kHistoryFile = "history.json";
constexpr std::uint32_t kHistorySchema = 1;
// On-disk state is not a control frame. A 4,096-path paired inventory with
// maximum-length portable paths cannot round trip under the 256 KiB frame cap.
constexpr std::size_t kMaxBaselineBytes = 32 * 1024 * 1024;

std::string sanitize_mapping_id(const std::string& mapping_id) {
    std::string result;
    for (const char character : mapping_id) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '-' ||
                          character == '_' || character == '.';
        result.push_back(safe ? character : '_');
    }
    if (result.empty()) {
        result = "mapping";
    }
    return result;
}

protocol::JsonValue content_to_json(const core::ContentId& content) {
    protocol::JsonObject object;
    protocol::set_int64(object, "size_bytes", static_cast<std::int64_t>(content.size_bytes));
    object.emplace_back("algorithm",
                        protocol::JsonValue::string(content.digest.algorithm ==
                                                            core::HashAlgorithm::kSha256
                                                        ? "sha256"
                                                        : "unknown"));
    object.emplace_back("digest", protocol::JsonValue::string(content.digest.hex));
    protocol::set_int64(object, "mtime_ns", static_cast<std::int64_t>(content.mtime_ns));
    return protocol::JsonValue::object(std::move(object));
}

core::ContentId content_from_json(const protocol::JsonValue& value) {
    core::ContentId content;
    if (const protocol::JsonValue* field = value.find("size_bytes")) {
        content.size_bytes = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
    }
    if (const protocol::JsonValue* field = value.find("digest")) {
        content.digest = core::ContentDigest::from_hex(std::string(field->as_string()));
    }
    if (const protocol::JsonValue* field = value.find("mtime_ns")) {
        content.mtime_ns = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
    }
    return content;
}

protocol::JsonValue change_to_json(const core::ConsensusChange& change) {
    protocol::JsonObject object;
    object.emplace_back("path", protocol::JsonValue::string(change.path));
    object.emplace_back("outcome", protocol::JsonValue::string(to_string(change.outcome)));
    object.emplace_back("reason", protocol::JsonValue::string(change.reason));
    return protocol::JsonValue::object(std::move(object));
}

core::ConsensusChange change_from_json(const protocol::JsonValue& value) {
    core::ConsensusChange change;
    if (const protocol::JsonValue* field = value.find("path")) {
        change.path = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("reason")) {
        change.reason = std::string(field->as_string());
    }
    const std::string outcome =
        value.find("outcome") != nullptr ? std::string(value.find("outcome")->as_string())
                                         : std::string{};
    if (outcome == "added") {
        change.outcome = core::ConsensusOutcome::kAdded;
    } else if (outcome == "updated") {
        change.outcome = core::ConsensusOutcome::kUpdated;
    } else if (outcome == "cleared") {
        change.outcome = core::ConsensusOutcome::kCleared;
    } else if (outcome == "rejected") {
        change.outcome = core::ConsensusOutcome::kRejected;
    } else {
        change.outcome = core::ConsensusOutcome::kUnchanged;
    }
    return change;
}

bool read_file(const fs::path& path, std::string* text, std::string* error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        if (error != nullptr) {
            *error = "无法读取文件: " + path_to_utf8(path);
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    *text = buffer.str();
    return true;
}

// Atomic save that keeps the previous generation: the new content is written to
// a temporary file in the same directory and then moved over the target, so a
// reader never sees a half written baseline.
bool write_file_atomic(const fs::path& path, const std::string& text, std::string* error) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    if (code) {
        if (error != nullptr) {
            *error = "无法创建目录: " + path_to_utf8(path.parent_path());
        }
        return false;
    }

    fs::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            if (error != nullptr) {
                *error = "无法写入临时文件: " + path_to_utf8(temporary);
            }
            return false;
        }
        stream << text;
        stream.flush();
        if (!stream) {
            if (error != nullptr) {
                *error = "写入临时文件失败: " + path_to_utf8(temporary);
            }
            return false;
        }
    }

    if (fs::exists(path, code)) {
        fs::path previous = path;
        previous += ".bak";
        std::error_code previous_code;
        fs::copy_file(path, previous, fs::copy_options::overwrite_existing, previous_code);
        if (previous_code) {
            if (error) *error = "基线备份失败: " + path_to_utf8(path);
            return false;
        }
    }

#if defined(_WIN32)
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (error) *error = "无法原子替换文件: " + path_to_utf8(path);
        return false;
    }
#else
    std::error_code rename_code;
    fs::rename(temporary, path, rename_code);
    if (rename_code) {
        if (error) *error = "无法替换文件: " + path_to_utf8(path);
        return false;
    }
#endif
    return true;
}

// FNV-1a over the byte stream: a stable conclusion identity for one run, used as
// the basis of the acceptance fingerprint. Not a content hash, so the shared
// digest stays the only content hash in the project.
std::string stable_stream_hash(const std::vector<std::string>& lines) {
    std::uint64_t first = 1469598103934665603ull;
    std::uint64_t second = 1099511628211ull;
    for (const std::string& line : lines) {
        for (const char character : line) {
            const std::uint8_t byte = static_cast<std::uint8_t>(character);
            first ^= byte;
            first *= 1099511628211ull;
            second = (second + byte) * 6364136223846793005ull + 1442695040888963407ull;
        }
        first ^= 0xffu;
        first *= 1099511628211ull;
    }
    char buffer[40] = {};
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", static_cast<unsigned long long>(first),
                  static_cast<unsigned long long>(second));
    return buffer;
}

}  // namespace

protocol::JsonValue baseline_to_json(const core::Baseline& baseline) {
    protocol::JsonObject root;
    root.emplace_back("schema_version", protocol::JsonValue::integer(1));
    root.emplace_back("mapping_id", protocol::JsonValue::string(baseline.mapping_id));
    root.emplace_back("device_pair", protocol::JsonValue::string(baseline.device_pair));
    root.emplace_back("scope_id", protocol::JsonValue::string(baseline.scope_id));
    protocol::set_int64(root, "revision", static_cast<std::int64_t>(baseline.revision));

    protocol::JsonArray entries;
    entries.reserve(baseline.entries.size());
    for (const auto& [path, entry] : baseline.entries) {
        protocol::JsonObject object;
        object.emplace_back("path", protocol::JsonValue::string(path));
        object.emplace_back("state", protocol::JsonValue::string(
                                         entry.state == core::EntryState::kDeleted ? "deleted"
                                                                                   : "present"));
        object.emplace_back("content", content_to_json(entry.content));
        object.emplace_back("last_task_id", protocol::JsonValue::string(entry.last_task_id));
        protocol::set_int64(object, "revision", static_cast<std::int64_t>(entry.revision));
        entries.push_back(protocol::JsonValue::object(std::move(object)));
    }
    root.emplace_back("entries", protocol::JsonValue::array(std::move(entries)));
    return protocol::JsonValue::object(std::move(root));
}

std::optional<core::Baseline> baseline_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    const protocol::JsonValue* schema = value.find("schema_version");
    if (schema == nullptr) {
        return std::nullopt;
    }
    if (protocol::json_int64(schema, 0) != 1) {
        return std::nullopt;
    }

    core::Baseline baseline;
    if (const protocol::JsonValue* field = value.find("mapping_id")) {
        baseline.mapping_id = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("device_pair")) {
        baseline.device_pair = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("scope_id")) {
        baseline.scope_id = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("revision")) {
        baseline.revision = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
    }
    if (const protocol::JsonValue* entries = value.find("entries")) {
        for (const protocol::JsonValue& item : entries->as_array()) {
            core::BaselineEntry entry;
            core::ContentId content;
            std::string path;
            if (const protocol::JsonValue* field = item.find("path")) {
                path = std::string(field->as_string());
            }
            if (path.empty()) {
                continue;
            }
            if (const protocol::JsonValue* field = item.find("state")) {
                entry.state = std::string(field->as_string()) == "deleted"
                                  ? core::EntryState::kDeleted
                                  : core::EntryState::kPresent;
            }
            if (const protocol::JsonValue* field = item.find("content")) {
                content = content_from_json(*field);
            }
            if (const protocol::JsonValue* field = item.find("last_task_id")) {
                entry.last_task_id = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = item.find("revision")) {
                entry.revision = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
            }
            entry.content = content;
            baseline.entries[path] = std::move(entry);
        }
    }
    return baseline;
}

protocol::JsonValue history_to_json(const BaselineHistory& history) {
    protocol::JsonObject root;
    root.emplace_back("schema_version", protocol::JsonValue::integer(
                                            static_cast<std::int64_t>(history.schema_version)));
    protocol::JsonArray applied;
    applied.reserve(history.applied.size());
    for (const AppliedTask& task : history.applied) {
        protocol::JsonObject object;
        object.emplace_back("task_id", protocol::JsonValue::string(task.task_id));
        object.emplace_back("mapping_id", protocol::JsonValue::string(task.mapping_id));
        object.emplace_back("device_pair", protocol::JsonValue::string(task.device_pair));
        protocol::set_int64(object, "generation", static_cast<std::int64_t>(task.generation));
        object.emplace_back("applied_utc", protocol::JsonValue::string(task.applied_utc));
        protocol::set_int64(object, "added", static_cast<std::int64_t>(task.added));
        protocol::set_int64(object, "updated", static_cast<std::int64_t>(task.updated));
        protocol::set_int64(object, "cleared", static_cast<std::int64_t>(task.cleared));
        protocol::set_int64(object, "rejected", static_cast<std::int64_t>(task.rejected));
        protocol::JsonArray changes;
        changes.reserve(task.changes.size());
        for (const core::ConsensusChange& change : task.changes) {
            changes.push_back(change_to_json(change));
        }
        object.emplace_back("changes", protocol::JsonValue::array(std::move(changes)));
        applied.push_back(protocol::JsonValue::object(std::move(object)));
    }
    root.emplace_back("applied", protocol::JsonValue::array(std::move(applied)));
    return protocol::JsonValue::object(std::move(root));
}

std::optional<BaselineHistory> history_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    const protocol::JsonValue* schema = value.find("schema_version");
    if (schema == nullptr) {
        return std::nullopt;
    }
    if (protocol::json_int64(schema, 0) != static_cast<std::int64_t>(kHistorySchema)) {
        return std::nullopt;
    }
    BaselineHistory history;
    if (const protocol::JsonValue* applied = value.find("applied")) {
        for (const protocol::JsonValue& item : applied->as_array()) {
            AppliedTask task;
            if (const protocol::JsonValue* field = item.find("task_id")) {
                task.task_id = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = item.find("mapping_id")) {
                task.mapping_id = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = item.find("device_pair")) {
                task.device_pair = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = item.find("generation")) {
                task.generation = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
            }
            if (const protocol::JsonValue* field = item.find("applied_utc")) {
                task.applied_utc = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = item.find("added")) {
                task.added = static_cast<std::size_t>(protocol::json_int64(field, 0));
            }
            if (const protocol::JsonValue* field = item.find("updated")) {
                task.updated = static_cast<std::size_t>(protocol::json_int64(field, 0));
            }
            if (const protocol::JsonValue* field = item.find("cleared")) {
                task.cleared = static_cast<std::size_t>(protocol::json_int64(field, 0));
            }
            if (const protocol::JsonValue* field = item.find("rejected")) {
                task.rejected = static_cast<std::size_t>(protocol::json_int64(field, 0));
            }
            if (const protocol::JsonValue* changes = item.find("changes")) {
                for (const protocol::JsonValue& change : changes->as_array()) {
                    task.changes.push_back(change_from_json(change));
                }
            }
            history.applied.push_back(std::move(task));
        }
    }
    return history;
}

std::optional<core::Baseline> load_baseline_file(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size > kMaxBaselineBytes) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    std::string text(static_cast<std::size_t>(size), char{0});
    if (!input.read(text.data(), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) return std::nullopt;
    const auto parsed = protocol::parse_json(text, nullptr,
        {kMaxBaselineBytes, protocol::kMaxJsonDepth, protocol::kMaxJsonStringBytes});
    if (!parsed) {
        return std::nullopt;
    }
    return baseline_from_json(*parsed);
}

bool save_baseline_file(const std::filesystem::path& path, const core::Baseline& baseline) {
    const std::string text = protocol::write_canonical(baseline_to_json(baseline));
    if (text.size() > kMaxBaselineBytes) return false;
    return write_file_atomic(path, text, nullptr);
}

std::optional<BaselineHistory> load_history_file(const std::filesystem::path& path) {
    std::string text;
    if (!read_file(path, &text, nullptr)) {
        return std::nullopt;
    }
    const auto parsed = protocol::parse_json(text, nullptr);
    if (!parsed) {
        return std::nullopt;
    }
    return history_from_json(*parsed);
}

bool save_history_file(const std::filesystem::path& path, const BaselineHistory& history) {
    const std::string text = protocol::write_canonical(history_to_json(history));
    return write_file_atomic(path, text, nullptr);
}

core::TaskResultSet task_result_from_execution(const ExecuteOutcome& outcome,
                                               const std::string& mapping_id,
                                               const std::string& device_pair,
                                               std::uint64_t generation) {
    core::TaskResultSet result;
    result.task_id = outcome.task_id;
    result.mapping_id = mapping_id;
    result.device_pair = device_pair;
    result.generation = generation;

    for (const ExecuteItemResult& item : outcome.items) {
        core::ItemResult entry;
        entry.path = item.path;
        entry.detail = item.detail;
        if (!item.consensus_verified) {
            entry.outcome = core::VerificationOutcome::kSkipped;
            result.items.push_back(std::move(entry));
            continue;
        }
        switch (item.kind) {
            case ExecuteOpKind::kCopy:
            case ExecuteOpKind::kDelete: {
                if (!item.ok) {
                    entry.outcome = item.failure == ExecuteFailure::kCancelled
                                        ? core::VerificationOutcome::kSkipped
                                        : core::VerificationOutcome::kFailed;
                } else {
                    entry.outcome = core::VerificationOutcome::kDeployed;
                }
                break;
            }
            case ExecuteOpKind::kConfirm: {
                entry.outcome = item.ok ? core::VerificationOutcome::kVerified
                                        : core::VerificationOutcome::kFailed;
                break;
            }
            case ExecuteOpKind::kSkip:
            case ExecuteOpKind::kNone: {
                entry.outcome = core::VerificationOutcome::kSkipped;
                break;
            }
        }

        if (item.ok) {
            switch (item.kind) {
                case ExecuteOpKind::kDelete:
                    entry.result_state = core::EntrySnapshot::absent();
                    break;
                case ExecuteOpKind::kCopy:
                case ExecuteOpKind::kConfirm: {
                    if (item.digest.empty()) {
                        entry.result_state = core::EntrySnapshot::absent();
                        break;
                    }
                    core::ContentId content;
                    content.size_bytes = item.size_bytes;
                    content.digest = core::ContentDigest::from_hex(item.digest);
                    entry.result_state = core::EntrySnapshot::present(content);
                    break;
                }
                case ExecuteOpKind::kSkip:
                case ExecuteOpKind::kNone:
                    break;
            }
        }
        result.items.push_back(std::move(entry));
    }
    return result;
}

AppliedTask record_execution(core::Baseline& baseline, const ExecuteOutcome& outcome,
                             const std::string& applied_utc) {
    const core::TaskResultSet results =
        task_result_from_execution(outcome, baseline.mapping_id, baseline.device_pair, 0);
    const std::vector<core::ConsensusChange> changes =
        core::apply_task_result(baseline, results, core::ConsensusOptions{});

    AppliedTask applied;
    applied.task_id = outcome.task_id;
    applied.mapping_id = baseline.mapping_id;
    applied.device_pair = baseline.device_pair;
    applied.applied_utc = applied_utc;
    applied.changes = changes;
    for (const core::ConsensusChange& change : changes) {
        switch (change.outcome) {
            case core::ConsensusOutcome::kAdded:
                ++applied.added;
                break;
            case core::ConsensusOutcome::kUpdated:
                ++applied.updated;
                break;
            case core::ConsensusOutcome::kCleared:
                ++applied.cleared;
                break;
            case core::ConsensusOutcome::kRejected:
                ++applied.rejected;
                break;
            case core::ConsensusOutcome::kUnchanged:
                break;
        }
    }
    return applied;
}

BaselineStore::BaselineStore(std::filesystem::path data_space_root, std::string scope_id)
    : m_root(std::move(data_space_root)), m_scope_id(std::move(scope_id)) {}

std::filesystem::path BaselineStore::directory() const {
    return m_root / kBaselineDirectory / kBaselinesSubdirectory;
}

std::filesystem::path BaselineStore::baseline_path(const std::string& mapping_id) const {
    const std::string scope = m_scope_id.empty() ? std::string{} :
        "-" + core::sha256_hex(m_scope_id).substr(0, 24);
    return directory() / (sanitize_mapping_id(mapping_id) + scope + ".json");
}

std::filesystem::path BaselineStore::history_path() const {
    return m_root / kBaselineDirectory / kHistoryFile;
}

core::Baseline BaselineStore::load(const std::string& mapping_id, const std::string& device_pair,
                                   std::string* error) const {
    const fs::path path = baseline_path(mapping_id);
    const auto loaded = load_baseline_file(path);
    if (!loaded) {
        if (fs::exists(path)) {
            if (error != nullptr) {
                *error = "基线文件损坏: " + path_to_utf8(path);
            }
        }
        core::Baseline empty;
        empty.mapping_id = mapping_id;
        empty.device_pair = device_pair;
        empty.scope_id = m_scope_id;
        return empty;
    }
    core::Baseline baseline = *loaded;
    if ((!baseline.mapping_id.empty() && baseline.mapping_id != mapping_id) ||
        (!baseline.device_pair.empty() && baseline.device_pair != device_pair) ||
        (!baseline.scope_id.empty() && baseline.scope_id != m_scope_id)) {
        if (error) *error = "基线身份与当前映射或设备关系不一致";
        core::Baseline empty;
        empty.mapping_id = mapping_id;
        empty.device_pair = device_pair;
        empty.scope_id = m_scope_id;
        return empty;
    }
    if (baseline.mapping_id.empty()) {
        baseline.mapping_id = mapping_id;
    }
    if (baseline.device_pair.empty()) {
        baseline.device_pair = device_pair;
    }
    if (baseline.scope_id.empty()) {
        baseline.scope_id = m_scope_id;
    }
    return baseline;
}

bool BaselineStore::save(const core::Baseline& baseline, std::string* error) const {
    if (!m_scope_id.empty() && baseline.scope_id != m_scope_id) {
        if (error != nullptr) *error = "基线资料范围与当前存储身份不一致";
        return false;
    }
    const BaselineStore scoped_store(m_root, baseline.scope_id);
    const fs::path path = scoped_store.baseline_path(baseline.mapping_id);
    if (save_baseline_file(path, baseline)) {
        return true;
    }
    if (error != nullptr) {
        *error = "无法保存基线: " + path_to_utf8(path);
    }
    return false;
}

bool BaselineStore::record(const AppliedTask& applied, std::string* error) const {
    BaselineHistory existing = history(error);
    existing.schema_version = kHistorySchema;
    existing.applied.insert(existing.applied.begin(), applied);
    constexpr std::size_t kMaxApplied = 200;
    if (existing.applied.size() > kMaxApplied) {
        existing.applied.resize(kMaxApplied);
    }
    if (save_history_file(history_path(), existing)) {
        return true;
    }
    if (error != nullptr) {
        *error = "无法保存同步历史: " + path_to_utf8(history_path());
    }
    return false;
}

BaselineHistory BaselineStore::history(std::string* error) const {
    const auto loaded = load_history_file(history_path());
    if (!loaded) {
        if (fs::exists(history_path()) && error != nullptr) {
            *error = "同步历史文件损坏: " + path_to_utf8(history_path());
        }
        return BaselineHistory{};
    }
    return *loaded;
}

std::vector<std::string> BaselineStore::stored_mappings() const {
    std::vector<std::string> result;
    std::error_code code;
    const fs::path path = directory();
    if (!fs::is_directory(path, code)) {
        return result;
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(path, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() != ".json") {
            continue;
        }
        result.push_back(path_to_utf8(entry.path().stem()));
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::string baseline_stream_fingerprint(const core::Baseline& baseline) {
    std::vector<std::string> lines;
    lines.reserve(baseline.entries.size() + 2);
    lines.push_back(baseline.mapping_id);
    lines.push_back(baseline.device_pair);
    lines.push_back(baseline.scope_id);
    for (const auto& [path, entry] : baseline.entries) {
        lines.push_back(path + "|" + (entry.state == core::EntryState::kDeleted ? "d" : "p") + "|" +
                        entry.content.digest.hex + "|" + std::to_string(entry.content.size_bytes));
    }
    return stable_stream_hash(lines);
}

}  // namespace stsync::desktop
