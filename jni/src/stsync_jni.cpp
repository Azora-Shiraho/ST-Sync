// JNI boundary between the Kotlin/Java application layer and the shared
// stsync::core / stsync::protocol libraries.
//
// Rules enforced here:
//   * No C++ exception crosses the boundary. Every failure is reported as a
//     thread-local error record (status code, protocol error category, frame
//     error, detail) and as a null reference or 0 / -1 return value.
//   * Strings are UTF-8. Java strings are read through UTF-16 and written back
//     through UTF-16 as well, so supplementary characters survive. A native
//     string that is not well-formed UTF-8 is reported as kInvalidUtf8 instead
//     of being handed to NewStringUTF (whose modified UTF-8 would corrupt it).
//   * Protocol constants, limits, names, state codes and reason codes come from
//     the protocol and core libraries. This file redefines none of them; it only
//     maps wire values to the numeric or textual form the caller asked for.
//
// The exported symbol names follow the Java class stsync.bridge.StsyncBridge.
// The JVM verification program under tests/jni/java and the Android Kotlin
// object under apps/android declare exactly the same static native methods.

#include <jni.h>
#include "stsync/protocol/bootstrap.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stsync/core/consensus.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"
#include "stsync/material/group_bundle.hpp"
#include "stsync/material/paired_account_path.hpp"
#include "stsync/material/paired_preferences.hpp"
#include "stsync/material/settings_merge.hpp"
#include "stsync/jni/status.hpp"
#include "stsync/protocol/frame.hpp"
#include "stsync/protocol/confirmation.hpp"
#include "stsync/protocol/json.hpp"
#include "stsync/protocol/limits.hpp"
#include "stsync/protocol/messages.hpp"

namespace core = stsync::core;
namespace proto = stsync::protocol;
namespace jni = stsync::jni;

namespace {

// ---------------------------------------------------------------------------
// Thread-local error record
// ---------------------------------------------------------------------------

struct ErrorState {
    jni::BridgeStatus status{jni::BridgeStatus::kOk};
    proto::ErrorCategory category{proto::ErrorCategory::kInternalError};
    proto::FrameError frame{proto::FrameError::kOk};
    std::string detail;
};

thread_local ErrorState t_error;

void clear_error() {
    t_error = ErrorState{};
}

void set_error(jni::BridgeStatus status, proto::ErrorCategory category, std::string detail) {
    t_error.status = status;
    t_error.category = category;
    t_error.detail = std::move(detail);
}

void set_failure(jni::BridgeStatus status, std::string detail) {
    proto::ErrorCategory category = proto::ErrorCategory::kInternalError;
    switch (status) {
        case jni::BridgeStatus::kInvalidUtf8:
        case jni::BridgeStatus::kFrameRejected:
        case jni::BridgeStatus::kJsonRejected:
        case jni::BridgeStatus::kMessageRejected:
            category = proto::ErrorCategory::kInvalidFrame;
            break;
        default:
            break;
    }
    set_error(status, category, std::move(detail));
}

void set_frame_failure(proto::FrameError frame, std::string detail) {
    t_error.status = jni::BridgeStatus::kFrameRejected;
    t_error.category = proto::ErrorCategory::kInvalidFrame;
    t_error.frame = frame;
    t_error.detail = std::move(detail);
}

void set_json_failure(const proto::JsonError& error) {
    t_error.status = jni::BridgeStatus::kJsonRejected;
    t_error.category = proto::ErrorCategory::kInvalidFrame;
    t_error.detail = error.message + " (offset " + std::to_string(error.offset) + ")";
}

// Runs `function` with a cleared error record and converts any native failure
// into the fallback value plus an error record.
template <typename Result, typename Function>
Result guarded(Function&& function, Result failure) {
    clear_error();
    try {
        return function();
    } catch (const std::bad_alloc&) {
        set_failure(jni::BridgeStatus::kOutOfMemory, "native allocation failed");
    } catch (const std::exception& error) {
        set_failure(jni::BridgeStatus::kInternalError, std::string("native exception: ") + error.what());
    } catch (...) {
        set_failure(jni::BridgeStatus::kInternalError, "native exception: unknown");
    }
    return failure;
}

// ---------------------------------------------------------------------------
// UTF-8 / UTF-16 conversion
// ---------------------------------------------------------------------------

void append_utf8(std::string& out, char32_t point) {
    if (point <= 0x7F) {
        out.push_back(static_cast<char>(point));
    } else if (point <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (point >> 6)));
        out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    } else if (point <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (point >> 12)));
        out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (point >> 18)));
        out.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    }
}

bool utf16_to_utf8(const char16_t* data, std::size_t length, std::string& out) {
    out.clear();
    out.reserve(length);
    for (std::size_t index = 0; index < length; ++index) {
        char32_t point = data[index];
        if (point >= 0xD800 && point <= 0xDBFF) {
            if (index + 1 >= length) {
                set_failure(jni::BridgeStatus::kInvalidUtf8, "Java string ends with an unpaired high surrogate");
                return false;
            }
            const char32_t low = data[index + 1];
            if (low < 0xDC00 || low > 0xDFFF) {
                set_failure(jni::BridgeStatus::kInvalidUtf8, "Java string has an unpaired high surrogate");
                return false;
            }
            point = 0x10000 + ((point - 0xD800) << 10) + (low - 0xDC00);
            ++index;
        } else if (point >= 0xDC00 && point <= 0xDFFF) {
            set_failure(jni::BridgeStatus::kInvalidUtf8, "Java string has an unpaired low surrogate");
            return false;
        }
        append_utf8(out, point);
    }
    return true;
}

bool read_jstring(JNIEnv* env, jstring value, std::string& out) {
    out.clear();
    if (value == nullptr) {
        set_failure(jni::BridgeStatus::kNullArgument, "null Java string argument");
        return false;
    }
    const jsize length = env->GetStringLength(value);
    if (length == 0) {
        return true;
    }
    const jchar* chars = env->GetStringChars(value, nullptr);
    if (chars == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kOutOfMemory, "GetStringChars failed");
        return false;
    }
    const auto* data = reinterpret_cast<const char16_t*>(chars);
    const bool ok = utf16_to_utf8(data, static_cast<std::size_t>(length), out);
    env->ReleaseStringChars(value, chars);
    return ok;
}

// Validates UTF-8 first, then delivers the string through UTF-16 so no
// modified-UTF-8 conversion can silently change the payload.
jstring make_jstring(JNIEnv* env, std::string_view text) {
    if (!core::utf8::is_well_formed(text)) {
        set_failure(jni::BridgeStatus::kInvalidUtf8, "native value is not well-formed UTF-8");
        return nullptr;
    }
    std::u16string utf16;
    utf16.reserve(text.size());
    for (const char32_t point : core::utf8::to_code_points(text)) {
        if (point <= 0xFFFF) {
            utf16.push_back(static_cast<char16_t>(point));
        } else {
            const char32_t reduced = point - 0x10000;
            utf16.push_back(static_cast<char16_t>(0xD800 + (reduced >> 10)));
            utf16.push_back(static_cast<char16_t>(0xDC00 + (reduced & 0x3FF)));
        }
    }
    const jstring result =
        env->NewString(reinterpret_cast<const jchar*>(utf16.data()), static_cast<jsize>(utf16.size()));
    if (result == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kOutOfMemory, "NewString failed");
    }
    return result;
}

// ---------------------------------------------------------------------------
// Array helpers
// ---------------------------------------------------------------------------

bool read_bytes(JNIEnv* env, jbyteArray array, std::vector<std::uint8_t>& out) {
    out.clear();
    if (array == nullptr) {
        set_failure(jni::BridgeStatus::kNullArgument, "null byte array argument");
        return false;
    }
    const jsize length = env->GetArrayLength(array);
    if (length <= 0) {
        return true;
    }
    out.resize(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(array, 0, length, reinterpret_cast<jbyte*>(out.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        set_failure(jni::BridgeStatus::kJniFailure, "GetByteArrayRegion failed");
        return false;
    }
    return true;
}

jbyteArray make_bytes(JNIEnv* env, const std::uint8_t* data, std::size_t size) {
    const jsize length = static_cast<jsize>(size);
    jbyteArray array = env->NewByteArray(length);
    if (array == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kOutOfMemory, "NewByteArray failed");
        return nullptr;
    }
    if (length > 0) {
        env->SetByteArrayRegion(array, 0, length, reinterpret_cast<const jbyte*>(data));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            set_failure(jni::BridgeStatus::kJniFailure, "SetByteArrayRegion failed");
            return nullptr;
        }
    }
    return array;
}

// Never forms a string_view from a null data pointer, even for an empty array.
std::string_view bytes_view(const std::vector<std::uint8_t>& bytes) {
    if (bytes.empty()) {
        return std::string_view{};
    }
    return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

bool read_longs(JNIEnv* env, jlongArray array, std::vector<jlong>& out) {
    out.clear();
    if (array == nullptr) {
        set_failure(jni::BridgeStatus::kNullArgument, "null long array argument");
        return false;
    }
    const jsize length = env->GetArrayLength(array);
    if (length <= 0) {
        return true;
    }
    out.resize(static_cast<std::size_t>(length));
    env->GetLongArrayRegion(array, 0, length, out.data());
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        set_failure(jni::BridgeStatus::kJniFailure, "GetLongArrayRegion failed");
        return false;
    }
    return true;
}

jlongArray make_longs(JNIEnv* env, const jlong* values, std::size_t count) {
    const jsize length = static_cast<jsize>(count);
    jlongArray array = env->NewLongArray(length);
    if (array == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kOutOfMemory, "NewLongArray failed");
        return nullptr;
    }
    if (length > 0) {
        env->SetLongArrayRegion(array, 0, length, values);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            set_failure(jni::BridgeStatus::kJniFailure, "SetLongArrayRegion failed");
            return nullptr;
        }
    }
    return array;
}

jobjectArray make_strings(JNIEnv* env, const std::vector<std::string>& values) {
    jclass string_class = env->FindClass("java/lang/String");
    if (string_class == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kJniFailure, "FindClass(java/lang/String) failed");
        return nullptr;
    }
    jobjectArray array = env->NewObjectArray(static_cast<jsize>(values.size()), string_class, nullptr);
    if (array == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        set_failure(jni::BridgeStatus::kOutOfMemory, "NewObjectArray failed");
        return nullptr;
    }
    env->DeleteLocalRef(string_class);
    for (std::size_t index = 0; index < values.size(); ++index) {
        jstring item = make_jstring(env, values[index]);
        if (item == nullptr) {
            env->DeleteLocalRef(array);
            return nullptr;
        }
        env->SetObjectArrayElement(array, static_cast<jsize>(index), item);
        env->DeleteLocalRef(item);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            set_failure(jni::BridgeStatus::kJniFailure, "SetObjectArrayElement failed");
            env->DeleteLocalRef(array);
            return nullptr;
        }
    }
    return array;
}

// ---------------------------------------------------------------------------
// Protocol lookups
// ---------------------------------------------------------------------------

bool message_type_from_kind(std::string_view kind, proto::MessageType& out) {
    for (std::uint16_t raw = 1; raw <= 20; ++raw) {
        const auto type = static_cast<proto::MessageType>(raw);
        if (kind == proto::to_string(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

bool verification_outcome_from_name(std::string_view name, core::VerificationOutcome& out) {
    for (std::uint8_t raw = 0; raw <= 6; ++raw) {
        const auto outcome = static_cast<core::VerificationOutcome>(raw);
        if (name == core::to_string(outcome)) {
            out = outcome;
            return true;
        }
    }
    return false;
}

std::string field_string(const proto::JsonValue& value, const char* key) {
    const proto::JsonValue* found = value.find(key);
    return found != nullptr && found->is_string() ? std::string(found->as_string()) : std::string{};
}

// Accepts both "sha256:<hex>" and a bare <hex> digest.
bool normalise_digest(std::string text, core::ContentDigest& out) {
    constexpr std::string_view prefix = "sha256:";
    if (text.rfind(prefix, 0) == 0) {
        text = text.substr(prefix.size());
    }
    if (text.empty()) {
        out = core::ContentDigest{};
        return true;
    }
    out = core::ContentDigest::from_hex(std::move(text));
    if (!out.valid()) {
        set_failure(jni::BridgeStatus::kInvalidArgument,
                    "digest must be 64 lowercase hexadecimal characters");
        return false;
    }
    return true;
}

// Mirrors the decoder contract: a message whose typed model exists must accept
// the payload and re-encode to the same canonical bytes.
bool recode_control(proto::MessageType type, const proto::JsonValue& value, std::string& out) {
    if (const auto* scope = value.find("bootstrap_scope")) {
        const bool query = type == proto::MessageType::kManifestRequest;
        if ((!query && type != proto::MessageType::kManifestResponse) || !scope->is_object() ||
            scope->size() != (query ? 3u : 6u)) return false;
        const auto* version = scope->find("version");
        const auto* op = scope->find("op");
        const auto* nonce = scope->find("nonce");
        if (!version || !version->is_int() || version->as_int() != 1 ||
            !op || !op->is_string() || op->as_string() != (query ? "query" : "scope") ||
            !nonce || !nonce->is_string() || nonce->as_string().empty() || nonce->as_string().size() > 128 ||
            !std::all_of(nonce->as_string().begin(), nonce->as_string().end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-';
            })) return false;
        if (!query) {
            for (const auto key : {"mapping_id", "root_id", "label"}) {
                const auto* field = scope->find(key);
                if (!field || !field->is_string() || field->as_string().empty()) return false;
                const auto text = field->as_string();
                if (std::string_view(key) != "label" && text.size() > 128) return false;
                std::size_t units = 0;
                for (const auto point : core::utf8::to_code_points(text)) {
                    if (point < 32 || (std::string_view(key) != "label" && point == 127)) return false;
                    units += point > 0xffff ? 2u : 1u;
                }
                if (std::string_view(key) == "label" && units > 256) return false;
            }
        }
        for (const auto& [key, field] : value.as_object()) {
            if (key == "bootstrap_scope") continue;
            if (key != "protocol" && key != "kind" && key != "request_id" &&
                key != "session_id" && key != "task_id" && key != "instance_id") return false;
            if (!field.is_string()) return false;
        }
        proto::ControlEnvelope envelope;
        if (!proto::from_json(value, envelope)) return false;
        auto result = proto::to_json(envelope, type).as_object();
        result.emplace_back("bootstrap_scope", *scope);
        out = proto::canonical_payload(proto::JsonValue::object(std::move(result)));
        return true;
    }
    // Extension routing must precede legacy typed models: those models would
    // discard bootstrap identities or reject the independent workflow fields.
    // Presence of an invalid extension never permits fallback to a legacy job.
    if (value.find("bootstrap") != nullptr) {
        proto::BootstrapMessage binding;
        if (type == proto::MessageType::kError) {
            proto::ErrorMessage error;
            if (!proto::bootstrap_error_from_json(value, error, binding)) return false;
            out = proto::canonical_payload(proto::bootstrap_error_to_json(error, binding));
        } else {
            if (!proto::bootstrap_from_json(value, type, binding)) return false;
            out = proto::canonical_payload(proto::bootstrap_to_json(binding));
        }
        return true;
    }
    switch (type) {
        case proto::MessageType::kFileRequest:
        case proto::MessageType::kFileEnd: {
            proto::FileReadMessage message;
            if (!proto::from_json(value, message, type)) return false;
            out = proto::canonical_payload(proto::to_json(message, type)); return true;
        }
        case proto::MessageType::kHello: {
            proto::HelloMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kHelloAck: {
            proto::HelloAckMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kCapabilityReport: {
            proto::CapabilityReportMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kError: {
            proto::ErrorMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kTaskStatus: {
            proto::TaskStatusMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kTaskResult: {
            proto::TaskResultMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        case proto::MessageType::kManifestResponse: {
            proto::ManifestBatchMessage message;
            if (!proto::from_json(value, message)) {
                return false;
            }
            out = proto::canonical_payload(proto::to_json(message));
            return true;
        }
        default:
            break;
    }
    out = proto::canonical_payload(value);
    return true;
}

// ---------------------------------------------------------------------------
// Judgement and consensus argument mapping
// ---------------------------------------------------------------------------

bool snapshot_from_args(jint state, jlong size_bytes, std::string_view digest_hex,
                        core::EntrySnapshot& out) {
    switch (state) {
        case 0:
            out = core::EntrySnapshot::unknown();
            return true;
        case 1: {
            if (size_bytes < 0) {
                set_failure(jni::BridgeStatus::kInvalidArgument, "content size must not be negative");
                return false;
            }
            core::ContentId content;
            content.size_bytes = static_cast<std::uint64_t>(size_bytes);
            if (!normalise_digest(std::string(digest_hex), content.digest)) {
                return false;
            }
            out = core::EntrySnapshot::present(std::move(content));
            return true;
        }
        case 2:
            out = core::EntrySnapshot::absent();
            return true;
        default:
            set_failure(jni::BridgeStatus::kInvalidArgument,
                        "entry state must be 0 (unknown), 1 (present) or 2 (absent)");
            return false;
    }
}

bool snapshot_from_json(const proto::JsonValue& value, core::EntrySnapshot& out) {
    if (!value.is_object()) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "snapshot must be a JSON object");
        return false;
    }
    const std::string state = field_string(value, "state");
    if (state == "present") {
        core::ContentId content;
        const proto::JsonValue* size = value.find("size_bytes");
        if (size == nullptr) {
            size = value.find("size");
        }
        const std::int64_t declared = proto::json_int64(size, 0);
        if (declared < 0) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "content size must not be negative");
            return false;
        }
        content.size_bytes = static_cast<std::uint64_t>(declared);
        if (!normalise_digest(field_string(value, "digest"), content.digest)) {
            return false;
        }
        out = core::EntrySnapshot::present(std::move(content));
        return true;
    }
    if (state == "absent" || state == "deleted") {
        out = core::EntrySnapshot::absent();
        return true;
    }
    if (state.empty() || state == "unknown") {
        out = core::EntrySnapshot::unknown();
        return true;
    }
    set_failure(jni::BridgeStatus::kInvalidArgument,
                "snapshot state must be unknown, present, absent or deleted");
    return false;
}

bool baseline_from_json(const proto::JsonValue& value, core::Baseline& out) {
    if (!value.is_object()) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "baseline must be a JSON object");
        return false;
    }
    out.mapping_id = field_string(value, "mapping_id");
    out.device_pair = field_string(value, "device_pair");
    const std::int64_t revision = proto::json_int64(value.find("revision"), 0);
    if (revision < 0) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "baseline revision must not be negative");
        return false;
    }
    out.revision = static_cast<std::uint64_t>(revision);

    const proto::JsonValue* entries = value.find("entries");
    if (entries == nullptr) {
        return true;
    }
    if (!entries->is_object()) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "baseline entries must be a JSON object");
        return false;
    }
    for (const proto::JsonMember& member : entries->as_object()) {
        const proto::JsonValue& item = member.second;
        if (!item.is_object()) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "baseline entry must be a JSON object");
            return false;
        }
        core::BaselineEntry entry;
        const std::string state = field_string(item, "state");
        if (state == "present") {
            entry.state = core::EntryState::kPresent;
        } else if (state == "deleted" || state == "absent") {
            entry.state = core::EntryState::kDeleted;
        } else {
            set_failure(jni::BridgeStatus::kInvalidArgument,
                        "baseline entry state must be present, absent or deleted");
            return false;
        }
        const proto::JsonValue* size = item.find("size_bytes");
        if (size == nullptr) {
            size = item.find("size");
        }
        const std::int64_t declared = proto::json_int64(size, 0);
        if (declared < 0) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "baseline entry size must not be negative");
            return false;
        }
        entry.content.size_bytes = static_cast<std::uint64_t>(declared);
        if (!normalise_digest(field_string(item, "digest"), entry.content.digest)) {
            return false;
        }
        entry.last_task_id = field_string(item, "last_task_id");
        const std::int64_t entry_revision = proto::json_int64(item.find("revision"), 0);
        entry.revision = entry_revision < 0 ? 0 : static_cast<std::uint64_t>(entry_revision);
        out.entries.emplace(member.first, std::move(entry));
    }
    return true;
}

bool task_result_from_json(const proto::JsonValue& value, core::TaskResultSet& out) {
    if (!value.is_object()) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "task result must be a JSON object");
        return false;
    }
    out.task_id = field_string(value, "task_id");
    out.mapping_id = field_string(value, "mapping_id");
    out.device_pair = field_string(value, "device_pair");
    const std::int64_t generation = proto::json_int64(value.find("generation"), 0);
    out.generation = generation < 0 ? 0 : static_cast<std::uint64_t>(generation);

    const proto::JsonValue* items = value.find("items");
    if (items == nullptr) {
        return true;
    }
    if (!items->is_array()) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "task result items must be a JSON array");
        return false;
    }
    for (const proto::JsonValue& element : items->as_array()) {
        if (!element.is_object()) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "task result item must be a JSON object");
            return false;
        }
        core::ItemResult result;
        result.path = field_string(element, "path");
        if (result.path.empty()) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "task result item path must not be empty");
            return false;
        }
        if (!verification_outcome_from_name(field_string(element, "outcome"), result.outcome)) {
            set_failure(jni::BridgeStatus::kInvalidArgument,
                        "unknown verification outcome: " + field_string(element, "outcome"));
            return false;
        }
        if (!snapshot_from_json(element, result.result_state)) {
            return false;
        }
        result.detail = field_string(element, "detail");
        out.items.push_back(std::move(result));
    }
    return true;
}

proto::JsonValue consensus_to_json(const core::Baseline& baseline,
                                   const std::vector<core::ConsensusChange>& changes) {
    proto::JsonArray change_array;
    change_array.reserve(changes.size());
    for (const core::ConsensusChange& change : changes) {
        proto::JsonObject item;
        item.emplace_back("path", proto::JsonValue::string(change.path));
        item.emplace_back("outcome", proto::JsonValue::string(core::to_string(change.outcome)));
        item.emplace_back("reason", proto::JsonValue::string(change.reason));
        change_array.push_back(proto::JsonValue::object(std::move(item)));
    }

    proto::JsonObject entries;
    for (const auto& pair : baseline.entries) {
        const core::BaselineEntry& entry = pair.second;
        proto::JsonObject item;
        item.emplace_back("state", proto::JsonValue::string(
                                       entry.state == core::EntryState::kPresent ? "present" : "deleted"));
        proto::set_int64(item, "size_bytes", static_cast<std::int64_t>(entry.content.size_bytes));
        item.emplace_back("digest", proto::JsonValue::string(entry.content.digest.qualified()));
        item.emplace_back("last_task_id", proto::JsonValue::string(entry.last_task_id));
        proto::set_int64(item, "revision", static_cast<std::int64_t>(entry.revision));
        entries.emplace_back(pair.first, proto::JsonValue::object(std::move(item)));
    }

    proto::JsonObject root;
    root.emplace_back("changes", proto::JsonValue::array(std::move(change_array)));
    root.emplace_back("entries", proto::JsonValue::object(std::move(entries)));
    root.emplace_back("mapping_id", proto::JsonValue::string(baseline.mapping_id));
    root.emplace_back("device_pair", proto::JsonValue::string(baseline.device_pair));
    proto::set_int64(root, "revision", static_cast<std::int64_t>(baseline.revision));
    return proto::JsonValue::object(std::move(root));
}

bool parse_json_text(const std::string& text, proto::JsonValue& out) {
    proto::JsonError error;
    const std::optional<proto::JsonValue> parsed = proto::parse_json(text, &error);
    if (!parsed.has_value()) {
        set_json_failure(error);
        return false;
    }
    out = *parsed;
    return true;
}

// Layout of the header array exchanged with Java/Kotlin, in this exact order.
constexpr std::size_t kHeaderFieldCount = 8;

proto::FrameHeader header_from_fields(const std::vector<jlong>& fields) {
    proto::FrameHeader header;
    header.header_version = static_cast<std::uint16_t>(fields[0]);
    header.type = static_cast<proto::MessageType>(static_cast<std::uint16_t>(fields[1]));
    header.flags = static_cast<std::uint16_t>(fields[2]);
    header.header_length = static_cast<std::uint16_t>(fields[3]);
    header.stream_id = static_cast<std::uint32_t>(fields[4]);
    header.sequence = static_cast<std::uint32_t>(fields[5]);
    header.payload_length = static_cast<std::uint64_t>(fields[6]);
    header.payload_crc32 = static_cast<std::uint32_t>(fields[7]);
    return header;
}

}  // namespace

// ---------------------------------------------------------------------------
// Build info and protocol constants
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_nativeBuildInfo(JNIEnv* env,
                                                                                    jclass) {
    return guarded<jstring>(
        [&]() -> jstring {
            const std::string text = std::string("stsync-jni 0.1.0 protocol ") +
                                     proto::ProtocolVersion{}.text() + " header " +
                                     std::to_string(proto::kHeaderSize);
            return make_jstring(env, text);
        },
        nullptr);
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_protocolMajor(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kProtocolMajor); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_protocolMinor(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kProtocolMinor); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_protocolVersion(JNIEnv* env,
                                                                                    jclass) {
    return guarded<jstring>([&]() -> jstring { return make_jstring(env, proto::ProtocolVersion{}.text()); },
                            nullptr);
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_headerVersion(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kHeaderVersion); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_headerSize(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kHeaderSize); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_knownFlagMask(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kKnownFlagMask); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxControlPayload(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxControlPayload); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxFileChunkPayload(JNIEnv*,
                                                                                      jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxFileChunkPayload); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL
Java_stsync_bridge_StsyncBridge_maxManifestEntriesPerMessage(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxManifestEntriesPerMessage); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxPathBytes(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxPathBytes); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxJsonDepth(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxJsonDepth); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxJsonStringBytes(JNIEnv*,
                                                                                     jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxJsonStringBytes); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_maxConcurrentStreams(JNIEnv*,
                                                                                       jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kMaxConcurrentStreams); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jlong JNICALL Java_stsync_bridge_StsyncBridge_maxInflightBytes(JNIEnv*, jclass) {
    return guarded<jlong>([] { return static_cast<jlong>(proto::kMaxInflightBytes); },
                          static_cast<jlong>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_ackTimeoutMs(JNIEnv*, jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kAckTimeoutMs); }, static_cast<jint>(0));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_inactivityTimeoutMs(JNIEnv*,
                                                                                      jclass) {
    return guarded<jint>([] { return static_cast<jint>(proto::kInactivityTimeoutMs); },
                         static_cast<jint>(0));
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_stsync_bridge_StsyncBridge_knownCapabilities(
    JNIEnv* env, jclass) {
    return guarded<jobjectArray>(
        [&]() -> jobjectArray {
            std::vector<std::string> names;
            const std::size_t count = proto::known_capability_count();
            names.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                names.emplace_back(proto::known_capability(index));
            }
            // Canonical form on both ends: sorted and unique.
            std::sort(names.begin(), names.end());
            names.erase(std::unique(names.begin(), names.end()), names.end());
            return make_strings(env, names);
        },
        nullptr);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_stsync_bridge_StsyncBridge_messageTypeNames(
    JNIEnv* env, jclass) {
    return guarded<jobjectArray>(
        [&]() -> jobjectArray {
            std::vector<std::string> names;
            names.reserve(21);
            for (std::uint16_t raw = 0; raw <= 20; ++raw) {
                names.emplace_back(proto::to_string(static_cast<proto::MessageType>(raw)));
            }
            return make_strings(env, names);
        },
        nullptr);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_stsync_bridge_StsyncBridge_taskStateNames(
    JNIEnv* env, jclass) {
    return guarded<jobjectArray>(
        [&]() -> jobjectArray {
            std::vector<std::string> names;
            names.reserve(13);
            names.emplace_back("invalid");
            for (std::uint8_t raw = 1; raw <= 12; ++raw) {
                names.emplace_back(proto::to_string(static_cast<proto::TaskState>(raw)));
            }
            return make_strings(env, names);
        },
        nullptr);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_stsync_bridge_StsyncBridge_instanceStateNames(
    JNIEnv* env, jclass) {
    return guarded<jobjectArray>(
        [&]() -> jobjectArray {
            std::vector<std::string> names;
            names.reserve(10);
            names.emplace_back("invalid");
            for (std::uint8_t raw = 1; raw <= 9; ++raw) {
                names.emplace_back(proto::to_string(static_cast<proto::InstanceState>(raw)));
            }
            return make_strings(env, names);
        },
        nullptr);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_stsync_bridge_StsyncBridge_errorCategoryNames(
    JNIEnv* env, jclass) {
    return guarded<jobjectArray>(
        [&]() -> jobjectArray {
            std::vector<std::string> names;
            names.reserve(19);
            names.emplace_back("invalid");
            for (std::uint16_t raw = 1; raw <= 18; ++raw) {
                names.emplace_back(proto::to_string(static_cast<proto::ErrorCategory>(raw)));
            }
            return make_strings(env, names);
        },
        nullptr);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_messageTypeName(JNIEnv* env,
                                                                                    jclass,
                                                                                    jint type) {
    return guarded<jstring>(
        [&]() -> jstring {
            if (type < 0 || type > 20) {
                set_failure(jni::BridgeStatus::kInvalidArgument, "message type is outside 0..20");
                return nullptr;
            }
            return make_jstring(env, proto::to_string(static_cast<proto::MessageType>(type)));
        },
        nullptr);
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_messageTypeFromKind(JNIEnv* env,
                                                                                      jclass,
                                                                                      jstring kind) {
    return guarded<jint>(
        [&]() -> jint {
            std::string text;
            if (!read_jstring(env, kind, text)) {
                return static_cast<jint>(-1);
            }
            proto::MessageType type = proto::MessageType::kInvalid;
            if (!message_type_from_kind(text, type)) {
                set_failure(jni::BridgeStatus::kInvalidArgument, "unknown message kind: " + text);
                return static_cast<jint>(-1);
            }
            return static_cast<jint>(static_cast<std::uint16_t>(type));
        },
        static_cast<jint>(-1));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_entryState(JNIEnv* env, jclass,
                                                                            jstring state) {
    return guarded<jint>(
        [&]() -> jint {
            std::string text;
            if (!read_jstring(env, state, text)) {
                return static_cast<jint>(-1);
            }
            if (text == "unknown") {
                return static_cast<jint>(0);
            }
            if (text == "present") {
                return static_cast<jint>(1);
            }
            if (text == "absent" || text == "deleted") {
                return static_cast<jint>(2);
            }
            set_failure(jni::BridgeStatus::kInvalidArgument, "unknown entry state: " + text);
            return static_cast<jint>(-1);
        },
        static_cast<jint>(-1));
}

extern "C" JNIEXPORT jlong JNICALL Java_stsync_bridge_StsyncBridge_maxPayloadFor(JNIEnv*, jclass,
                                                                                jint type) {
    return guarded<jlong>(
        [&]() -> jlong {
            return static_cast<jlong>(proto::max_payload_for(static_cast<proto::MessageType>(type)));
        },
        static_cast<jlong>(0));
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jbyteArray JNICALL Java_stsync_bridge_StsyncBridge_encodeHeader(
    JNIEnv* env, jclass, jint header_version, jint type, jint flags, jint header_length,
    jint stream_id, jint sequence, jlong payload_length, jint payload_crc32) {
    return guarded<jbyteArray>(
        [&]() -> jbyteArray {
            proto::FrameHeader header;
            header.header_version = static_cast<std::uint16_t>(header_version);
            header.type = static_cast<proto::MessageType>(static_cast<std::uint16_t>(type));
            header.flags = static_cast<std::uint16_t>(flags);
            header.header_length = static_cast<std::uint16_t>(header_length);
            header.stream_id = static_cast<std::uint32_t>(stream_id);
            header.sequence = static_cast<std::uint32_t>(sequence);
            header.payload_length = static_cast<std::uint64_t>(payload_length);
            header.payload_crc32 = static_cast<std::uint32_t>(payload_crc32);
            const std::array<std::uint8_t, proto::kHeaderSize> bytes = proto::encode_header(header);
            return make_bytes(env, bytes.data(), bytes.size());
        },
        nullptr);
}

extern "C" JNIEXPORT jlongArray JNICALL Java_stsync_bridge_StsyncBridge_decodeHeader(JNIEnv* env,
                                                                                    jclass,
                                                                                    jbyteArray header) {
    return guarded<jlongArray>(
        [&]() -> jlongArray {
            std::vector<std::uint8_t> bytes;
            if (!read_bytes(env, header, bytes)) {
                return nullptr;
            }
            proto::FrameHeader decoded;
            const proto::FrameError result = proto::decode_header(bytes.data(), bytes.size(), decoded);
            if (result != proto::FrameError::kOk) {
                set_frame_failure(result, std::string("frame header rejected: ") +
                                              proto::to_string(result));
                return nullptr;
            }
            const jlong fields[kHeaderFieldCount] = {
                static_cast<jlong>(decoded.header_version),
                static_cast<jlong>(static_cast<std::uint16_t>(decoded.type)),
                static_cast<jlong>(decoded.flags),
                static_cast<jlong>(decoded.header_length),
                static_cast<jlong>(decoded.stream_id),
                static_cast<jlong>(decoded.sequence),
                static_cast<jlong>(decoded.payload_length),
                static_cast<jlong>(decoded.payload_crc32),
            };
            return make_longs(env, fields, kHeaderFieldCount);
        },
        nullptr);
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_validatePayload(JNIEnv* env,
                                                                                 jclass,
                                                                                 jlongArray header,
                                                                                 jbyteArray payload) {
    return guarded<jint>(
        [&]() -> jint {
            std::vector<jlong> fields;
            if (!read_longs(env, header, fields)) {
                return static_cast<jint>(t_error.status);
            }
            if (fields.size() != kHeaderFieldCount) {
                set_failure(jni::BridgeStatus::kInvalidArgument,
                            "header array must contain exactly 8 fields");
                return static_cast<jint>(jni::BridgeStatus::kInvalidArgument);
            }
            std::vector<std::uint8_t> bytes;
            if (!read_bytes(env, payload, bytes)) {
                return static_cast<jint>(t_error.status);
            }
            const proto::FrameHeader decoded = header_from_fields(fields);
            const proto::FrameError result =
                proto::validate_payload(decoded, bytes.data(), bytes.size());
            if (result != proto::FrameError::kOk) {
                set_frame_failure(result, std::string("payload rejected: ") + proto::to_string(result));
                return static_cast<jint>(jni::BridgeStatus::kFrameRejected);
            }
            return static_cast<jint>(jni::BridgeStatus::kOk);
        },
        static_cast<jint>(jni::BridgeStatus::kInternalError));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_crc32(JNIEnv* env, jclass,
                                                                       jbyteArray data) {
    return guarded<jint>(
        [&]() -> jint {
            std::vector<std::uint8_t> bytes;
            if (!read_bytes(env, data, bytes)) {
                return static_cast<jint>(0);
            }
            return static_cast<jint>(proto::crc32(bytes.data(), bytes.size()));
        },
        static_cast<jint>(0));
}

// ---------------------------------------------------------------------------
// JSON and control messages
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jboolean JNICALL Java_stsync_bridge_StsyncBridge_nativePathAllowed(
    JNIEnv* env, jclass, jstring path) {
    return guarded<jboolean>([&]() -> jboolean {
        std::string value;
        if (!read_jstring(env, path, value)) return JNI_FALSE;
        const auto normalized = core::normalize_relative_path(value, core::PathRules::windows());
        return normalized.ok() && normalized.path.value == value &&
            value.find('\\') == std::string::npos &&
            !core::is_excluded(value, core::default_exclusion_rules()) ? JNI_TRUE : JNI_FALSE;
    }, JNI_FALSE);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_confirmationCode(
    JNIEnv* env, jclass, jstring initiator, jstring responder, jstring session,
    jstring request, jstring nonce) {
    return guarded<jstring>([&]() -> jstring {
        std::string a, b, s, r, n;
        if (!read_jstring(env, initiator, a) || !read_jstring(env, responder, b) ||
            !read_jstring(env, session, s) || !read_jstring(env, request, r) ||
            !read_jstring(env, nonce, n)) return nullptr;
        const auto code = proto::confirmation_code(a, b, s, r, n);
        if (code.empty()) {
            set_failure(jni::BridgeStatus::kInvalidArgument, "invalid confirmation transcript");
            return nullptr;
        }
        return make_jstring(env, code);
    }, nullptr);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_canonicalizeJson(JNIEnv* env,
                                                                                     jclass,
                                                                                     jbyteArray json) {
    return guarded<jstring>(
        [&]() -> jstring {
            std::vector<std::uint8_t> bytes;
            if (!read_bytes(env, json, bytes)) {
                return nullptr;
            }
            proto::JsonError error;
            const std::optional<proto::JsonValue> parsed = proto::parse_json(bytes_view(bytes), &error);
            if (!parsed.has_value()) {
                set_json_failure(error);
                return nullptr;
            }
            return make_jstring(env, proto::write_canonical(*parsed));
        },
        nullptr);
}

namespace {
namespace material = stsync::material;

std::optional<material::PairedPreferenceKind> preference_kind(JNIEnv* env, jstring path) {
    std::string wire;
    if (!read_jstring(env, path, wire)) return std::nullopt;
    const auto scope = material::paired_account_path(wire);
    if (scope && scope->route == material::PairedMaterialRoute::kSettings)
        return material::PairedPreferenceKind::kSettings;
    if (scope && scope->route == material::PairedMaterialRoute::kOpenAiPreset)
        return material::PairedPreferenceKind::kOpenAiPreset;
    set_failure(jni::BridgeStatus::kInvalidArgument, "not a paired preference path");
    return std::nullopt;
}

jbyteArray preference_result(JNIEnv* env, const std::optional<std::string>& result) {
    if (!result) {
        set_failure(jni::BridgeStatus::kJsonRejected, "unsupported paired preference document");
        return nullptr;
    }
    return make_bytes(env, reinterpret_cast<const std::uint8_t*>(result->data()), result->size());
}

bool read_preference_bytes(JNIEnv* env, jbyteArray input, jsize limit, std::vector<std::uint8_t>& bytes) {
    if (input && env->GetArrayLength(input) > limit) {
        set_failure(jni::BridgeStatus::kInvalidArgument, "paired preference document exceeds the limit");
        return false;
    }
    return read_bytes(env, input, bytes);
}
}  // namespace

extern "C" JNIEXPORT jbyteArray JNICALL Java_stsync_bridge_StsyncBridge_projectPairedPreferences(
    JNIEnv* env, jclass, jstring path, jbyteArray input) {
    return guarded<jbyteArray>([&]() -> jbyteArray {
        const auto kind = preference_kind(env, path);
        std::vector<std::uint8_t> bytes;
        if (!kind || !read_preference_bytes(env, input, 16 * 1024 * 1024, bytes)) return nullptr;
        return preference_result(env, material::project_paired_preferences(*kind, bytes_view(bytes)));
    }, nullptr);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_stsync_bridge_StsyncBridge_applyPairedPreferences(
    JNIEnv* env, jclass, jstring path, jbyteArray target, jbyteArray portable) {
    return guarded<jbyteArray>([&]() -> jbyteArray {
        const auto kind = preference_kind(env, path);
        std::vector<std::uint8_t> local, received;
        if (!kind || !read_preference_bytes(env, target, 16 * 1024 * 1024, local) ||
            !read_preference_bytes(env, portable, 4096, received)) return nullptr;
        return preference_result(env, material::apply_paired_preferences(*kind, bytes_view(local), bytes_view(received)));
    }, nullptr);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_mergeTavernSettings(
    JNIEnv* env, jclass, jstring baseline_json, jstring target_json, jstring incoming_json,
    jstring resolutions_json) {
    return guarded<jstring>([&]() -> jstring {
        std::string baseline;
        std::string target;
        std::string incoming;
        std::string resolutions_text;
        if (!read_jstring(env, baseline_json, baseline) ||
            !read_jstring(env, target_json, target) ||
            !read_jstring(env, incoming_json, incoming) ||
            !read_jstring(env, resolutions_json, resolutions_text)) return nullptr;

        std::vector<stsync::material::SettingsResolution> resolutions;
        proto::JsonError parse_error;
        const auto parsed_resolutions = proto::parse_json(resolutions_text, &parse_error);
        if (!parsed_resolutions || !parsed_resolutions->is_object()) {
            set_json_failure(parse_error);
            return nullptr;
        }
        for (const auto& member : parsed_resolutions->as_object()) {
            if (!member.second.is_string()) continue;
            const std::string side(member.second.as_string());
            if (side == "target") {
                resolutions.push_back({member.first, stsync::material::SettingsSide::kTarget});
            } else if (side == "incoming") {
                resolutions.push_back({member.first, stsync::material::SettingsSide::kIncoming});
            }
        }

        const auto merged = stsync::material::merge_tavern_settings(
            baseline, target, incoming, resolutions);
        proto::JsonObject response;
        response.emplace_back("valid", proto::JsonValue::boolean(merged.valid));
        response.emplace_back("ready", proto::JsonValue::boolean(merged.ready));
        response.emplace_back("merged_json", proto::JsonValue::string(merged.merged_json));
        response.emplace_back("error", proto::JsonValue::string(merged.error));
        proto::JsonArray conflicts;
        for (const auto& conflict : merged.conflicts) {
            proto::JsonObject item;
            item.emplace_back("path", proto::JsonValue::string(conflict.path));
            item.emplace_back("resolution", proto::JsonValue::string(
                conflict.resolution ? stsync::material::to_string(*conflict.resolution) : ""));
            conflicts.push_back(proto::JsonValue::object(std::move(item)));
        }
        response.emplace_back("conflicts", proto::JsonValue::array(std::move(conflicts)));
        proto::JsonArray preserved;
        for (const std::string& path : merged.preserved_target_fields) {
            preserved.push_back(proto::JsonValue::string(path));
        }
        response.emplace_back("preserved_target_fields", proto::JsonValue::array(std::move(preserved)));
        return make_jstring(env, proto::write_canonical(proto::JsonValue::object(std::move(response))));
    }, nullptr);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_planGroupBundle(
    JNIEnv* env, jclass, jstring group_path, jstring group_json, jstring target_paths_json,
    jstring staged_paths_json) {
    return guarded<jstring>([&]() -> jstring {
        std::string path;
        std::string group;
        std::string targets_text;
        std::string staged_text;
        if (!read_jstring(env, group_path, path) || !read_jstring(env, group_json, group) ||
            !read_jstring(env, target_paths_json, targets_text) ||
            !read_jstring(env, staged_paths_json, staged_text)) return nullptr;

        const auto read_paths = [](const std::string& text, std::vector<std::string>* output) {
            proto::JsonError error;
            const auto parsed = proto::parse_json(text, &error);
            if (!parsed || !parsed->is_array()) {
                set_json_failure(error);
                return false;
            }
            for (const proto::JsonValue& value : parsed->as_array()) {
                if (!value.is_string()) {
                    set_failure(jni::BridgeStatus::kInvalidArgument, "group path inventory must contain strings");
                    return false;
                }
                output->emplace_back(value.as_string());
            }
            return true;
        };
        std::vector<std::string> target_paths;
        std::vector<std::string> staged_paths;
        if (!read_paths(targets_text, &target_paths) || !read_paths(staged_text, &staged_paths)) return nullptr;
        const auto plan = stsync::material::plan_group_bundle(path, group, target_paths, staged_paths);
        proto::JsonObject response;
        response.emplace_back("valid", proto::JsonValue::boolean(plan.valid));
        response.emplace_back("ready", proto::JsonValue::boolean(plan.ready));
        response.emplace_back("error", proto::JsonValue::string(plan.error));
        const auto to_array = [](const std::vector<std::string>& values) {
            proto::JsonArray result;
            for (const std::string& value : values) result.push_back(proto::JsonValue::string(value));
            return result;
        };
        response.emplace_back("staged_paths", proto::JsonValue::array(to_array(plan.staged_paths)));
        response.emplace_back("already_present_paths", proto::JsonValue::array(to_array(plan.already_present_paths)));
        response.emplace_back("unresolved_references", proto::JsonValue::array(to_array(plan.unresolved_references)));
        return make_jstring(env, proto::write_canonical(proto::JsonValue::object(std::move(response))));
    }, nullptr);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_normalizeControlMessage(
    JNIEnv* env, jclass, jbyteArray payload) {
    return guarded<jstring>(
        [&]() -> jstring {
            std::vector<std::uint8_t> bytes;
            if (!read_bytes(env, payload, bytes)) {
                return nullptr;
            }
            const std::string_view text = bytes_view(bytes);
            proto::JsonError error;
            const std::optional<proto::JsonValue> parsed = proto::parse_json(text, &error);
            if (!parsed.has_value()) {
                set_json_failure(error);
                return nullptr;
            }
            const std::string kind = field_string(*parsed, "kind");
            proto::MessageType type = proto::MessageType::kInvalid;
            if (!message_type_from_kind(kind, type)) {
                set_failure(jni::BridgeStatus::kMessageRejected,
                            kind.empty() ? "control message has no kind" : "unknown message kind: " + kind);
                return nullptr;
            }
            if (!proto::decode_control(type, text, &error).has_value()) {
                set_failure(jni::BridgeStatus::kMessageRejected,
                            "control message rejected: " + error.message);
                return nullptr;
            }
            std::string canonical;
            if (!recode_control(type, *parsed, canonical)) {
                set_failure(jni::BridgeStatus::kMessageRejected,
                            "control message " + kind + " cannot be re-encoded from its canonical form");
                return nullptr;
            }
            return make_jstring(env, canonical);
        },
        nullptr);
}

// ---------------------------------------------------------------------------
// Judgement
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_judgeItem(
    JNIEnv* env, jclass, jint baseline_state, jlong baseline_size, jstring baseline_digest,
    jint local_state, jlong local_size, jstring local_digest, jint remote_state, jlong remote_size,
    jstring remote_digest, jboolean has_merge_capability, jboolean allow_same_name_keep_both) {
    return guarded<jstring>(
        [&]() -> jstring {
            std::string baseline_hex;
            std::string local_hex;
            std::string remote_hex;
            if (!read_jstring(env, baseline_digest, baseline_hex) ||
                !read_jstring(env, local_digest, local_hex) ||
                !read_jstring(env, remote_digest, remote_hex)) {
                return nullptr;
            }
            core::ItemStates states;
            if (!snapshot_from_args(baseline_state, baseline_size, baseline_hex, states.baseline) ||
                !snapshot_from_args(local_state, local_size, local_hex, states.local) ||
                !snapshot_from_args(remote_state, remote_size, remote_hex, states.remote)) {
                return nullptr;
            }
            core::JudgeOptions options;
            options.has_merge_capability = has_merge_capability != JNI_FALSE;
            options.allow_same_name_keep_both = allow_same_name_keep_both != JNI_FALSE;
            const core::Judgement judgement = core::judge_item(states, options);

            proto::JsonObject object;
            object.emplace_back("action", proto::JsonValue::string(core::to_string(judgement.action)));
            object.emplace_back("direction",
                                proto::JsonValue::string(core::to_string(judgement.direction)));
            object.emplace_back("local_change",
                                proto::JsonValue::string(core::to_string(judgement.local_change)));
            object.emplace_back("remote_change",
                                proto::JsonValue::string(core::to_string(judgement.remote_change)));
            object.emplace_back("reason", proto::JsonValue::string(judgement.reason_code));
            object.emplace_back("requires_decision",
                                proto::JsonValue::boolean(judgement.requires_decision));
            object.emplace_back("merge_available",
                                proto::JsonValue::boolean(judgement.merge_available));
            object.emplace_back("retains_both_copies",
                                proto::JsonValue::boolean(judgement.retains_both_copies));
            return make_jstring(env, proto::canonical_payload(proto::JsonValue::object(std::move(object))));
        },
        nullptr);
}

// ---------------------------------------------------------------------------
// Consensus
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_applyTaskResult(
    JNIEnv* env, jclass, jstring baseline_json, jstring result_json, jboolean advance_on_verified,
    jboolean require_matching_device_pair) {
    return guarded<jstring>(
        [&]() -> jstring {
            std::string baseline_text;
            std::string result_text;
            if (!read_jstring(env, baseline_json, baseline_text) ||
                !read_jstring(env, result_json, result_text)) {
                return nullptr;
            }
            proto::JsonValue baseline_value;
            proto::JsonValue result_value;
            if (!parse_json_text(baseline_text, baseline_value) ||
                !parse_json_text(result_text, result_value)) {
                return nullptr;
            }
            core::Baseline baseline;
            core::TaskResultSet result;
            if (!baseline_from_json(baseline_value, baseline) ||
                !task_result_from_json(result_value, result)) {
                return nullptr;
            }
            core::ConsensusOptions options;
            options.advance_on_verified = advance_on_verified != JNI_FALSE;
            options.require_matching_device_pair = require_matching_device_pair != JNI_FALSE;
            const std::vector<core::ConsensusChange> changes =
                core::apply_task_result(baseline, result, options);
            return make_jstring(env, proto::canonical_payload(consensus_to_json(baseline, changes)));
        },
        nullptr);
}

// ---------------------------------------------------------------------------
// Error record accessors
//
// These read the record left by the previous call and therefore must not clear
// it first (unlike every other entry point, which starts from a clean record).
// ---------------------------------------------------------------------------

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_lastErrorCode(JNIEnv*, jclass) {
    return static_cast<jint>(t_error.status);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_lastErrorName(JNIEnv* env,
                                                                                  jclass) {
    return make_jstring(env, jni::to_string(t_error.status));
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_lastErrorDetail(JNIEnv* env,
                                                                                    jclass) {
    return make_jstring(env, t_error.detail);
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_lastErrorCategory(JNIEnv*, jclass) {
    return static_cast<jint>(t_error.category);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_lastErrorCategoryName(
    JNIEnv* env, jclass) {
    return make_jstring(env, proto::to_string(t_error.category));
}

extern "C" JNIEXPORT jint JNICALL Java_stsync_bridge_StsyncBridge_lastFrameError(JNIEnv*, jclass) {
    return static_cast<jint>(t_error.frame);
}

extern "C" JNIEXPORT jstring JNICALL Java_stsync_bridge_StsyncBridge_lastFrameErrorName(JNIEnv* env,
                                                                                       jclass) {
    return make_jstring(env, proto::to_string(t_error.frame));
}

extern "C" JNIEXPORT void JNICALL Java_stsync_bridge_StsyncBridge_clearLastError(JNIEnv*, jclass) {
    clear_error();
}
