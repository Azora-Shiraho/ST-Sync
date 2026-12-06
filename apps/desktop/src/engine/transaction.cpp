#include "engine/transaction.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#include "engine/toolchain.hpp"

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

constexpr const char* kWorkDirectory = ".stsync";
constexpr const char* kTransactionsDirectory = "transactions";
constexpr const char* kStagingDirectory = "staging";
constexpr const char* kBackupDirectory = "backup";
constexpr const char* kRecycleDirectory = "recycle";

protocol::JsonValue entry_to_json(const TxHeader& header, const TxEntry& entry) {
    protocol::JsonObject object;
    object.emplace_back("task_id", protocol::JsonValue::string(header.task_id));
    object.emplace_back("mapping_id", protocol::JsonValue::string(header.mapping_id));
    object.emplace_back("device_pair", protocol::JsonValue::string(header.device_pair));
    object.emplace_back("generation", protocol::JsonValue::integer(
                                          static_cast<std::int64_t>(header.generation)));
    object.emplace_back("path", protocol::JsonValue::string(entry.path));
    object.emplace_back("action", protocol::JsonValue::string(entry.action));
    object.emplace_back("phase", protocol::JsonValue::string(to_string(entry.phase)));
    object.emplace_back("backup_path", protocol::JsonValue::string(entry.backup_path));
    object.emplace_back("staged_path", protocol::JsonValue::string(entry.staged_path));
    object.emplace_back("digest", protocol::JsonValue::string(entry.digest));
    object.emplace_back("size_bytes", protocol::JsonValue::integer(
                                          static_cast<std::int64_t>(entry.size_bytes)));
    object.emplace_back("write_to_source_root",
                        protocol::JsonValue::boolean(entry.write_to_source_root));
    object.emplace_back("restored", protocol::JsonValue::boolean(entry.restored));
    object.emplace_back("detail", protocol::JsonValue::string(entry.detail));
    return protocol::JsonValue::object(std::move(object));
}

std::string read_text(const fs::path& file, bool* ok) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        *ok = false;
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    *ok = true;
    return buffer.str();
}

TxEntry entry_from_json(const protocol::JsonValue& value) {
    TxEntry entry;
    if (const protocol::JsonValue* field = value.find("path")) {
        entry.path = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("action")) {
        entry.action = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("phase")) {
        if (const auto phase = parse_tx_phase(std::string(field->as_string()))) {
            entry.phase = *phase;
        }
    }
    if (const protocol::JsonValue* field = value.find("backup_path")) {
        entry.backup_path = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("staged_path")) {
        entry.staged_path = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("digest")) {
        entry.digest = std::string(field->as_string());
    }
    if (const protocol::JsonValue* field = value.find("size_bytes")) {
        entry.size_bytes = static_cast<std::uint64_t>(protocol::json_int64(field, 0));
    }
    if (const protocol::JsonValue* field = value.find("restored")) {
        entry.restored = field->as_bool(false);
    }
    if (const protocol::JsonValue* field = value.find("write_to_source_root")) {
        entry.write_to_source_root = field->as_bool(false);
    }
    if (const protocol::JsonValue* field = value.find("detail")) {
        entry.detail = std::string(field->as_string());
    }
    return entry;
}

}  // namespace

const char* to_string(TxPhase phase) {
    switch (phase) {
        case TxPhase::kPlanned:
            return "planned";
        case TxPhase::kBackedUp:
            return "backed_up";
        case TxPhase::kStaged:
            return "staged";
        case TxPhase::kCommitted:
            return "committed";
        case TxPhase::kFailed:
            return "failed";
        case TxPhase::kSkipped:
            return "skipped";
        case TxPhase::kRolledBack:
            return "rolled_back";
        case TxPhase::kFinished:
            return "finished";
    }
    return "unknown";
}

std::optional<TxPhase> parse_tx_phase(std::string_view text) {
    if (text == "planned") {
        return TxPhase::kPlanned;
    }
    if (text == "backed_up") {
        return TxPhase::kBackedUp;
    }
    if (text == "staged") {
        return TxPhase::kStaged;
    }
    if (text == "committed") {
        return TxPhase::kCommitted;
    }
    if (text == "failed") {
        return TxPhase::kFailed;
    }
    if (text == "skipped") {
        return TxPhase::kSkipped;
    }
    if (text == "rolled_back") {
        return TxPhase::kRolledBack;
    }
    if (text == "finished") {
        return TxPhase::kFinished;
    }
    return std::nullopt;
}

std::filesystem::path tx_work_root(const std::filesystem::path& data_space_root) {
    return data_space_root / kWorkDirectory;
}

std::filesystem::path tx_journal_path(const std::filesystem::path& data_space_root,
                                      const std::string& task_id) {
    return tx_work_root(data_space_root) / kTransactionsDirectory / (task_id + ".jsonl");
}

std::filesystem::path tx_backup_root(const std::filesystem::path& data_space_root,
                                     const std::string& task_id) {
    return tx_work_root(data_space_root) / kBackupDirectory / task_id;
}

std::filesystem::path tx_staging_root(const std::filesystem::path& data_space_root,
                                      const std::string& task_id) {
    return tx_work_root(data_space_root) / kStagingDirectory / task_id;
}

std::filesystem::path tx_recycle_root(const std::filesystem::path& data_space_root) {
    return tx_work_root(data_space_root) / kRecycleDirectory;
}

std::filesystem::path backup_path_for(const std::filesystem::path& backup_root,
                                      const std::string& relative_path) {
    fs::path result = backup_root;
    std::string component;
    for (const char character : relative_path) {
        if (character == '/' || character == '\\') {
            if (!component.empty()) {
                result /= path_from_utf8(component);
                component.clear();
            }
            continue;
        }
        component.push_back(character);
    }
    if (!component.empty()) {
        result /= path_from_utf8(component);
    }
    return result;
}

std::filesystem::path staging_file_path(const std::filesystem::path& staging_root,
                                       const std::string& relative_path) {
    return backup_path_for(staging_root, relative_path);
}

std::string tx_record_to_json(const TxHeader& header, const TxEntry& entry) {
    return protocol::write_canonical(entry_to_json(header, entry));
}

std::string tx_finish_to_json(const TxHeader& header, bool cancelled, const std::string& failure) {
    protocol::JsonObject object;
    object.emplace_back("task_id", protocol::JsonValue::string(header.task_id));
    object.emplace_back("phase", protocol::JsonValue::string("finished"));
    object.emplace_back("cancelled", protocol::JsonValue::boolean(cancelled));
    object.emplace_back("failure", protocol::JsonValue::string(failure));
    return protocol::write_canonical(protocol::JsonValue::object(std::move(object)));
}

bool append_tx_line(const std::filesystem::path& journal, const std::string& line) {
    std::error_code code;
    fs::create_directories(journal.parent_path(), code);
    std::string payload = line;
    if (!payload.empty() && payload.back() != '\n') {
        payload.push_back('\n');
    }
#if defined(_WIN32)
    HANDLE handle = ::CreateFileW(
        journal.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool ok = true;
    const char* ptr = payload.data();
    std::size_t remaining = payload.size();
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        ptr += written;
        remaining -= written;
    }
    if (ok) {
        ok = ::FlushFileBuffers(handle) != 0;
    }
    ::CloseHandle(handle);
    return ok;
#else
    const int fd = ::open(journal.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        return false;
    }
    bool ok = true;
    const char* ptr = payload.data();
    std::size_t remaining = payload.size();
    while (remaining > 0) {
        const ssize_t written = ::write(fd, ptr, remaining);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            ok = false;
            break;
        }
        if (written == 0) {
            ok = false;
            break;
        }
        ptr += written;
        remaining -= static_cast<std::size_t>(written);
    }
    if (ok) {
        ok = ::fsync(fd) == 0;
    }
    ::close(fd);
    return ok;
#endif
}

bool append_tx_header(const std::filesystem::path& journal, const TxHeader& header) {
    protocol::JsonObject object;
    object.emplace_back("phase", protocol::JsonValue::string("planned"));
    object.emplace_back("task_id", protocol::JsonValue::string(header.task_id));
    object.emplace_back("mapping_id", protocol::JsonValue::string(header.mapping_id));
    object.emplace_back("device_pair", protocol::JsonValue::string(header.device_pair));
    object.emplace_back("source_root", protocol::JsonValue::string(header.source_root));
    object.emplace_back("target_root", protocol::JsonValue::string(header.target_root));
    object.emplace_back("created_utc", protocol::JsonValue::string(header.created_utc));
    object.emplace_back("generation", protocol::JsonValue::integer(
                                          static_cast<std::int64_t>(header.generation)));
    return append_tx_line(journal, protocol::write_canonical(protocol::JsonValue::object(std::move(object))));
}

bool append_tx_entry(const std::filesystem::path& journal, const TxHeader& header,
                     const TxEntry& entry) {
    return append_tx_line(journal, tx_record_to_json(header, entry));
}

bool append_tx_finish(const std::filesystem::path& journal, const TxHeader& header, bool cancelled,
                      const std::string& failure) {
    return append_tx_line(journal, tx_finish_to_json(header, cancelled, failure));
}

std::optional<TxRecord> read_tx_journal(const std::filesystem::path& journal) {
    bool ok = false;
    const std::string text = read_text(journal, &ok);
    if (!ok) {
        return std::nullopt;
    }

    TxRecord record;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        protocol::JsonError error;
        const auto parsed = protocol::parse_json(line, &error);
        if (!parsed) {
            // A partially written last line is expected after a crash: it is
            // dropped instead of invalidating the whole journal.
            if (lines.eof()) {
                const auto newline = text.find_last_of('\n');
                record.truncated_tail_bytes = static_cast<std::uint64_t>(
                    newline == std::string::npos ? text.size() : text.size() - newline - 1);
            } else {
                record.corrupted = true;
            }
            continue;
        }
        const protocol::JsonValue& value = *parsed;
        std::string phase = "planned";
        if (const protocol::JsonValue* field = value.find("phase")) {
            phase = std::string(field->as_string());
        }
        if (phase == "planned" && value.find("path") == nullptr) {
            if (const protocol::JsonValue* field = value.find("task_id")) {
                record.header.task_id = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("mapping_id")) {
                record.header.mapping_id = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("device_pair")) {
                record.header.device_pair = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("source_root")) {
                record.header.source_root = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("target_root")) {
                record.header.target_root = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("created_utc")) {
                record.header.created_utc = std::string(field->as_string());
            }
            if (const protocol::JsonValue* field = value.find("generation")) {
                record.header.generation =
                    static_cast<std::uint64_t>(protocol::json_int64(field, 0));
            }
            continue;
        }
        if (phase == "finished") {
            record.finished = true;
            if (const protocol::JsonValue* field = value.find("cancelled")) {
                record.cancelled = field->as_bool(false);
            }
            if (const protocol::JsonValue* field = value.find("failure")) {
                record.failure = std::string(field->as_string());
            }
            continue;
        }
        record.entries.push_back(entry_from_json(value));
    }

    if (record.header.task_id.empty() && record.entries.empty() && !record.finished) {
        return std::nullopt;
    }
    return record;
}

std::vector<std::filesystem::path> find_unfinished_journals(
    const std::filesystem::path& data_space_root) {
    std::vector<std::filesystem::path> result;
    const fs::path directory = tx_work_root(data_space_root) / kTransactionsDirectory;
    std::error_code code;
    if (!fs::is_directory(directory, code)) {
        return result;
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() != ".jsonl") {
            continue;
        }
        const auto record = read_tx_journal(entry.path());
        if (record && record->finished && !record->corrupted) {
            continue;
        }
        result.push_back(entry.path());
    }
    std::sort(result.begin(), result.end());
    std::reverse(result.begin(), result.end());
    return result;
}

std::optional<TxEntry> last_entry_for(const TxRecord& record, const std::string& path) {
    std::optional<TxEntry> found;
    for (const TxEntry& entry : record.entries) {
        if (entry.path == path) {
            found = entry;
        }
    }
    return found;
}

}  // namespace stsync::desktop
