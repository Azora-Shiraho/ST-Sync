#include "stsync/protocol/frame.hpp"

#include <cstring>

namespace stsync::protocol {
namespace {

constexpr std::uint8_t kMagic[4] = {'S', 'T', 'S', 'Y'};

void put_u16(std::uint8_t* out, std::uint16_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    out[1] = static_cast<std::uint8_t>(value & 0xFF);
}

void put_u32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    out[3] = static_cast<std::uint8_t>(value & 0xFF);
}

void put_u64(std::uint8_t* out, std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        out[index] = static_cast<std::uint8_t>((value >> (56 - 8 * index)) & 0xFF);
    }
}

std::uint16_t read_u16(const std::uint8_t* in) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[0]) << 8) |
                                      static_cast<std::uint16_t>(in[1]));
}

std::uint32_t read_u32(const std::uint8_t* in) {
    return (static_cast<std::uint32_t>(in[0]) << 24) | (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) | static_cast<std::uint32_t>(in[3]);
}

std::uint64_t read_u64(const std::uint8_t* in) {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value = (value << 8) | static_cast<std::uint64_t>(in[index]);
    }
    return value;
}

bool is_known_message_type(std::uint16_t raw) {
    switch (static_cast<MessageType>(raw)) {
        case MessageType::kHello:
        case MessageType::kHelloAck:
        case MessageType::kPairRequest:
        case MessageType::kPairConfirm:
        case MessageType::kCapabilityReport:
        case MessageType::kManifestRequest:
        case MessageType::kManifestResponse:
        case MessageType::kFileRequest:
        case MessageType::kFileChunk:
        case MessageType::kFileEnd:
        case MessageType::kTaskSubmit:
        case MessageType::kTaskStatus:
        case MessageType::kTaskResult:
        case MessageType::kTaskCancel:
        case MessageType::kError:
        case MessageType::kPing:
        case MessageType::kPong:
        case MessageType::kSessionClose:
        case MessageType::kSaveRequest:
        case MessageType::kSaveReport:
            return true;
        case MessageType::kInvalid:
        default:
            return false;
    }
}

}  // namespace

std::array<std::uint8_t, kHeaderSize> encode_header(const FrameHeader& header) {
    std::array<std::uint8_t, kHeaderSize> bytes{};
    std::memcpy(bytes.data(), kMagic, sizeof(kMagic));
    put_u16(bytes.data() + 4, header.header_version);
    put_u16(bytes.data() + 6, static_cast<std::uint16_t>(header.type));
    put_u16(bytes.data() + 8, header.flags);
    put_u16(bytes.data() + 10, header.header_length == 0
                                   ? static_cast<std::uint16_t>(kHeaderSize)
                                   : header.header_length);
    put_u32(bytes.data() + 12, header.stream_id);
    put_u32(bytes.data() + 16, header.sequence);
    put_u64(bytes.data() + 20, header.payload_length);
    put_u32(bytes.data() + 28, header.payload_crc32);
    return bytes;
}

FrameError decode_header(const std::uint8_t* data, std::size_t size, FrameHeader& header) {
    if (data == nullptr || size < kHeaderSize) {
        return FrameError::kTooShort;
    }
    if (std::memcmp(data, kMagic, sizeof(kMagic)) != 0) {
        return FrameError::kBadMagic;
    }

    const std::uint16_t header_version = read_u16(data + 4);
    if (header_version != kHeaderVersion) {
        return FrameError::kBadHeaderVersion;
    }

    const std::uint16_t raw_type = read_u16(data + 6);
    if (!is_known_message_type(raw_type)) {
        return FrameError::kUnknownMessageType;
    }

    const std::uint16_t flags = read_u16(data + 8);
    if ((flags & ~kKnownFlagMask) != 0) {
        return FrameError::kUnknownFlags;
    }

    const std::uint16_t header_length = read_u16(data + 10);
    if (header_length != kHeaderSize) {
        return FrameError::kBadHeaderLength;
    }

    header.header_version = header_version;
    header.type = static_cast<MessageType>(raw_type);
    header.flags = flags;
    header.header_length = header_length;
    header.stream_id = read_u32(data + 12);
    header.sequence = read_u32(data + 16);
    header.payload_length = read_u64(data + 20);
    header.payload_crc32 = read_u32(data + 28);
    return FrameError::kOk;
}

std::size_t max_payload_for(MessageType type) {
    switch (type) {
        case MessageType::kFileChunk:
            return kMaxFileChunkPayload;
        case MessageType::kInvalid:
            return 0;
        default:
            return kMaxControlPayload;
    }
}

FrameError validate_payload(const FrameHeader& header, const std::uint8_t* payload,
                            std::size_t payload_size) {
    const std::size_t limit = max_payload_for(header.type);
    if (header.payload_length > limit) {
        return FrameError::kPayloadTooLarge;
    }
    if (header.payload_length != payload_size) {
        return FrameError::kPayloadTooLarge;
    }
    if (payload_size == 0) {
        return header.payload_crc32 == 0 ? FrameError::kOk : FrameError::kCrcMismatch;
    }
    if (payload == nullptr) {
        return FrameError::kTooShort;
    }
    if (crc32(payload, payload_size) != header.payload_crc32) {
        return FrameError::kCrcMismatch;
    }
    return FrameError::kOk;
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t index = 0; index < size; ++index) {
        crc ^= data[index];
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-(static_cast<int>(crc & 1u)));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

const char* to_string(FrameError error) {
    switch (error) {
        case FrameError::kOk:
            return "ok";
        case FrameError::kTooShort:
            return "too_short";
        case FrameError::kBadMagic:
            return "bad_magic";
        case FrameError::kBadHeaderVersion:
            return "bad_header_version";
        case FrameError::kBadHeaderLength:
            return "bad_header_length";
        case FrameError::kUnknownMessageType:
            return "unknown_message_type";
        case FrameError::kUnknownFlags:
            return "unknown_flags";
        case FrameError::kUnsupportedVersion:
            return "unsupported_version";
        case FrameError::kPayloadTooLarge:
            return "payload_too_large";
        case FrameError::kCrcMismatch:
            return "crc_mismatch";
    }
    return "unknown";
}

}  // namespace stsync::protocol