#pragma once

// Process-local, opt-in verification policy. Enabled before window creation;
// ordinary launches retain all existing behavior. Never changes OS settings.
#include <atomic>
#include <cstdint>

namespace stsync::desktop::verification {
inline std::atomic_bool offline{false};
inline std::atomic<std::uint64_t> denied_network{0};
inline std::atomic<std::uint64_t> denied_process{0};
inline void enable_offline() { offline.store(true); }
inline bool is_offline() { return offline.load(); }
inline bool network_allowed() {
    if (!is_offline()) return true;
    ++denied_network;
    return false;
}
inline bool process_allowed() {
    if (!is_offline()) return true;
    ++denied_process;
    return false;
}
}  // namespace stsync::desktop::verification
