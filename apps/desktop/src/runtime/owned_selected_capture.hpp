#pragma once
#include "pinned_source_origin.hpp"
namespace stsync::desktop::snapshot {
struct SelectedCaptureResult {
    SnapshotTransactionResult transaction;
    SnapshotFileStatus status;
    // Indexed exactly as the preselected list. No manifest/tree completeness or
    // publication qualification is implied by these private resource payloads.
    std::vector<SnapshotFileCopyResult> files;
    bool transaction_invoked{},completed{},resources_drained{true};
};
// Dedicated initialized MTA helper only. Expected identity MUST originate from
// the actual held directory through authenticated private IPC, not parsed from
// an untrusted job. Neither that identity nor a true callback grants writer or
// browser/source publication authority. Uses exactly one fixed deadline/cancel.
//
// Journal precondition: caller owns a protected parent outside source, and the
// path names a fresh journal in it. Existing journal API does NOT prove parent
// identity/ACL or handle-relative binding; this remains an integration gap.
// Parent must outlive call. No native view/source reader escapes. No fake backend
// injection. At most 256 explicit files and origin's aggregate 64MiB limit.
SelectedCaptureResult capture_owned_selected_files(
    const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const std::vector<std::vector<std::u16string>>& selected_files,
    const NativeCopyParent& private_parent,const std::filesystem::path& journal,
    std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point fixed_deadline,CaptureStillCurrent still_current);
}
