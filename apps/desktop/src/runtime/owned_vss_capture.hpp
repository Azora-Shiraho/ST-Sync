#pragma once
#include "owned_snapshot_driver.hpp"
#include "engine/vss_snapshot_identity.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>

namespace stsync::desktop::snapshot {
class OwnedVssCaptureNative;
class NativeOwnedJournal;
// Borrowed only during capture on the COM owner thread. This identifies an
// owned disk snapshot, NOT a browser/source/writer/publication qualification.
// Never retain this view/reference or start asynchronous I/O from its callback.
class BorrowedOwnedSnapshot final {
public:
    BorrowedOwnedSnapshot(const BorrowedOwnedSnapshot&) = delete;
    BorrowedOwnedSnapshot& operator=(const BorrowedOwnedSnapshot&) = delete;
    const detail::VssSnapshotExpectation& identity() const { return identity_; }
    const std::wstring& device_object() const { return device_; }
    bool current() const noexcept {
        try { return current_ && current_(); } catch (...) { return false; }
    }
private:
    BorrowedOwnedSnapshot(detail::VssSnapshotExpectation identity, std::wstring device,
        std::function<bool()> current)
        : identity_(std::move(identity)), device_(std::move(device)), current_(std::move(current)) {}
    const detail::VssSnapshotExpectation identity_;
    const std::wstring device_;
    const std::function<bool()> current_;
    friend class OwnedVssCaptureNative;
class NativeOwnedJournal;
};
using OwnedSnapshotCapture = std::function<SnapshotCaptureOutcome(const BorrowedOwnedSnapshot&)>;
using CaptureStillCurrent = std::function<bool()>;
// Invoked only after native create completion and exact owned metadata inspection,
// before any snapshot copy. Acknowledges an authenticated lifecycle transition;
// it does not grant deletion or publication authority.
using OwnedSnapshotPoint = std::function<bool(const detail::VssSnapshotExpectation&)>;
// Resource helper only: compile implementation with STSYNC_OWNED_VSS_HELPER_BUILD.
// Exactly one invocation per Windows process, including invalid attempts.
// Requires an already initialized dedicated MTA helper; never alters privileges,
// COM security or machine settings. Do not embed this in the long-lived GUI.
//
// The caller binds volume, journal, callbacks, cancellation and fixed deadline
// to its real held job. still_current is consulted before native mutations,
// during async polling and before/after capture. False/throw is irrevocable.
// Deadline/cancel requests native cancellation but cannot abandon unknown COM
// or copy I/O; helper retirement must not be represented as confirmed cleanup.
// Capture MUST finish its source I/O synchronously and report drain explicitly.
// Unknown drain retains requester resources and leaves journal incomplete.
// No callback/JSON/journal supplies deletion IDs: only this invocation's actual
// StartSnapshotSet/AddToSnapshotSet return values can authorize narrow deletion.
// Missing callbacks/invalid inputs fail without native side effects.
SnapshotTransactionResult run_owned_vss_capture(
    const std::wstring& volume_guid_root, const std::atomic_bool& cancelled,
    std::chrono::steady_clock::time_point deadline, CaptureStillCurrent still_current,
    OwnedSnapshotCapture capture, const std::filesystem::path& intent_journal);
// Preferred resource overload: protected parent-relative native journal,
// prepared against the same actual bound origin; no journal pathname input.
SnapshotTransactionResult run_owned_vss_capture(
    const std::wstring& volume_guid_root, const std::atomic_bool& cancelled,
    std::chrono::steady_clock::time_point deadline, CaptureStillCurrent still_current,
    OwnedSnapshotCapture capture, NativeOwnedJournal& journal, OwnedSnapshotPoint snapshot_point = {});
}
