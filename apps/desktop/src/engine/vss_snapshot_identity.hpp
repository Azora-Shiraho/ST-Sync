#pragma once
#include <array>
#include <cstdint>
#include <string>
namespace stsync::desktop::detail {
using VssIdentifier = std::array<std::uint8_t, 16>;
// Observation/diagnostic data, never a capability for source access or deletion.
struct VssSnapshotExpectation {
    VssIdentifier snapshot{}, snapshot_set{}, provider{};
    std::wstring original_volume;
};
}
