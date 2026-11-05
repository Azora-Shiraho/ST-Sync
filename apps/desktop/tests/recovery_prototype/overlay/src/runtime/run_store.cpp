// Run store: the persisted run intent and process receipt of every instance.
//
// One JSON file per instance holds the user intent and the receipt of the last
// launch. Every write goes to a temporary file in the same directory and
// replaces the previous file in one step, so a crash leaves either the previous
// or the next revision and never a mixture of both.

#include "runtime/run_store.hpp"

#include <algorithm>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "engine/toolchain.hpp"
#include "stsync/protocol/json.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace stsync::desktop {

namespace {

namespace fs = std::filesystem;

using protocol::JsonMember;
using protocol::JsonObject;
using protocol::JsonValue;

constexpr int kSchemaVersion = 1;
constexpr const char* kFileSuffix = ".json";
constexpr const char* kTemporarySuffix = ".tmp";
constexpr std::size_t kMaxSimpleIdBytes = 64;

// Ids that consist of portable file name characters are used as they are. An id
// that starts with 'x' is encoded as well, so an encoded name can never collide
// with a plain one.
bool is_simple_id(const std::string& id) {
    if (id.empty() || id.size() > kMaxSimpleIdBytes || id == "." || id == "..") {
        return false;
    }
    if (id.front() == 'x' || id.front() == 'X') {
        return false;
    }
    for (const char character : id) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '.' ||
                          character == '_' || character == '-';
        if (!safe) {
            return false;
        }
    }
    return true;
}

std::string hex_encode(std::string_view text) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string result;
    result.reserve(text.size() * 2);
    for (const char character : text) {
        const auto byte = static_cast<unsigned char>(character);
        result.push_back(kDigits[byte >> 4]);
        result.push_back(kDigits[byte & 0x0f]);
    }
    return result;
}

int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

std::optional<std::string> hex_decode(std::string_view text) {
    if (text.empty() || text.size() % 2 != 0) {
        return std::nullopt;
    }
    std::string result;
    result.reserve(text.size() / 2);
    for (std::size_t index = 0; index < text.size(); index += 2) {
        const int high = hex_value(text[index]);
        const int low = hex_value(text[index + 1]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        result.push_back(static_cast<char>((high << 4) | low));
    }
    return result;
}

std::string file_stem_for(const std::string& instance_id) {
    if (is_simple_id(instance_id)) {
        return instance_id;
    }
    return "x" + hex_encode(instance_id);
}

std::optional<std::string> instance_id_from_stem(const std::string& stem) {
    if (!stem.empty() && (stem.front() == 'x' || stem.front() == 'X')) {
        return hex_decode(std::string_view(stem).substr(1));
    }
    return stem;
}

void set_member(JsonObject& object, std::string key, JsonValue value) {
    for (JsonMember& member : object) {
        if (member.first == key) {
            member.second = std::move(value);
            return;
        }
    }
    object.emplace_back(std::move(key), std::move(value));
}

void remove_member(JsonObject& object, std::string_view key) {
    object.erase(std::remove_if(object.begin(), object.end(),
                                [key](const JsonMember& member) { return member.first == key; }),
                 object.end());
}

bool read_text_file(const fs::path& file, std::string* text) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::string buffer((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        return false;
    }
    *text = std::move(buffer);
    return true;
}

bool replace_file(const fs::path& from, const fs::path& to) {
#if defined(_WIN32)
    // MoveFileExW replaces the target in one metadata operation, so a reader
    // sees the whole previous or the whole next revision.
    return MoveFileExW(from.c_str(), to.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code error;
    fs::rename(from, to, error);
    return !error;
#endif
}

bool write_atomically(const fs::path& target, const std::string& text, std::string* error) {
    std::error_code code;
    const fs::path directory = target.parent_path();
    if (!directory.empty()) {
        fs::create_directories(directory, code);
        if (code) {
            if (error != nullptr) {
                *error = "无法创建运行状态目录：" + path_to_utf8(directory) + "。";
            }
            return false;
        }
    }

    fs::path temporary = target;
    temporary += kTemporarySuffix;
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            if (error != nullptr) {
                *error = "无法写入运行状态临时文件：" + path_to_utf8(temporary) + "。";
            }
            return false;
        }
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.flush();
        if (!stream) {
            stream.close();
            std::error_code ignored;
            fs::remove(temporary, ignored);
            if (error != nullptr) {
                *error = "写入运行状态文件失败：" + path_to_utf8(temporary) + "。";
            }
            return false;
        }
    }

    if (!replace_file(temporary, target)) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        if (error != nullptr) {
            *error = "无法替换运行状态文件：" + path_to_utf8(target) + "。";
        }
        return false;
    }
    return true;
}

// Reads the stored document of one instance without interpreting it. A missing
// or unreadable file yields an empty object.
JsonObject read_document(const fs::path& file) {
    std::string text;
    if (!read_text_file(file, &text)) {
        return {};
    }
    const std::optional<JsonValue> parsed = protocol::parse_json(text);
    if (!parsed.has_value() || !parsed->is_object()) {
        return {};
    }
    return parsed->as_object();
}

bool write_document(const fs::path& file, const JsonObject& document, std::string* error) {
    return write_atomically(file, protocol::write_canonical(JsonValue::object(document)), error);
}

bool save_intent_for(const fs::path& file, const RunIntentState& state, std::string* error) {
    JsonObject document = read_document(file);
    set_member(document, "schema_version", JsonValue::integer(kSchemaVersion));
    set_member(document, "intent", run_intent_to_json(state));
    return write_document(file, document, error);
}

}  // namespace

RunStore::RunStore(std::filesystem::path directory) : m_directory(std::move(directory)) {}

std::filesystem::path RunStore::file_for(const std::string& instance_id) const {
    return m_directory / (file_stem_for(instance_id) + kFileSuffix);
}

StoredRunState RunStore::load(const std::string& instance_id, std::string* error) const {
    StoredRunState state;
    if (error) error->clear();
    const fs::path file = file_for(instance_id);

    std::error_code code;
    const auto status = fs::symlink_status(file, code);
    if (code == std::errc::no_such_file_or_directory || (!code && !fs::exists(status))) return state;
    if (code || !fs::is_regular_file(status)) {
        if (error) *error = "运行状态文件不可安全读取：" + path_to_utf8(file) + "。";
        return state;
    }

    std::string text;
    if (!read_text_file(file, &text)) {
        if (error != nullptr) {
            *error = "无法读取运行状态文件：" + path_to_utf8(file) + "。";
        }
        return state;
    }

    const std::optional<JsonValue> parsed = protocol::parse_json(text);
    if (!parsed.has_value() || !parsed->is_object()) {
        if (error != nullptr) {
            *error = "运行状态文件不是有效的 JSON 对象：" + path_to_utf8(file) + "。";
        }
        return state;
    }

    const auto invalid = [&](const char* reason) { if (error) *error = std::string(reason) + path_to_utf8(file) + "。"; };
    const auto* schema = parsed->find("schema_version");
    const auto* document_id = parsed->find("instance_id");
    if (!schema || !schema->is_int() || schema->as_int() != kSchemaVersion ||
        (document_id && (!document_id->is_string() || document_id->as_string() != instance_id)) ||
        (!parsed->find("intent") && !parsed->find("record"))) {
        invalid("运行记录结构、版本或实例身份无效："); return state;
    }
    if (const auto* intent = parsed->find("intent")) {
        const auto* version = intent->find("intent_version");
        const auto* generation = intent->find("last_generation");
        const auto* updated = intent->find("updated_utc");
        if (!intent->is_object() || !version || !generation || !updated || !updated->is_string() ||
            protocol::json_int64(version, -1) < 0 || protocol::json_int64(generation, -1) < 0) {
            invalid("运行意图字段不完整或计数无效："); return state;
        }
    }
    if (const JsonValue* intent = parsed->find("intent"); intent != nullptr) {
        if (const std::optional<RunIntentState> read = run_intent_from_json(*intent);
            read.has_value()) {
            state.intent = *read;
            state.intent_present = true;
        } else if (error != nullptr) {
            *error = "运行状态文件的运行意图字段无效：" + path_to_utf8(file) + "。";
        }
    }
    if (const JsonValue* record = parsed->find("record"); record != nullptr) {
        if (const std::optional<RunRecord> read = run_record_from_json(*record);
            read.has_value()) {
            if (read->instance_id != instance_id) {
                invalid("运行回执与文件实例不一致："); return state;
            }
            state.record = *read;
            state.record_present = true;
        } else if (error != nullptr) {
            *error = "运行状态文件的运行回执字段无效：" + path_to_utf8(file) + "。";
        }
    }
    return state;
}

bool RunStore::save_intent(const std::string& instance_id, const RunIntentState& state,
                           std::string* error) const {
    if (instance_id.empty()) {
        if (error != nullptr) {
            *error = "运行意图缺少实例身份，无法保存。";
        }
        return false;
    }
    return save_intent_for(file_for(instance_id), state, error);
}

bool RunStore::save_record(const RunRecord& record, std::string* error) const {
    if (record.instance_id.empty()) {
        if (error != nullptr) {
            *error = "运行回执缺少实例身份，无法保存。";
        }
        return false;
    }
    const fs::path file = file_for(record.instance_id);
    JsonObject document = read_document(file);
    set_member(document, "schema_version", JsonValue::integer(kSchemaVersion));
    set_member(document, "instance_id", JsonValue::string(record.instance_id));
    set_member(document, "record", run_record_to_json(record));
    return write_document(file, document, error);
}

bool RunStore::clear_record(const std::string& instance_id, std::string* error) const {
    std::string read_error;
    const auto stored = load(instance_id, &read_error);
    if (!read_error.empty()) { if (error) *error = read_error; return false; }
    if (!stored.record_present) return true;
    if (!stored.record || stored.record->generation == 0) {
        if (error) *error = "运行回执缺少有效代次，未清除历史。";
        return false;
    }
    // Clearing a stale main-PID receipt is not a process-tree drain proof.
    // Preserve the observed launch generation even for older record-only files.
    auto intent = stored.intent;
    intent.last_generation = std::max(intent.last_generation, stored.record->generation);
    JsonObject document = read_document(file_for(instance_id));
    remove_member(document, "record");
    set_member(document, "schema_version", JsonValue::integer(kSchemaVersion));
    set_member(document, "instance_id", JsonValue::string(instance_id));
    set_member(document, "intent", run_intent_to_json(intent));
    return write_document(file_for(instance_id), document, error);
}

std::vector<std::string> RunStore::instances(std::string* error) const {
    std::vector<std::string> result;
    if (error) error->clear();
    const auto fail = [&](const char* message) { if (error) *error = message; return std::vector<std::string>{}; };
    std::error_code code;
    const auto status = fs::symlink_status(m_directory, code);
    if (code == std::errc::no_such_file_or_directory || (!code && !fs::exists(status))) return result;
    if (code || !fs::is_directory(status) || fs::is_symlink(status)) return fail("运行状态目录不可安全读取。");
    fs::directory_iterator it(m_directory, code), end;
    if (code) return fail("无法枚举运行状态目录。");
    while (it != end) {
        const auto entry = *it;
        const auto path = entry.path();
        if (path.extension() == kFileSuffix) {
            const auto entry_status = entry.symlink_status(code);
            if (code || !fs::is_regular_file(entry_status)) return fail("运行记录不是普通文件。");
            // Installation journal shares this directory but is a distinct,
            // explicitly recognized format. A colliding real run record is not skipped.
            if (path.filename() == "install-task.json") {
                std::string text;
                if (!read_text_file(path, &text)) return fail("安装任务记录不可读取。");
                const auto document = protocol::parse_json(text);
                if (!document || !document->is_object()) return fail("安装任务记录无法识别。");
                if (!document->find("schema_version")) {
                    const auto* schema = document->find("schema");
                    const auto* source = document->find("source");
                    const auto text_field = [&](const char* key) {
                        const auto* value = document->find(key);
                        return value && value->is_string() && !value->as_string().empty();
                    };
                    if (!schema || !schema->is_int() || schema->as_int() != 1 || !source || !source->is_string() ||
                        (source->as_string() != "official_git" && source->as_string() != "launcher_install" && source->as_string() != "existing_directory") ||
                        !text_field("instance_id") || !text_field("instance_directory") || !text_field("data_space_root") || !text_field("entry_relative_path") ||
                        document->find("intent") || document->find("record")) return fail("安装任务记录结构无效，未将其当作无进程证据。");
                    it.increment(code);
                    if (code) return fail("运行状态枚举中断。");
                    continue;
                }
            }
            const std::string stem = path_to_utf8(path.stem());
            if (!stem.empty() && stem.front() != '.') {
                const auto id = instance_id_from_stem(stem);
                if (!id || id->empty()) return fail("运行记录文件名无效。");
                result.push_back(*id);
            }
        }
        it.increment(code);
        if (code) return fail("运行状态枚举中断。");
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::size_t RunStore::prune(const std::vector<std::string>& keep) {
    std::size_t removed = 0;
    for (const std::string& instance_id : instances()) {
        if (std::find(keep.begin(), keep.end(), instance_id) != keep.end()) {
            continue;
        }
        std::error_code code;
        if (fs::remove(file_for(instance_id), code) && !code) {
            ++removed;
        }
    }
    return removed;
}

}  // namespace stsync::desktop
