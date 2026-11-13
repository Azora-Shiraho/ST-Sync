#pragma once
#include "runtime/copy_detail/recovery_custody_wire.hpp"
#include <memory>
#include <atomic>
#include <chrono>
namespace stsync::desktop {
class HelperCaptureChannel;
namespace snapshot { class NativeRecoveryAdmission; }
// A validated custody receipt with one private admission handoff. No public raw
// handles, source reader, VSS, release receipt, path, or publication interface.
class ReceivedRecoveryCustody final {
public:
    ~ReceivedRecoveryCustody();
    ReceivedRecoveryCustody(const ReceivedRecoveryCustody&)=delete;
    ReceivedRecoveryCustody& operator=(const ReceivedRecoveryCustody&)=delete;
    bool current() noexcept;
private:
    struct Impl;
    explicit ReceivedRecoveryCustody(std::unique_ptr<Impl>);
    static std::unique_ptr<ReceivedRecoveryCustody> accept(const snapshot::copy_detail::RecoveryCustodyWire&,
        std::shared_ptr<const std::atomic_bool>, std::chrono::steady_clock::time_point,
        std::shared_ptr<const std::atomic_bool>,std::chrono::steady_clock::time_point);
    bool take_for_admission(void*&, void*&) noexcept;
    bool session_current() noexcept;
    friend class snapshot::NativeRecoveryAdmission;
    std::unique_ptr<Impl> impl_;
    friend class HelperCaptureChannel;
};
namespace detail {
// Observation only. Numeric results are never native custody. Called by the
// owned controller before duplication and by the authenticated helper receiver.
bool observe_recovery_handles(void* directory,void* lock,snapshot::copy_detail::RecoveryCustodyWire&) noexcept;
}
}
