#pragma once
#include "pinned_source_origin.hpp"
#include "native_recovery_admission.hpp"
#include "copy_detail/tree_resource_stream.hpp"
namespace stsync::desktop::snapshot {
struct SelectedCaptureResult {
    SnapshotTransactionResult transaction;
    SnapshotFileStatus status;
    std::u16string journal_leaf;
    // Indexed exactly as the preselected list. No manifest/tree completeness or
    // publication qualification is implied by these private resource payloads.
    std::vector<SnapshotFileCopyResult> files;
    bool transaction_invoked{},completed{},resources_drained{true};
    // Present only after complete-tree mode finishes native capture and cleanup.
    std::vector<SnapshotTreeEntry> tree;
    bool complete_tree{};
};
// Dedicated initialized MTA helper only. Expected identity MUST originate from
// the actual held directory through authenticated private IPC, not parsed from
// an untrusted job. Neither that identity nor a true callback grants writer or
// browser/source publication authority. Uses exactly one fixed deadline/cancel.
//
// Journal is created relative to this same actual protected parent, with a
// random name and actual origin source-exclusion checks. No journal path input.
// Parent and its live admission must outlive the call and any retained resources. No native view/source reader escapes. No fake backend
// injection. At most 256 explicit files and origin's aggregate 64MiB limit.
SelectedCaptureResult capture_owned_selected_files(
    const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const std::vector<std::vector<std::u16string>>& selected_files,
    const NativeCopyParent& private_parent, NativeRecoveryAdmission& admission,
    std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point fixed_deadline,CaptureStillCurrent still_current);
// Enumerates and recopies the whole bounded source within one borrowed VSS view,
// then re-enumerates before native cleanup. No exclusion or truncated success.
// This is resource completeness only, not application consistency/publication.
SelectedCaptureResult capture_owned_tree(
    const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const NativeCopyParent& private_parent, NativeRecoveryAdmission& admission,
    std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point fixed_deadline,CaptureStillCurrent still_current);
// Sends historical resource records serially while the owned snapshot remains
// live. At most one leaf is retained. No T is sent until native cleanup succeeds.
// Existing explicit origin budgets and fixed deadline still apply; not unlimited.
SelectedCaptureResult capture_owned_tree_stream(
    const std::filesystem::path&,const SourceDirectoryIdentity&,
    const NativeCopyParent&,NativeRecoveryAdmission&,std::shared_ptr<const std::atomic_bool>,
    std::chrono::steady_clock::time_point,CaptureStillCurrent,const copy_detail::ResourceEmit&,SnapshotCaptureBudget budget={},OwnedSnapshotPoint snapshot_point={});

}
