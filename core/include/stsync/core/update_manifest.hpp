#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace stsync::core {

enum class ReleaseChannel : std::uint8_t {
    kDev = 1,
    kAlpha = 2,
    kBeta = 3,
    kRc = 4,
    kRelease = 9,
};

struct ParsedVersion {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t patch = 0;
    ReleaseChannel channel = ReleaseChannel::kRelease;
    std::uint32_t date = 0;   // YYYYMMDD when present on pre-release versions, 0 otherwise
    std::uint32_t build = 1;  // Build counter (>= 1)
};

// Official ST-Sync Ed25519 public key used to verify signed update manifests
// published to the repository's `updates` branch.
inline constexpr std::array<std::uint8_t, 32> kOfficialUpdateManifestPublicKey = {
    0x8E, 0xDE, 0xBE, 0x6E, 0xEE, 0xE5, 0x9A, 0x75,
    0xB4, 0x4E, 0x03, 0x65, 0xFC, 0x0F, 0x47, 0x9D,
    0x29, 0xE5, 0xB4, 0x43, 0x0D, 0x3F, 0x63, 0xF0,
    0xC9, 0x2B, 0xDD, 0xE8, 0xFD, 0xCD, 0xAC, 0xE2,
};

// Verifies an RFC 8032 Ed25519 signature over `message` using a raw 64-byte signature
// and 32-byte public key (powered by Monocypher).
bool verify_ed25519(std::string_view message,
                    const std::array<std::uint8_t, 64>& signature,
                    const std::array<std::uint8_t, 32>& public_key = kOfficialUpdateManifestPublicKey);

// Decodes a Base64-encoded 64-byte Ed25519 signature (ignoring ASCII whitespace)
// and verifies it against `message` and `public_key`.
bool verify_ed25519_base64(std::string_view message,
                           std::string_view signature_base64,
                           const std::array<std::uint8_t, 32>& public_key = kOfficialUpdateManifestPublicKey);

// Parses an ST-Sync version string following version.properties rules:
//   MAJOR.MINOR.PATCH[-CHANNEL[.YYYYMMDD][.BUILD]]
// Optional leading 'v'/'V' is tolerated.
std::optional<ParsedVersion> parse_version(std::string_view text);

// Returns <0 if lhs < rhs, 0 if equal, >0 if lhs > rhs.
int compare_versions(const ParsedVersion& lhs, const ParsedVersion& rhs);

// Returns true iff both strings parse cleanly and candidate > current.
bool is_update_available(std::string_view current_version, std::string_view candidate_version);

}  // namespace stsync::core
