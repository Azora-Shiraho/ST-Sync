#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "stsync/protocol/limits.hpp"

namespace stsync::protocol {

// Versioned message header, 32 bytes, big-endian on the wire.
//
//   offset  size  field
//        0     4  magic 'S''T''S''Y'
//        4     2  header version
//        6     2  message type
//        8     2  flags
//       10     2  header length (32)
//       12     4  stream id
//       16     4  sequence
//       20     8  payload length
//       28     4  payload CRC-32 (IEEE)
struct FrameHeader {
    std::uint16_t header_version{kHeaderVersion};
    MessageType type{MessageType::kInvalid};
    std::uint16_t flags{0};
    std::uint16_t header_length{static_cast<std::uint16_t>(kHeaderSize)};
    std::uint32_t stream_id{0};
    std::uint32_t sequence{0};
    std::uint64_t payload_length{0};
    std::uint32_t payload_crc32{0};
};

enum class FrameError : std::uint8_t {
    kOk = 0,
    kTooShort,
    kBadMagic,
    kBadHeaderVersion,
    kBadHeaderLength,
    kUnknownMessageType,
    kUnknownFlags,
    kUnsupportedVersion,
    kPayloadTooLarge,
    kCrcMismatch,
};

std::array<std::uint8_t, kHeaderSize> encode_header(const FrameHeader& header);

// Rejects short buffers, wrong magic, unknown types or flags and oversized
// lengths before any payload is touched.
FrameError decode_header(const std::uint8_t* data, std::size_t size, FrameHeader& header);

std::size_t max_payload_for(MessageType type);

// Checks the same limits a receiver applies: payload size bound, CRC match and
// the declared framing class (control JSON versus binary chunk).
FrameError validate_payload(const FrameHeader& header, const std::uint8_t* payload,
                            std::size_t payload_size);

std::uint32_t crc32(const std::uint8_t* data, std::size_t size);

const char* to_string(FrameError error);

}  // namespace stsync::protocol