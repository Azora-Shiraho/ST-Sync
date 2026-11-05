#include "engine/recovery_barrier.hpp"
#include "engine/profile_store.hpp"

#include <fstream>
#include <sstream>
#include <system_error>

#include "engine/toolchain.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

using protocol::JsonValue;

std::string read_file_text(const fs::path& file, bool* ok) {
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

fs::path with_suffix(const fs::path& file, const char* suffix) {
    fs::path result = file;
    result += suffix;
    return result;
}

// Writes `text` through a temporary file in the same directory and only then
// replaces the target, so a crash leaves either the previous or the next
// revision of the file.
bool write_atomic(const fs::path& file, const std::string& text, std::string* error) {
    std::error_code code;
    const fs::path directory = file.parent_path();
    if (!directory.empty()) {
        fs::create_directories(directory, code);
        if (code) {
            *error = "无法创建目录：" + path_to_utf8(directory) + "。";
            return false;
        }
    }

    const fs::path temporary = with_suffix(file, ".tmp");
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            *error = "无法写入临时文件：" + path_to_utf8(temporary) + "。";
            return false;
        }
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.flush();
        if (!stream) {
            *error = "写入临时文件失败：" + path_to_utf8(temporary) + "。";
            return false;
        }
    }

    // Keep one previous revision next to the file for recovery.
    const fs::path backup = with_suffix(file, ".bak");
    if (fs::exists(file, code) && !code) {
        std::error_code remove_code;
        fs::remove(backup, remove_code);
        std::error_code copy_code;
        fs::copy_file(file, backup, fs::copy_options::overwrite_existing, copy_code);
    }

    fs::rename(temporary, file, code);
    if (code) {
        // Windows cannot replace an existing file with rename; fall back to a
        // copy over the target, which still leaves the backup intact.
        std::error_code copy_code;
        fs::copy_file(temporary, file, fs::copy_options::overwrite_existing, copy_code);
        std::error_code remove_code;
        fs::remove(temporary, remove_code);
        if (copy_code) {
            *error = "无法替换档案文件：" + path_to_utf8(file) + "。";
            return false;
        }
    }
    return true;
}

}  // namespace

const char* to_string(StoreErrorKind kind) {
    switch (kind) {
        case StoreErrorKind::kMissing:
            return "missing";
        case StoreErrorKind::kUnreadable:
            return "unreadable";
        case StoreErrorKind::kInvalidJson:
            return "invalid_json";
        case StoreErrorKind::kUnknownSchema:
            return "unknown_schema";
        case StoreErrorKind::kWriteFailed:
            return "write_failed";
        case StoreErrorKind::kReplaceFailed:
            return "replace_failed";
    }
    return "unknown";
}

ProfileStore::ProfileStore(std::filesystem::path file) : m_file(std::move(file)) {}

std::filesystem::path ProfileStore::backup_file() const {
    return with_suffix(m_file, ".bak");
}

bool ProfileStore::exists() const {
    std::error_code code;
    return fs::exists(m_file, code) && !code;
}

std::optional<LoadedProfile> ProfileStore::parse(std::string_view text, StoreResult* error) {
    if (error != nullptr) {
        *error = StoreResult{};
    }
    protocol::JsonError json_error;
    const std::optional<JsonValue> value = protocol::parse_json(text, &json_error);
    if (!value.has_value()) {
        if (error != nullptr) {
            error->ok = false;
            error->error = StoreErrorKind::kInvalidJson;
            error->message = "档案不是有效的 JSON 文档。";
        }
        return std::nullopt;
    }
    const std::optional<Profile> profile = profile_from_json(*value);
    if (!profile.has_value()) {
        if (error != nullptr) {
            error->ok = false;
            error->error = StoreErrorKind::kUnknownSchema;
            error->message = "档案的 schema_version 不是支持的版本。";
        }
        return std::nullopt;
    }
    LoadedProfile loaded;
    loaded.profile = *profile;
    if (error != nullptr) {
        error->ok = true;
    }
    return loaded;
}

std::optional<LoadedProfile> ProfileStore::load(StoreResult* error) const {
    if (error != nullptr) {
        *error = StoreResult{};
    }

    std::error_code code;
    if (!fs::exists(m_file, code) || code) {
        if (error != nullptr) {
            error->ok = false;
            error->error = StoreErrorKind::kMissing;
            error->message = "尚未保存目录档案：" + path_to_utf8(m_file) + "。";
        }
        return std::nullopt;
    }

    bool read_ok = false;
    const std::string text = read_file_text(m_file, &read_ok);
    if (!read_ok) {
        if (error != nullptr) {
            error->ok = false;
            error->error = StoreErrorKind::kUnreadable;
            error->message = "无法读取档案文件：" + path_to_utf8(m_file) + "。";
        }
        return std::nullopt;
    }

    StoreResult primary;
    if (std::optional<LoadedProfile> loaded = parse(text, &primary)) {
        if (error != nullptr) {
            error->ok = true;
        }
        return loaded;
    }

    // The main file is unusable: fall back to the retained previous revision and
    // tell the caller, so the interface can offer to keep or replace it.
    const fs::path backup = backup_file();
    if (!fs::exists(backup, code) || code) {
        if (error != nullptr) {
            *error = primary;
        }
        return std::nullopt;
    }
    bool backup_read_ok = false;
    const std::string backup_text = read_file_text(backup, &backup_read_ok);
    if (!backup_read_ok) {
        if (error != nullptr) {
            *error = primary;
        }
        return std::nullopt;
    }
    StoreResult recovered;
    std::optional<LoadedProfile> loaded = parse(backup_text, &recovered);
    if (!loaded.has_value()) {
        if (error != nullptr) {
            *error = primary;
        }
        return std::nullopt;
    }
    loaded->recovered_from_backup = true;
    loaded->issues.push_back("主档案无法解析，已使用上一版备份：" + path_to_utf8(backup) + "。");
    if (error != nullptr) {
        error->ok = true;
        error->message = primary.message;
    }
    return loaded;
}

StoreResult ProfileStore::save(const Profile& profile, const RecoveryBarrier::Lease& recovery_permission) const {
    StoreResult result;
    const auto recovery_lease = application_recovery_barrier().writer(recovery_permission);
    if (!recovery_lease) { result.ok = false; result.error = StoreErrorKind::kWriteFailed; result.message = "事务恢复未完成，档案尚未保存。"; return result; }
    const JsonValue value = profile_to_json(profile);
    const std::string text = protocol::write_canonical(value) + "\n";

    std::string error_text;
    if (!write_atomic(m_file, text, &error_text)) {
        result.ok = false;
        result.error = StoreErrorKind::kWriteFailed;
        result.message = error_text;
        return result;
    }
    result.ok = true;
    return result;
}

StoreResult ProfileStore::remove() const {
    StoreResult result;
    const auto recovery_lease = application_recovery_barrier().writer();
    if (!recovery_lease) { result.ok = false; result.error = StoreErrorKind::kWriteFailed; result.message = "事务恢复未完成，档案尚未移除。"; return result; }
    std::error_code code;
    fs::remove(m_file, code);
    if (code) {
        result.ok = false;
        result.error = StoreErrorKind::kReplaceFailed;
        result.message = "无法删除档案文件：" + path_to_utf8(m_file) + "。";
        return result;
    }
    std::error_code backup_code;
    fs::remove(backup_file(), backup_code);
    result.ok = true;
    return result;
}

}  // namespace stsync::desktop
