#pragma once
#include "engine/vss_snapshot_identity.hpp"
#include <memory>
#include <string>
namespace stsync::desktop::snapshot {
class NativeRecoveryAdmission;class NativeCopyParent;class PinnedSourceOrigin;class OwnedVssCaptureNative;
enum class OwnedJournalError {None,Unsupported,Invalid,Revoked,Create,Metadata,Write,Flush,Close,Uncertain,Exception};
struct OwnedJournalStatus {OwnedJournalError error{OwnedJournalError::None};std::uint32_t native_error{};bool resources_drained{true};};
// Durable evidence only, NEVER recovered deletion/source authority. One-shot
// helper, same owner thread. No caller filename/path/IDs/backend accepted.
class NativeOwnedJournal final {
public:
    // Origin, parent and admission must outlive this object; pins an independent parent
    // handle and verifies actual outside-source identity before native creation.
    static std::unique_ptr<NativeOwnedJournal> prepare(PinnedSourceOrigin&,const NativeCopyParent&,NativeRecoveryAdmission&,OwnedJournalStatus&);
    ~NativeOwnedJournal();
    NativeOwnedJournal(const NativeOwnedJournal&)=delete;
    NativeOwnedJournal& operator=(const NativeOwnedJournal&)=delete;
    bool close(OwnedJournalStatus&) noexcept;
    bool ready_for_owner() noexcept;
    bool resources_drained() const noexcept;
    const std::u16string& leaf_name() const noexcept;
private:
    struct Impl;explicit NativeOwnedJournal(std::unique_ptr<Impl>);
    bool begin(const detail::VssSnapshotExpectation&);
    bool record_confirmed_absent();
    std::unique_ptr<Impl> impl_;
    friend class OwnedVssCaptureNative;
};
}
