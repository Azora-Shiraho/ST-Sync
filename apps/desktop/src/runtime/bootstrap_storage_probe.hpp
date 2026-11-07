#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace stsync::desktop::detail {

inline constexpr std::uint64_t kBootstrapSpaceReserve = 64ull * 1024 * 1024;

inline bool bootstrap_snapshot_space_sufficient(std::int64_t available, std::uint64_t requested) {
    return available >= 0 && requested <= static_cast<std::uint64_t>(available) &&
        static_cast<std::uint64_t>(available) - requested >= kBootstrapSpaceReserve;
}

inline bool bootstrap_storage_resolve_boundary(std::string_view stage) {
    // Only repeated scan checkpoints can reuse volume resolution. Unknown and
    // post-scan phases fail conservatively into a fresh path resolution.
    return stage != "payload" && stage != "file_metadata" &&
        stage != "directory_metadata" && stage != "exclusion_metadata";
}

// Cache volume resolution, never free-space observations or admission results.
// Storage follows QStorageInfo's interface; injected calls allow deterministic
// tests without Qt or changing the machine's real disk/mount configuration.
// One worker owns this object for one job. This is not an OS disk reservation.
template<class Storage>
class BootstrapStorageProbe {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint64_t kMaxChecks = 64;
    static constexpr std::uint64_t kMaxRequestedBytes = 64ull * 1024 * 1024;
    static constexpr auto kMaxAge = std::chrono::milliseconds(250);

    template<class Create, class Refresh, class Cancelled>
    bool check(std::uint64_t requested, bool force_resolution, Create create,
               Refresh refresh, Cancelled cancelled, Clock::time_point now = Clock::now()) {
        if (m_failed || cancelled()) return fail();
        const bool resolve = !m_storage || force_resolution || m_checks >= kMaxChecks ||
            now < m_resolved_at || now - m_resolved_at >= kMaxAge ||
            requested >= kMaxRequestedBytes || m_requested >= kMaxRequestedBytes - requested;
        if (resolve) {
            // A failed or changed-volume candidate must never fall back to the
            // old object. Cancellation during an OS query also denies admission.
            auto candidate = create();
            if (cancelled()) return fail();
            refresh(candidate);
            if (cancelled() || !usable(candidate)) return fail();
            if (!same_volume(candidate)) return fail();
            m_storage = std::move(candidate);
            m_resolved_at = now;
            m_checks = 0;
            m_requested = 0;
        } else {
            refresh(*m_storage);
            if (cancelled() || !usable(*m_storage) || !same_volume(*m_storage)) return fail();
        }
        m_available = m_storage->bytesAvailable();
        if (!bootstrap_snapshot_space_sufficient(m_available, requested)) return fail();
        if (!m_identity) m_identity = Identity{m_storage->rootPath(), m_storage->device(), m_storage->subvolume()};
        ++m_checks;
        // This only bounds re-resolution frequency. Repeated outstanding-byte
        // checks are not treated as allocations, and deleted bytes are not credited.
        m_requested = requested >= kMaxRequestedBytes - m_requested
            ? kMaxRequestedBytes : m_requested + requested;
        return true;
    }

    std::int64_t bytes_available() const { return m_available; }

private:
    struct Identity {
        std::decay_t<decltype(std::declval<const Storage&>().rootPath())> root;
        std::decay_t<decltype(std::declval<const Storage&>().device())> device;
        std::decay_t<decltype(std::declval<const Storage&>().subvolume())> subvolume;
    };
    bool same_volume(const Storage& storage) const {
        return !m_identity || (storage.rootPath() == m_identity->root &&
            storage.device() == m_identity->device && storage.subvolume() == m_identity->subvolume);
    }
    static bool usable(const Storage& storage) {
        return storage.isValid() && storage.isReady() && !storage.isReadOnly() &&
            storage.bytesAvailable() >= 0;
    }
    bool fail() { m_failed = true; m_available = -1; return false; }

    std::optional<Storage> m_storage;
    std::optional<Identity> m_identity;
    Clock::time_point m_resolved_at{};
    std::uint64_t m_checks{0}, m_requested{0};
    std::int64_t m_available{-1};
    bool m_failed{false};
};

} // namespace stsync::desktop::detail
