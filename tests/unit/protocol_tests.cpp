// Protocol tests: framing, canonical JSON, message round trips and the shared
// fixture samples that the Kotlin side must reproduce byte for byte.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "stsync/protocol/frame.hpp"
#include "stsync/protocol/confirmation.hpp"
#include "stsync/protocol/json.hpp"
#include "stsync/protocol/limits.hpp"
#include "stsync/protocol/messages.hpp"
#include "test_support.hpp"

namespace {

using namespace stsync::protocol;

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

std::string trim_right(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

std::filesystem::path fixture_path(const char* relative) {
    // The repository path contains non-ASCII characters, so the UTF-8
    // compile-time value must be converted explicitly on Windows.
    const std::string full = std::string(STSYNC_FIXTURE_DIR) + "/" + relative;
    const std::u8string utf8(full.begin(), full.end());
    return std::filesystem::path(utf8);
}

MessageType type_from_kind(const std::string& kind) {
    for (std::uint16_t raw = 1; raw <= 20; ++raw) {
        const auto type = static_cast<MessageType>(raw);
        if (kind == to_string(type)) {
            return type;
        }
    }
    return MessageType::kInvalid;
}

bool validate_and_reencode(const std::string& kind, const JsonValue& value, std::string& output) {
    for (const auto type : {MessageType::kFileRequest, MessageType::kFileEnd}) {
        if (kind != to_string(type)) continue;
        FileReadMessage message;
        if (!from_json(value, message, type)) return false;
        output = canonical_payload(to_json(message, type)); return true;
    }
    for (const auto type : {MessageType::kPairRequest, MessageType::kPairConfirm,
                            MessageType::kPing, MessageType::kPong, MessageType::kManifestRequest}) {
        if (kind == to_string(type)) {
            ControlEnvelope envelope;
            if (!from_json(value, envelope)) return false;
            output = canonical_payload(to_json(envelope, type));
            return true;
        }
    }
    if (kind == to_string(MessageType::kHello)) {
        HelloMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kHelloAck)) {
        HelloAckMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kCapabilityReport)) {
        CapabilityReportMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kError)) {
        ErrorMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kTaskStatus)) {
        TaskStatusMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kTaskResult)) {
        TaskResultMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    if (kind == to_string(MessageType::kManifestResponse)) {
        ManifestBatchMessage message;
        if (!from_json(value, message)) {
            return false;
        }
        output = canonical_payload(to_json(message));
        return true;
    }
    return false;
}

}  // namespace

STSYNC_TEST(frame_header_round_trip) {
    FrameHeader header;
    header.type = MessageType::kManifestResponse;
    header.flags = static_cast<std::uint16_t>(MessageFlag::kResponse | MessageFlag::kControlJson);
    header.stream_id = 7;
    header.sequence = 4294967295u;
    header.payload_length = 9007199254740993ull;
    header.payload_crc32 = 0xDEADBEEFu;

    const std::array<std::uint8_t, kHeaderSize> bytes = encode_header(header);
    STSYNC_CHECK_EQ(bytes.size(), kHeaderSize);
    STSYNC_CHECK_EQ(bytes[0], static_cast<std::uint8_t>('S'));
    STSYNC_CHECK_EQ(bytes[3], static_cast<std::uint8_t>('Y'));
    // 64-bit length occupies offsets 20..27 in big-endian order.
    STSYNC_CHECK_EQ(bytes[20], static_cast<std::uint8_t>(0x00));
    STSYNC_CHECK_EQ(bytes[21], static_cast<std::uint8_t>(0x20));
    STSYNC_CHECK_EQ(bytes[27], static_cast<std::uint8_t>(0x01));

    FrameHeader decoded;
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) == FrameError::kOk);
    STSYNC_CHECK_EQ(static_cast<std::uint16_t>(decoded.type),
                    static_cast<std::uint16_t>(MessageType::kManifestResponse));
    STSYNC_CHECK_EQ(decoded.flags, header.flags);
    STSYNC_CHECK_EQ(decoded.stream_id, header.stream_id);
    STSYNC_CHECK_EQ(decoded.sequence, header.sequence);
    STSYNC_CHECK_EQ(decoded.payload_length, header.payload_length);
    STSYNC_CHECK_EQ(decoded.payload_crc32, header.payload_crc32);
}

STSYNC_TEST(frame_rejects_invalid_headers) {
    FrameHeader header;
    header.type = MessageType::kHello;
    std::array<std::uint8_t, kHeaderSize> bytes = encode_header(header);
    FrameHeader decoded;

    STSYNC_CHECK(decode_header(bytes.data(), kHeaderSize - 1, decoded) == FrameError::kTooShort);
    STSYNC_CHECK(decode_header(nullptr, 0, decoded) == FrameError::kTooShort);

    bytes[0] = 'X';
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) == FrameError::kBadMagic);
    bytes = encode_header(header);

    bytes[5] = 9;
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) ==
                 FrameError::kBadHeaderVersion);
    bytes = encode_header(header);

    bytes[7] = 99;
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) ==
                 FrameError::kUnknownMessageType);
    bytes = encode_header(header);

    bytes[9] = 0x80;  // undefined flag bit
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) == FrameError::kUnknownFlags);
    bytes = encode_header(header);

    bytes[10] = 0;
    bytes[11] = 64;  // header length must stay 32
    STSYNC_CHECK(decode_header(bytes.data(), bytes.size(), decoded) ==
                 FrameError::kBadHeaderLength);
}

STSYNC_TEST(frame_payload_limits_and_crc) {
    const std::string control = "{\"kind\":\"ping\"}";
    FrameHeader header;
    header.type = MessageType::kPing;
    header.flags = static_cast<std::uint16_t>(MessageFlag::kControlJson);
    header.payload_length = control.size();
    header.payload_crc32 = crc32(reinterpret_cast<const std::uint8_t*>(control.data()),
                                 control.size());
    STSYNC_CHECK(validate_payload(header, reinterpret_cast<const std::uint8_t*>(control.data()),
                                  control.size()) == FrameError::kOk);

    STSYNC_CHECK_EQ(max_payload_for(MessageType::kFileChunk), kMaxFileChunkPayload);
    STSYNC_CHECK_EQ(max_payload_for(MessageType::kHello), kMaxControlPayload);

    FrameHeader too_large = header;
    too_large.type = MessageType::kFileChunk;
    too_large.payload_length = kMaxFileChunkPayload + 1;
    STSYNC_CHECK(validate_payload(too_large, reinterpret_cast<const std::uint8_t*>(control.data()),
                                  control.size()) == FrameError::kPayloadTooLarge);

    FrameHeader bad_crc = header;
    bad_crc.payload_crc32 ^= 0x1u;
    STSYNC_CHECK(validate_payload(bad_crc, reinterpret_cast<const std::uint8_t*>(control.data()),
                                  control.size()) == FrameError::kCrcMismatch);

    FrameHeader mismatched = header;
    mismatched.payload_length = control.size() + 1;
    STSYNC_CHECK(validate_payload(mismatched,
                                  reinterpret_cast<const std::uint8_t*>(control.data()),
                                  control.size()) == FrameError::kPayloadTooLarge);

    FrameHeader empty;
    empty.type = MessageType::kPing;
    STSYNC_CHECK(validate_payload(empty, nullptr, 0) == FrameError::kOk);
    empty.payload_crc32 = 1;
    STSYNC_CHECK(validate_payload(empty, nullptr, 0) == FrameError::kCrcMismatch);
}

STSYNC_TEST(crc32_reference_vector) {
    const std::string sample = "123456789";
    STSYNC_CHECK_EQ(crc32(reinterpret_cast<const std::uint8_t*>(sample.data()), sample.size()),
                    0xCBF43926u);
}

STSYNC_TEST(json_canonical_and_escapes) {
    const std::string text = R"({"b":1,"a":"x\u4e2d","c":[true,false,null],"d":{"z":"\n"}})";
    JsonError error;
    const std::optional<JsonValue> parsed = parse_json(text, &error);
    STSYNC_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        STSYNC_FAIL(error.message);
        return;
    }

    STSYNC_CHECK_EQ(std::string(parsed->find("a")->as_string()), std::string("x中"));
    STSYNC_CHECK_EQ(parsed->find("c")->size(), static_cast<std::size_t>(3));
    STSYNC_CHECK(parsed->find("c")->at(0).as_bool());

    const std::string canonical = write_canonical(*parsed);
    STSYNC_CHECK_EQ(canonical,
                    std::string("{\"a\":\"x中\",\"b\":1,\"c\":[true,false,null],\"d\":{\"z\":\"\\n\"}}"));
    // A second pass must be stable.
    STSYNC_CHECK_EQ(write_canonical(*parse_json(canonical)), canonical);
}

STSYNC_TEST(json_rejects_bad_input) {
    JsonError error;
    STSYNC_CHECK(!parse_json("{\"a\":1} trailing", &error).has_value());
    STSYNC_CHECK(!error.message.empty());
    STSYNC_CHECK(!parse_json("{\"a\":}", &error).has_value());
    STSYNC_CHECK(!parse_json("{\"a\":1,}", &error).has_value());
    STSYNC_CHECK(!parse_json("[1,2", &error).has_value());
    STSYNC_CHECK(!parse_json("\"unterminated", &error).has_value());
    STSYNC_CHECK(!parse_json("\"bad\ncontrol\"", &error).has_value());
    STSYNC_CHECK(!parse_json("\"\\uD800\"", &error).has_value());    // lone high surrogate
    STSYNC_CHECK(!parse_json("\"\\uDC00\"", &error).has_value());    // lone low surrogate
    STSYNC_CHECK(!parse_json("\"\\q\"", &error).has_value());
    STSYNC_CHECK(!parse_json("01", &error).has_value());
    STSYNC_CHECK(!parse_json("", &error).has_value());

    std::string deep = "[";
    for (std::size_t index = 0; index < kMaxJsonDepth + 4; ++index) {
        deep += "[";
    }
    for (std::size_t index = 0; index < kMaxJsonDepth + 4; ++index) {
        deep += "]";
    }
    deep += "]";
    STSYNC_CHECK(!parse_json(deep, &error).has_value());

    JsonLimits small;
    small.max_bytes = 8;
    STSYNC_CHECK(!parse_json("{\"a\":1234}", &error, small).has_value());
}

STSYNC_TEST(json_keeps_64bit_precision) {
    const std::int64_t big = 9007199254740993ll;   // 2^53 + 1
    const std::int64_t limit = 9223372036854775807ll;

    const std::string text = R"({"a":"9007199254740993","b":"9223372036854775807"})";
    const std::optional<JsonValue> parsed = parse_json(text);
    STSYNC_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    STSYNC_CHECK_EQ(json_int64(parsed->find("a")), big);
    STSYNC_CHECK_EQ(json_int64(parsed->find("b")), limit);

    // Canonical output writes 64-bit values as decimal strings.
    JsonObject object;
    set_int64(object, "size", big);
    const std::string canonical = write_canonical(JsonValue::object(std::move(object)));
    STSYNC_CHECK_EQ(canonical, std::string("{\"size\":\"9007199254740993\"}"));

    // A JSON number that overflows int64 keeps its decimal text.
    const std::optional<JsonValue> overflow = parse_json("{\"n\":123456789012345678901234567890}");
    STSYNC_CHECK(overflow.has_value());
    if (overflow.has_value()) {
        STSYNC_CHECK(overflow->find("n")->is_string());
    }
}

STSYNC_TEST(message_round_trips) {
    HelloMessage hello;
    hello.envelope.version = ProtocolVersion{};
    hello.envelope.request_id = "req-1";
    hello.envelope.session_id = "sess-1";
    hello.device_id = "desktop-1";
    hello.device_name = "书房电脑";
    hello.app_version = "0.1.0";
    hello.platform = "windows";
    hello.nonce = "nonce-1";
    hello.run_intent_revision = 5;
    hello.capabilities.add(capability::kProtocolNative);
    hello.capabilities.add(capability::kContentDeploy);

    const std::string payload = encode_control(MessageType::kHello, to_json(hello));
    STSYNC_CHECK(!payload.empty());
    const std::optional<JsonValue> decoded = decode_control(MessageType::kHello, payload);
    STSYNC_CHECK(decoded.has_value());
    if (!decoded.has_value()) {
        return;
    }
    HelloMessage restored;
    STSYNC_CHECK(from_json(*decoded, restored));
    STSYNC_CHECK_EQ(restored.device_id, hello.device_id);
    STSYNC_CHECK_EQ(restored.device_name, hello.device_name);
    STSYNC_CHECK_EQ(restored.run_intent_revision, hello.run_intent_revision);
    STSYNC_CHECK(restored.capabilities.has(capability::kContentDeploy));

    // Kind mismatch between frame type and payload is rejected.
    JsonError error;
    STSYNC_CHECK(!decode_control(MessageType::kHelloAck, payload, &error).has_value());
    STSYNC_CHECK(!error.message.empty());

    TaskStatusMessage status;
    status.envelope.version = ProtocolVersion{};
    status.envelope.task_id = "task-1";
    status.state = TaskState::kDeploying;
    status.progress_percent = 42;
    status.transferred_bytes = 44040192;
    status.total_bytes = 104857600;
    status.generation = 4;
    TaskStatusMessage status_restored;
    STSYNC_CHECK(from_json(to_json(status), status_restored));
    STSYNC_CHECK_EQ(status_restored.transferred_bytes, status.transferred_bytes);
    STSYNC_CHECK_EQ(status_restored.total_bytes, status.total_bytes);
    STSYNC_CHECK_EQ(static_cast<std::uint32_t>(status_restored.state),
                    static_cast<std::uint32_t>(status.state));

    TaskStatusMessage invalid = status;
    invalid.progress_percent = 101;
    TaskStatusMessage ignored;
    STSYNC_CHECK(!from_json(to_json(invalid), ignored));

    ErrorMessage error_message;
    error_message.envelope.version = ProtocolVersion{};
    error_message.category = ErrorCategory::kPathRejected;
    error_message.detail = "路径包含未支持的保留名称";
    ErrorMessage error_restored;
    STSYNC_CHECK(from_json(to_json(error_message), error_restored));
    STSYNC_CHECK_EQ(static_cast<std::uint32_t>(error_restored.category),
                    static_cast<std::uint32_t>(ErrorCategory::kPathRejected));
    STSYNC_CHECK_EQ(error_restored.detail, error_message.detail);
}

STSYNC_TEST(capability_negotiation) {
    CapabilitySet peer;
    peer.add(capability::kContentDeploy);
    peer.add("future.experimental");

    STSYNC_CHECK(operation_available(peer, capability::kContentDeploy));
    STSYNC_CHECK(!operation_available(peer, capability::kSaveCoordinate));
    // An unknown capability name never enables an operation.
    STSYNC_CHECK(!operation_available(peer, "future.experimental"));
    STSYNC_CHECK_EQ(peer.unknown_names().size(), static_cast<std::size_t>(1));

    peer.canonicalize();
    STSYNC_CHECK(std::is_sorted(peer.names.begin(), peer.names.end()));
    STSYNC_CHECK_EQ(known_capability_count(), static_cast<std::size_t>(13));
    STSYNC_CHECK(is_known_capability(known_capability(0)));
    STSYNC_CHECK(!is_known_capability("unknown.capability"));
}

STSYNC_TEST(protocol_fixtures_are_canonical_and_parse) {
    const std::filesystem::path directory = fixture_path("protocol");
    STSYNC_CHECK(std::filesystem::exists(directory));
    if (!std::filesystem::exists(directory)) {
        return;
    }

    std::size_t examined = 0;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(directory)) {
        if (entry.path().extension() != ".json") {
            continue;
        }
        ++examined;
        const std::string raw = read_text_file(entry.path());
        const std::string expected = trim_right(raw);
        const std::string name = entry.path().filename().string();

        JsonError error;
        const std::optional<JsonValue> parsed = parse_json(expected, &error);
        STSYNC_CHECK(parsed.has_value());
        if (!parsed.has_value()) {
            STSYNC_FAIL(name + ": " + error.message);
            continue;
        }

        const JsonValue* kind = parsed->find("kind");
        STSYNC_CHECK(kind != nullptr && kind->is_string());
        if (kind == nullptr || !kind->is_string()) {
            continue;
        }
        const std::string kind_text(kind->as_string());

        // The frame type must accept the payload without a kind mismatch.
        const MessageType type = type_from_kind(kind_text);
        STSYNC_CHECK(type != MessageType::kInvalid);
        if (type == MessageType::kInvalid) {
            continue;
        }
        STSYNC_CHECK(decode_control(type, expected).has_value());

        std::string reencoded;
        STSYNC_CHECK(validate_and_reencode(kind_text, *parsed, reencoded));
        if (reencoded != expected) {
            STSYNC_FAIL(name + ": fixture is not the canonical encoder output");
        }
    }
    STSYNC_CHECK_EQ(examined, static_cast<std::size_t>(16));
}

STSYNC_TEST(manifest_fixture_keeps_large_values) {
    const std::string raw = read_text_file(fixture_path("protocol/manifest_batch.json"));
    STSYNC_CHECK(!raw.empty());
    const std::optional<JsonValue> parsed = parse_json(raw);
    STSYNC_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    ManifestBatchMessage message;
    STSYNC_CHECK(from_json(*parsed, message));
    STSYNC_CHECK_EQ(message.entries.size(), static_cast<std::size_t>(2));
    if (message.entries.size() != 2) {
        return;
    }
    STSYNC_CHECK_EQ(message.entries[0].path, std::string("角色卡/爱丽丝.png"));
    STSYNC_CHECK_EQ(message.entries[0].size_bytes, 9007199254740993ull);
    STSYNC_CHECK_EQ(message.entries[0].mtime_ns, 1760000000123456789ull);
    STSYNC_CHECK_EQ(message.entries[0].digest.size(), static_cast<std::size_t>(71));
    STSYNC_CHECK(!message.entries[1].present);
    STSYNC_CHECK(message.more);
}

STSYNC_TEST(confirmation_code_binds_both_certificates_and_transcript) {
    const auto fixture = parse_json(read_text_file(fixture_path("identity/confirmation.json")));
    STSYNC_CHECK(fixture.has_value());
    if (!fixture) return;
    const auto field = [&](const char* key) { return std::string(fixture->find(key)->as_string()); };
    const auto a = field("initiator_pin"), b = field("responder_pin");
    const auto s = field("session"), r = field("request"), n = field("nonce");
    const auto code = confirmation_code(a, b, s, r, n);
    STSYNC_CHECK_EQ(code, field("expected"));
    STSYNC_CHECK(code != confirmation_code(b, a, s, r, n));
    STSYNC_CHECK(code != confirmation_code(a, b, s + "x", r, n));
    STSYNC_CHECK(code != confirmation_code(a, b, s, r + "x", n));
    STSYNC_CHECK(code != confirmation_code(a, b, s, r, n + "x"));
    STSYNC_CHECK(confirmation_code(a, a, s, r, n).empty());
    STSYNC_CHECK(confirmation_code("invalid", b, s, r, n).empty());
    STSYNC_CHECK(confirmation_code(a, b, "", r, n).empty());
    STSYNC_CHECK(confirmation_code(a, b, s, r, std::string(129, 'n')).empty());
}

STSYNC_TEST(native_file_contract_rejects_stale_or_unsafe_requests) {
    FileReadMessage request;
    request.envelope.session_id = "session"; request.envelope.request_id = "request";
    request.envelope.task_id = "task"; request.mapping_id = "mapping"; request.root_id = "root";
    request.path = "cards/test.png"; request.digest = "sha256:" + std::string(64, 'a');
    request.size_bytes = 12; request.stream_id = 1;
    FileReadMessage parsed;
    STSYNC_CHECK(from_json(to_json(request, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    STSYNC_CHECK(!from_json(to_json(request, MessageType::kFileRequest), parsed, MessageType::kFileEnd));
    for (const auto& path : {"../escape", "C:/escape", "/escape", "cards/.git/config", "NUL", "cards//x"}) {
        auto invalid = request; invalid.path = path;
        STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    }
    auto invalid = request; invalid.digest = "sha256:" + std::string(64, 'z');
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    invalid = request; invalid.root_id.clear();
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    invalid = request; invalid.envelope.task_id.clear();
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    invalid = request; invalid.stream_id = 0;
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    invalid = request; invalid.stream_id = 4097;
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
    invalid = request; invalid.size_bytes = 8ULL * 1024 * 1024 * 1024 + 1;
    STSYNC_CHECK(!from_json(to_json(invalid, MessageType::kFileRequest), parsed, MessageType::kFileRequest));
}
