#pragma once
#include <cstdint>
#include <atomic>
#include <chrono>
#include <memory>
namespace stsync::desktop { class ReceivedRecoveryCustody; }
namespace stsync::desktop::snapshot {
class NativeCopyParent;
enum class RecoveryAdmissionError { None, Unsupported, Busy, Parent, Lock, Enumeration, Record, Revoked, Close, Uncertain, Exception };
struct RecoveryAdmissionStatus {
    RecoveryAdmissionError error{RecoveryAdmissionError::None};
    std::uint32_t native_error{};
    bool resources_drained{true};
};
// Cooperative exclusion on the exact protected parent, not source authority.
// Only one acquire attempt per helper. No path, raw handle or synthetic IDs.
// The parent must outlive the guard. The guard must outlive its journal/copies.
class NativeRecoveryAdmission final {
public:
    static std::unique_ptr<NativeRecoveryAdmission> acquire(const NativeCopyParent&,std::shared_ptr<const std::atomic_bool>,std::chrono::steady_clock::time_point,RecoveryAdmissionStatus&);
    // Consumes only an authenticated receipt, retaining its original revocation/deadline.
    // The independently pinned parent must name the identical native directory.
    static std::unique_ptr<NativeRecoveryAdmission> consume(std::unique_ptr<ReceivedRecoveryCustody>,
        const NativeCopyParent&, std::shared_ptr<const std::atomic_bool>, std::chrono::steady_clock::time_point, RecoveryAdmissionStatus&);
    ~NativeRecoveryAdmission();
    NativeRecoveryAdmission(const NativeRecoveryAdmission&)=delete;
    NativeRecoveryAdmission& operator=(const NativeRecoveryAdmission&)=delete;
    bool current(const NativeCopyParent&) noexcept;
    bool close(RecoveryAdmissionStatus&) noexcept;
    bool resources_drained() const noexcept;
private:
    bool begin_capture(const NativeCopyParent&) noexcept;
    void finish_capture(bool drained) noexcept;
    friend class SelectedCaptureAdmission;
    struct Impl;
    explicit NativeRecoveryAdmission(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}
