#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace stsync::core {

// Self-contained SHA-256 (FIPS 180-4).
//
// The shared core must stay free of Qt, OpenSSL and platform libraries because
// the desktop application and the Android application link the same sources.
// File scanning, transfer verification and consensus all need the same digest,
// so the algorithm lives here instead of in a platform backend.
class Sha256 {
public:
    static constexpr std::size_t kDigestBytes = 32;
    static constexpr std::size_t kBlockBytes = 64;

    Sha256();

    void update(const void* data, std::size_t size);
    void update(std::string_view data);

    // Finishes the digest. Call reset() before starting another one.
    std::array<std::uint8_t, kDigestBytes> finish();
    void reset();

    std::uint64_t total_bytes() const { return total_; }

private:
    void transform(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, kBlockBytes> buffer_{};
    std::size_t buffered_{0};
    std::uint64_t total_{0};
};

// Lowercase hexadecimal form of a digest, matching the wire representation.
std::string to_lower_hex(const std::array<std::uint8_t, Sha256::kDigestBytes>& bytes);

std::string sha256_hex(std::string_view bytes);
std::string sha256_hex(const void* data, std::size_t size);

}  // namespace stsync::core