#pragma once
#include "runtime/windows_private_pipe.hpp"
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <optional>
#include "runtime/source_directory_identity.hpp"
#include "runtime/copy_detail/capture_job_codec.hpp"
#include "runtime/helper_recovery_custody.hpp"
#include "engine/vss_snapshot_identity.hpp"

namespace stsync::desktop {
inline constexpr auto kSnapshotCopyBudget=std::chrono::minutes(30);
bool snapshot_point_matches_source(std::string_view,const snapshot::SourceDirectoryIdentity&);

// Denial-only freshness checks over an already mutually authenticated pipe.
// A positive reply is NOT source/writer authority, a lease, or a cleanup receipt.
// One owner thread; no overlapping calls. The fixed deadline cannot be renewed.
class HelperCaptureChannel final {
public:
    enum class Side { Controller, Helper };
    HelperCaptureChannel(std::unique_ptr<WindowsPrivatePipe>, Side,
        std::string binding_sha256, std::chrono::steady_clock::time_point deadline,
        bool pull_recovery_handles = false);
    ~HelperCaptureChannel();
    HelperCaptureChannel(const HelperCaptureChannel&) = delete;
    HelperCaptureChannel& operator=(const HelperCaptureChannel&) = delete;
    // Helper side: invoke at each native operation boundary, including finish.
    bool check();
    // Controller side: the callback must check the actual held job on its owner
    // thread. It is called before receive, after receive and after send.
    bool serve_check(const std::function<bool()>& still_current);
    // Identity travels only over this same authenticated, sequenced job pipe.
    // It identifies the controller-held object, not browser/writer qualification.
    std::optional<snapshot::SourceDirectoryIdentity> request_source_identity();
    bool serve_source_identity(const snapshot::SourceDirectoryIdentity&,
        const std::function<bool()>& still_current);
    std::unique_ptr<ReceivedRecoveryCustody> request_recovery_custody();
    // One bounded historical-resource block, NOT completion or publication proof.
    // Helper waits for ACK; controller ACKs only after accept has staged bytes.
    // accept receives a borrowed view valid only during that callback.
    // Failure after accept can leave staged bytes: caller must discard its entire
    // incomplete transaction. No overlapping/reentrant channel calls permitted.
    bool send_resource_block(std::string_view payload);
    bool receive_resource_block(const std::function<bool(std::string_view)>& accept,
        const std::function<bool()>& still_current);
    std::optional<CaptureJob> request_capture_job();
    bool serve_capture_job(const CaptureJob&,const std::function<bool()>& still_current);
    bool serve_capture_step(const std::function<bool(std::string_view)>& accept,
        const std::function<bool()>& still_current,
        const std::function<bool(std::string_view)>& snapshot_point = {});
    // Called only by the dedicated native helper after actual VSS inspect.
    // ACK is a phase transition, not completion or publication authority.
    bool announce_snapshot_point(const detail::VssSnapshotExpectation&,const snapshot::SourceDirectoryIdentity&);
    std::chrono::steady_clock::time_point copy_deadline() const noexcept {
        return deadline_+kSnapshotCopyBudget-std::chrono::seconds(30);
    }
    // Fixed numeric failure only; no completion, resource or publication authority.
    bool report_capture_failure(std::uint32_t stage,std::uint32_t hresult,
        std::uint32_t file_error,std::uint32_t native_error);
    const std::string& capture_failure() const noexcept { return failure_detail_; }
    void revoke() noexcept;
private:
    bool serve_recovery_custody(const std::function<std::optional<snapshot::copy_detail::RecoveryCustodyWire>()>&,
        const std::function<bool()>&);
    std::string recovery_frame() const;
    std::string resource_frame_prefix(bool acknowledgement) const;
    friend class OwnedHelperProcess;
    std::string job_frame() const;
    std::string snapshot_point_frame(bool acknowledgement) const;
    std::string failure_frame() const;
    std::string failure_detail_;
    bool point_attempted_ = false;
    const std::shared_ptr<std::atomic_bool> copy_phase_ = std::make_shared<std::atomic_bool>(false);
    bool job_attempted_ = false;
    bool recovery_attempted_ = false;
    bool current() const noexcept;
    std::uint32_t remaining() const noexcept;
    std::string frame(bool response) const;
    std::string identity_frame() const;
    std::unique_ptr<WindowsPrivatePipe> pipe_;
    const Side side_;
    const bool pull_recovery_handles_;
    const std::string binding_;
    const std::chrono::steady_clock::time_point deadline_;
    std::uint64_t sequence_ = 1;
    bool revoked_ = false;
    const std::shared_ptr<std::atomic_bool> recovery_revoked_ = std::make_shared<std::atomic_bool>(false);
};
}
