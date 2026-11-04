#include "stsync/protocol/messages.hpp"

#include <algorithm>
#include <charconv>
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::protocol {
namespace {

void put_string(JsonObject& object, std::string key, const std::string& value, bool omit_empty = true) {
    if (omit_empty && value.empty()) {
        return;
    }
    object.emplace_back(std::move(key), JsonValue::string(value));
}

void put_bool(JsonObject& object, std::string key, bool value) {
    object.emplace_back(std::move(key), JsonValue::boolean(value));
}

void put_u32(JsonObject& object, std::string key, std::uint32_t value) {
    object.emplace_back(std::move(key), JsonValue::integer(static_cast<std::int64_t>(value)));
}

std::string get_string(const JsonValue& object, std::string_view key, std::string fallback = {}) {
    const JsonValue* value = object.find(key);
    if (value == nullptr || !value->is_string()) {
        return fallback;
    }
    return std::string(value->as_string());
}

std::uint64_t get_u64(const JsonValue& object, std::string_view key, std::uint64_t fallback = 0) {
    const JsonValue* value = object.find(key);
    const std::int64_t parsed = json_int64(value, -1);
    if (parsed < 0) {
        return fallback;
    }
    return static_cast<std::uint64_t>(parsed);
}

std::uint32_t get_u32(const JsonValue& object, std::string_view key, std::uint32_t fallback = 0) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        return fallback;
    }
    if (value->is_int() || value->is_double()) {
        return static_cast<std::uint32_t>(value->as_int(static_cast<std::int64_t>(fallback)));
    }
    return fallback;
}

bool get_bool(const JsonValue& object, std::string_view key, bool fallback = false) {
    const JsonValue* value = object.find(key);
    return value == nullptr ? fallback : value->as_bool(fallback);
}

bool get_digest(const JsonValue& object, std::string_view key, std::string& digest) {
    digest = get_string(object, key);
    if (digest.empty()) {
        return true;
    }
    constexpr std::string_view kPrefix = "sha256:";
    if (digest.rfind(kPrefix, 0) != 0 || digest.size() != kPrefix.size() + 64) {
        return false;
    }
    return true;
}

// 64-bit values travel as decimal strings (§5); a JSON integer is accepted too.
bool get_decimal_u64(const JsonValue& object, std::string_view key, std::uint64_t& out) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        return false;
    }
    const std::int64_t parsed = json_int64(value, -1);
    if (parsed < 0) {
        return false;
    }
    out = static_cast<std::uint64_t>(parsed);
    return true;
}

bool is_task_direction(std::string_view direction) {
    return direction.empty() || direction == "receive" || direction == "serve";
}

bool is_query_record_state(std::string_view state) {
    return state == "pending" || state == "verified" || state == "complete" ||
           state == "failed" || state == "interrupted";
}

constexpr std::uint64_t kMaxQueryTaskBytes = 8ull * 1024 * 1024 * 1024;  // §14.2 per file
constexpr std::size_t kMaxQueryTaskIds = 64;

}  // namespace

std::string ProtocolVersion::text() const {
    return std::to_string(major) + "." + std::to_string(minor);
}

bool parse_protocol_version(std::string_view text, ProtocolVersion& version) {
    const std::size_t dot = text.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= text.size()) {
        return false;
    }
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    const std::string_view major_text = text.substr(0, dot);
    const std::string_view minor_text = text.substr(dot + 1);
    const auto major_result =
        std::from_chars(major_text.data(), major_text.data() + major_text.size(), major);
    const auto minor_result =
        std::from_chars(minor_text.data(), minor_text.data() + minor_text.size(), minor);
    if (major_result.ec != std::errc{} || minor_result.ec != std::errc{} ||
        major_result.ptr != major_text.data() + major_text.size() ||
        minor_result.ptr != minor_text.data() + minor_text.size()) {
        return false;
    }
    if (major > 0xFFFF || minor > 0xFFFF) {
        return false;
    }
    version.major = static_cast<std::uint16_t>(major);
    version.minor = static_cast<std::uint16_t>(minor);
    return true;
}

bool is_compatible(const ProtocolVersion& version) {
    return version.major == kProtocolMajor;
}

bool CapabilitySet::has(std::string_view name) const {
    return std::find(names.begin(), names.end(), name) != names.end();
}

void CapabilitySet::add(std::string_view name) {
    if (!has(name)) {
        names.emplace_back(name);
    }
}

void CapabilitySet::canonicalize() {
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
}

std::vector<std::string> CapabilitySet::unknown_names() const {
    std::vector<std::string> result;
    for (const std::string& name : names) {
        if (!is_known_capability(name)) {
            result.push_back(name);
        }
    }
    return result;
}

bool operation_available(const CapabilitySet& peer, std::string_view required) {
    return is_known_capability(required) && peer.has(required);
}

JsonValue to_json(const ProtocolVersion& version) {
    return JsonValue::string(version.text());
}

JsonValue to_json(const CapabilitySet& capabilities) {
    CapabilitySet copy = capabilities;
    copy.canonicalize();
    JsonArray array;
    array.reserve(copy.names.size());
    for (const std::string& name : copy.names) {
        array.push_back(JsonValue::string(name));
    }
    return JsonValue::array(std::move(array));
}

JsonValue to_json(const ControlEnvelope& envelope, MessageType type) {
    JsonObject object;
    put_string(object, "protocol", envelope.version.text(), false);
    put_string(object, "kind", to_string(type), false);
    put_string(object, "request_id", envelope.request_id);
    put_string(object, "session_id", envelope.session_id);
    put_string(object, "task_id", envelope.task_id);
    put_string(object, "instance_id", envelope.instance_id);
    return JsonValue::object(std::move(object));
}

bool from_json(const JsonValue& value, ProtocolVersion& version) {
    if (!value.is_string()) {
        return false;
    }
    return parse_protocol_version(value.as_string(), version);
}

bool from_json(const JsonValue& value, CapabilitySet& capabilities) {
    capabilities.names.clear();
    if (!value.is_array()) {
        return false;
    }
    for (const JsonValue& entry : value.as_array()) {
        if (!entry.is_string()) {
            return false;
        }
        capabilities.add(entry.as_string());
    }
    capabilities.canonicalize();
    return true;
}

bool from_json(const JsonValue& value, ControlEnvelope& envelope) {
    if (!value.is_object()) {
        return false;
    }
    const JsonValue* version = value.find("protocol");
    if (version == nullptr || !from_json(*version, envelope.version)) {
        return false;
    }
    if (!is_compatible(envelope.version)) {
        return false;
    }
    envelope.request_id = get_string(value, "request_id");
    envelope.session_id = get_string(value, "session_id");
    envelope.task_id = get_string(value, "task_id");
    envelope.instance_id = get_string(value, "instance_id");
    return true;
}

JsonValue to_json(const HelloMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kHello).as_object();
    put_string(object, "device_id", message.device_id, false);
    put_string(object, "device_name", message.device_name);
    put_string(object, "app_version", message.app_version);
    put_string(object, "platform", message.platform);
    put_string(object, "nonce", message.nonce);
    set_int64(object, "run_intent_revision", static_cast<std::int64_t>(message.run_intent_revision));
    object.emplace_back("capabilities", to_json(message.capabilities));
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const HelloAckMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kHelloAck).as_object();
    put_string(object, "device_id", message.device_id, false);
    put_string(object, "device_name", message.device_name);
    put_string(object, "app_version", message.app_version);
    put_string(object, "platform", message.platform);
    put_string(object, "accepted_nonce", message.accepted_nonce);
    put_bool(object, "pairing_required", message.pairing_required);
    set_int64(object, "run_intent_revision", static_cast<std::int64_t>(message.run_intent_revision));
    object.emplace_back("capabilities", to_json(message.capabilities));
    object.emplace_back("required_capabilities", to_json(message.required_capabilities));
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const CapabilityReportMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kCapabilityReport).as_object();
    set_int64(object, "revision", static_cast<std::int64_t>(message.revision));
    object.emplace_back("capabilities", to_json(message.capabilities));
    object.emplace_back("required_capabilities", to_json(message.required_capabilities));
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const ErrorMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kError).as_object();
    put_u32(object, "category", static_cast<std::uint32_t>(message.category));
    put_string(object, "category_name", to_string(message.category), false);
    const ErrorInfo* info = find_error_info(message.category);
    put_bool(object, "retryable", message.retryable || (info != nullptr && info->retryable));
    put_string(object, "detail", message.detail);
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const TaskStatusMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kTaskStatus).as_object();
    // §14.7: a query request carries only its filter, never transfer state. The
    // query fields stay absent on a plain chunk acknowledgement, so the pre-§14
    // canonical form of task_status does not change.
    if (message.request == "query") {
        put_string(object, "request", message.request, false);
        put_string(object, "query_id", message.query_id, false);
        put_string(object, "direction", message.direction);
        if (!message.task_ids.empty()) {
            JsonArray ids;
            ids.reserve(message.task_ids.size());
            for (const std::string& id : message.task_ids) {
                ids.push_back(JsonValue::string(id));
            }
            object.emplace_back("task_ids", JsonValue::array(std::move(ids)));
        }
        return JsonValue::object(std::move(object));
    }
    put_string(object, "mapping_id", message.mapping_id);
    put_u32(object, "state", static_cast<std::uint32_t>(message.state));
    put_string(object, "state_name", to_string(message.state), false);
    put_u32(object, "progress_percent", message.progress_percent);
    set_int64(object, "transferred_bytes", static_cast<std::int64_t>(message.transferred_bytes));
    set_int64(object, "total_bytes", static_cast<std::int64_t>(message.total_bytes));
    set_int64(object, "generation", static_cast<std::int64_t>(message.generation));
    set_int64(object, "run_intent_revision",
              static_cast<std::int64_t>(message.run_intent_revision));
    put_string(object, "detail", message.detail);
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const TaskResultMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kTaskResult).as_object();
    put_string(object, "mapping_id", message.mapping_id);
    put_u32(object, "state", static_cast<std::uint32_t>(message.state));
    put_string(object, "state_name", to_string(message.state), false);
    put_u32(object, "verified_items", message.verified_items);
    put_u32(object, "failed_items", message.failed_items);
    put_u32(object, "skipped_items", message.skipped_items);
    put_u32(object, "pending_items", message.pending_items);
    set_int64(object, "generation", static_cast<std::int64_t>(message.generation));
    put_string(object, "detail", message.detail);
    // §14.4 content receipt and §14.7 task query fields stay absent when unused,
    // which keeps the pre-§14 canonical form byte identical.
    put_string(object, "outcome", message.outcome);
    put_string(object, "digest", message.digest);
    if (!message.outcome.empty()) {
        set_int64(object, "size_bytes", static_cast<std::int64_t>(message.size_bytes));
        set_int64(object, "transferred_bytes",
                  static_cast<std::int64_t>(message.transferred_bytes));
    }
    put_string(object, "query_id", message.query_id);
    if (!message.query_id.empty()) {
        JsonArray records;
        records.reserve(message.tasks.size());
        for (const TaskQueryRecord& record : message.tasks) {
            JsonObject item;
            put_string(item, "task_id", record.task_id, false);
            put_string(item, "direction", record.direction, false);
            put_string(item, "mapping_id", record.mapping_id);
            put_string(item, "root_id", record.root_id);
            put_string(item, "path", record.path);
            put_string(item, "digest", record.digest);
            put_string(item, "state", record.state, false);
            set_int64(item, "size_bytes", static_cast<std::int64_t>(record.size_bytes));
            set_int64(item, "transferred_bytes",
                      static_cast<std::int64_t>(record.transferred_bytes));
            set_int64(item, "generation", static_cast<std::int64_t>(record.generation));
            set_int64(item, "updated_utc", static_cast<std::int64_t>(record.updated_utc));
            records.push_back(JsonValue::object(std::move(item)));
        }
        object.emplace_back("tasks", JsonValue::array(std::move(records)));
    }
    return JsonValue::object(std::move(object));
}

JsonValue to_json(const ManifestBatchMessage& message) {
    JsonObject object = to_json(message.envelope, MessageType::kManifestResponse).as_object();
    put_string(object, "mapping_id", message.mapping_id, false);
    put_string(object, "root_id", message.root_id);
    set_int64(object, "sequence", static_cast<std::int64_t>(message.sequence));
    put_bool(object, "more", message.more);

    JsonArray entries;
    entries.reserve(message.entries.size());
    for (const ManifestEntry& entry : message.entries) {
        JsonObject item;
        put_string(item, "path", entry.path, false);
        put_bool(item, "present", entry.present);
        set_int64(item, "size_bytes", static_cast<std::int64_t>(entry.size_bytes));
        put_string(item, "digest", entry.digest);
        set_int64(item, "mtime_ns", static_cast<std::int64_t>(entry.mtime_ns));
        entries.push_back(JsonValue::object(std::move(item)));
    }
    object.emplace_back("entries", JsonValue::array(std::move(entries)));
    return JsonValue::object(std::move(object));
}

bool from_json(const JsonValue& value, HelloMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kHello)) {
        return false;
    }
    message.device_id = get_string(value, "device_id");
    if (message.device_id.empty()) {
        return false;
    }
    message.device_name = get_string(value, "device_name");
    message.app_version = get_string(value, "app_version");
    message.platform = get_string(value, "platform");
    message.nonce = get_string(value, "nonce");
    message.run_intent_revision = get_u64(value, "run_intent_revision");
    const JsonValue* capabilities = value.find("capabilities");
    if (capabilities == nullptr || !from_json(*capabilities, message.capabilities)) {
        return false;
    }
    return true;
}

bool from_json(const JsonValue& value, HelloAckMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kHelloAck)) {
        return false;
    }
    message.device_id = get_string(value, "device_id");
    if (message.device_id.empty()) {
        return false;
    }
    message.device_name = get_string(value, "device_name");
    message.app_version = get_string(value, "app_version");
    message.platform = get_string(value, "platform");
    message.accepted_nonce = get_string(value, "accepted_nonce");
    message.pairing_required = get_bool(value, "pairing_required");
    message.run_intent_revision = get_u64(value, "run_intent_revision");
    const JsonValue* capabilities = value.find("capabilities");
    if (capabilities == nullptr || !from_json(*capabilities, message.capabilities)) {
        return false;
    }
    const JsonValue* required = value.find("required_capabilities");
    if (required != nullptr && !from_json(*required, message.required_capabilities)) {
        return false;
    }
    return true;
}

bool from_json(const JsonValue& value, CapabilityReportMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kCapabilityReport)) {
        return false;
    }
    message.revision = get_u64(value, "revision");
    const JsonValue* capabilities = value.find("capabilities");
    if (capabilities == nullptr || !from_json(*capabilities, message.capabilities)) {
        return false;
    }
    const JsonValue* required = value.find("required_capabilities");
    if (required != nullptr && !from_json(*required, message.required_capabilities)) {
        return false;
    }
    return true;
}

bool from_json(const JsonValue& value, ErrorMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kError)) {
        return false;
    }
    const JsonValue* category = value.find("category");
    if (category == nullptr) {
        return false;
    }
    const std::int64_t raw = category->as_int(-1);
    if (raw < 1 || raw > 18) {
        return false;
    }
    message.category = static_cast<ErrorCategory>(raw);
    message.retryable = get_bool(value, "retryable");
    message.detail = get_string(value, "detail");
    return true;
}

bool from_json(const JsonValue& value, TaskStatusMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kTaskStatus)) {
        return false;
    }
    // §14.7: a query request is read-only and carries no transfer state, so the
    // state field is optional only for that shape.
    message.request = get_string(value, "request");
    if (!message.request.empty() && message.request != "query") {
        return false;
    }
    const bool query = message.request == "query";
    const JsonValue* state_value = value.find("state");
    const std::uint32_t state = get_u32(value, "state", 0);
    if ((state_value == nullptr) ? !query : (state < 1 || state > 12)) {
        return false;
    }
    message.state = state_value == nullptr ? TaskState::kPreTransfer : static_cast<TaskState>(state);
    message.mapping_id = get_string(value, "mapping_id");
    message.progress_percent = static_cast<std::uint8_t>(get_u32(value, "progress_percent", 0));
    if (message.progress_percent > 100) {
        return false;
    }
    message.transferred_bytes = get_u64(value, "transferred_bytes");
    message.total_bytes = get_u64(value, "total_bytes");
    message.generation = get_u64(value, "generation");
    message.run_intent_revision = get_u64(value, "run_intent_revision");
    message.detail = get_string(value, "detail");
    message.query_id = get_string(value, "query_id");
    message.direction = get_string(value, "direction");
    message.task_ids.clear();
    const JsonValue* task_ids = value.find("task_ids");
    if (task_ids != nullptr) {
        if (!task_ids->is_array() || task_ids->as_array().size() > kMaxQueryTaskIds) {
            return false;
        }
        for (const JsonValue& id : task_ids->as_array()) {
            if (!id.is_string() || id.as_string().empty() || id.as_string().size() > 128) {
                return false;
            }
            message.task_ids.emplace_back(id.as_string());
        }
    }
    if (!is_task_direction(message.direction)) {
        return false;
    }
    if (query) {
        if (message.query_id.empty() || message.query_id.size() > 128 ||
            (!message.mapping_id.empty() && message.mapping_id.size() > 128)) {
            return false;
        }
    } else if (!message.query_id.empty() || !message.task_ids.empty() ||
               !message.direction.empty()) {
        return false;
    }
    return true;
}

bool from_json(const JsonValue& value, TaskResultMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kTaskResult)) {
        return false;
    }
    const std::uint32_t state = get_u32(value, "state", 0);
    if (state < 1 || state > 12) {
        return false;
    }
    message.state = static_cast<TaskState>(state);
    message.mapping_id = get_string(value, "mapping_id");
    message.verified_items = get_u32(value, "verified_items");
    message.failed_items = get_u32(value, "failed_items");
    message.skipped_items = get_u32(value, "skipped_items");
    message.pending_items = get_u32(value, "pending_items");
    message.generation = get_u64(value, "generation");
    message.detail = get_string(value, "detail");

    // §14.4 content terminal receipt: a verified outcome must bind size and the
    // content digest, otherwise the receipt proves nothing.
    message.outcome = get_string(value, "outcome");
    message.digest = get_string(value, "digest");
    message.size_bytes = 0;
    message.transferred_bytes = 0;
    if (!message.outcome.empty()) {
        if (message.outcome != "verified" ||
            !get_decimal_u64(value, "size_bytes", message.size_bytes) ||
            !get_decimal_u64(value, "transferred_bytes", message.transferred_bytes) ||
            message.transferred_bytes != message.size_bytes ||
            message.size_bytes > kMaxQueryTaskBytes ||
            !get_digest(value, "digest", message.digest) || message.digest.empty()) {
            return false;
        }
    } else if (!message.digest.empty()) {
        return false;
    }

    // §14.7 task query response: query_id and the tasks array travel together.
    message.query_id = get_string(value, "query_id");
    message.tasks.clear();
    const JsonValue* tasks = value.find("tasks");
    if (!message.query_id.empty()) {
        if (message.query_id.size() > 128 || tasks == nullptr || !tasks->is_array() ||
            tasks->as_array().size() > kMaxQueryTaskIds) {
            return false;
        }
        for (const JsonValue& item : tasks->as_array()) {
            if (!item.is_object()) {
                return false;
            }
            TaskQueryRecord record;
            record.task_id = get_string(item, "task_id");
            record.direction = get_string(item, "direction");
            record.mapping_id = get_string(item, "mapping_id");
            record.root_id = get_string(item, "root_id");
            record.path = get_string(item, "path");
            record.digest = get_string(item, "digest");
            record.state = get_string(item, "state");
            if (record.task_id.empty() || record.task_id.size() > 128 ||
                (record.direction != "receive" && record.direction != "serve") ||
                record.mapping_id.size() > 128 || record.root_id.size() > 128 ||
                record.path.size() > kMaxPathBytes || record.state.empty() ||
                record.state.size() > 32 || !is_query_record_state(record.state) ||
                !get_digest(item, "digest", record.digest)) {
                return false;
            }
            if (!get_decimal_u64(item, "size_bytes", record.size_bytes) ||
                record.size_bytes > kMaxQueryTaskBytes ||
                !get_decimal_u64(item, "transferred_bytes", record.transferred_bytes) ||
                record.transferred_bytes > record.size_bytes ||
                !get_decimal_u64(item, "generation", record.generation) ||
                !get_decimal_u64(item, "updated_utc", record.updated_utc)) {
                return false;
            }
            message.tasks.push_back(std::move(record));
        }
    } else if (tasks != nullptr) {
        return false;
    }
    return true;
}

bool from_json(const JsonValue& value, ManifestBatchMessage& message) {
    if (!from_json(value, message.envelope)) {
        return false;
    }
    if (get_string(value, "kind") != to_string(MessageType::kManifestResponse)) {
        return false;
    }
    message.mapping_id = get_string(value, "mapping_id");
    message.root_id = get_string(value, "root_id");
    message.sequence = get_u64(value, "sequence");
    message.more = get_bool(value, "more");
    const JsonValue* entries = value.find("entries");
    if (entries == nullptr || !entries->is_array()) {
        return false;
    }
    if (entries->as_array().size() > kMaxManifestEntriesPerMessage) {
        return false;
    }
    message.entries.clear();
    for (const JsonValue& item : entries->as_array()) {
        if (!item.is_object()) {
            return false;
        }
        ManifestEntry entry;
        entry.path = get_string(item, "path");
        if (entry.path.empty() || entry.path.size() > kMaxPathBytes) {
            return false;
        }
        entry.present = get_bool(item, "present", true);
        entry.size_bytes = get_u64(item, "size_bytes");
        if (!get_digest(item, "digest", entry.digest)) {
            return false;
        }
        entry.mtime_ns = get_u64(item, "mtime_ns");
        message.entries.push_back(std::move(entry));
    }
    return true;
}

std::string canonical_payload(const JsonValue& body) {
    return write_canonical(body);
}

JsonValue to_json(const FileReadMessage& message, MessageType type) {
    auto object = to_json(message.envelope, type).as_object();
    put_string(object, "mapping_id", message.mapping_id, false);
    put_string(object, "root_id", message.root_id, false);
    put_string(object, "path", message.path, false);
    put_string(object, "digest", message.digest, false);
    set_int64(object, "size_bytes", static_cast<std::int64_t>(message.size_bytes));
    put_u32(object, "stream_id", message.stream_id);
    return JsonValue::object(std::move(object));
}
bool from_json(const JsonValue& value, FileReadMessage& message, MessageType type) {
    if ((type != MessageType::kFileRequest && type != MessageType::kFileEnd) ||
        !from_json(value, message.envelope) || get_string(value, "kind") != to_string(type)) return false;
    message.mapping_id = get_string(value, "mapping_id"); message.root_id = get_string(value, "root_id");
    message.path = get_string(value, "path"); message.digest = get_string(value, "digest");
    const auto size = json_int64(value.find("size_bytes"), -1);
    const auto* stream = value.find("stream_id");
    if (message.envelope.task_id.empty() || message.envelope.task_id.size() > 128 ||
        message.mapping_id.empty() || message.mapping_id.size() > 128 || message.root_id.empty() || message.root_id.size() > 128 ||
        size < 0 || size > 8LL * 1024 * 1024 * 1024 || !stream || !stream->is_int() ||
        stream->as_int() < 1 || stream->as_int() > 4096 || !message.digest.starts_with("sha256:") ||
        !core::ContentDigest::from_hex(message.digest.substr(7)).valid()) return false;
    const auto path = core::normalize_relative_path(message.path, core::PathRules::windows());
    if (!path.ok() || path.path.value != message.path || message.path.find('\\') != std::string::npos ||
        core::is_excluded(message.path, core::default_exclusion_rules())) return false;
    message.size_bytes = static_cast<std::uint64_t>(size);
    message.stream_id = static_cast<std::uint32_t>(stream->as_int()); return true;
}

std::string encode_control(MessageType type, const JsonValue& body) {
    if (!body.is_object()) {
        return {};
    }
    (void)type;
    const std::string text = write_canonical(body);
    if (text.size() > kMaxControlPayload) {
        return {};
    }
    return text;
}

std::optional<JsonValue> decode_control(MessageType type, std::string_view payload,
                                        JsonError* error) {
    if (payload.size() > kMaxControlPayload) {
        if (error != nullptr) {
            error->message = "control payload exceeds the fixed limit";
            error->offset = 0;
        }
        return std::nullopt;
    }
    const std::optional<JsonValue> value = parse_json(payload, error);
    if (!value.has_value()) {
        return std::nullopt;
    }
    if (!value->is_object()) {
        if (error != nullptr) {
            error->message = "control payload must be a JSON object";
        }
        return std::nullopt;
    }
    const std::string kind = get_string(*value, "kind");
    if (!kind.empty() && kind != to_string(type)) {
        if (error != nullptr) {
            error->message = "message kind does not match the frame type";
        }
        return std::nullopt;
    }
    return value;
}

}  // namespace stsync::protocol
