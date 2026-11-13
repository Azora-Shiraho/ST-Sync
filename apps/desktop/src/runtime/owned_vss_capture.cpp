#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Owned VSS capture must be built only in a dedicated one-shot helper."
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "owned_vss_capture.hpp"
#include "native_owned_journal.hpp"
#include "capture_revocation.hpp"
#include "engine/vss_snapshot_inspection.hpp"
#include "engine/vss_intent_journal.hpp"
#ifdef _WIN32
#include <vsserror.h>
#include <cstring>
#include <iterator>
#endif

namespace stsync::desktop::snapshot {
#ifdef _WIN32
namespace {
using namespace detail;
constexpr GUID system_provider{0xb5946137, 0x7b9f, 0x4925, {0xaf,0x80,0x51,0xab,0xd6,0x0b,0x20,0xd5}};
std::uint32_t raw(HRESULT value) { return static_cast<std::uint32_t>(value); }
VssIdentifier bytes(const GUID& value) {
    VssIdentifier result{};
    static_assert(sizeof(value) == sizeof(result));
    std::memcpy(result.data(), &value, sizeof(value));
    return result;
}
// One process-local record, never deserialized or accepted as deletion authority.
// No destructor releases these references; unknown in-flight state remains held.
// Unresolved durable intent remains on disk as diagnostic evidence. Neither
// this process-local record nor a deserialized intent grants restart authority.
struct QuarantinedResources {
    IVssBackupComponents* components{};
    IVssAsync* async{};
    GUID set{}, snapshot{};
    wchar_t volume[64]{};
};
QuarantinedResources quarantine;
} // namespace
class OwnedVssCaptureNative final : public SnapshotTransactionBackend {
public:
    OwnedVssCaptureNative(const std::wstring& volume, const std::atomic_bool& cancelled,
                     std::chrono::steady_clock::time_point deadline, CaptureStillCurrent still_current, OwnedSnapshotCapture capture, const std::filesystem::path& journal, NativeOwnedJournal* owned_journal, OwnedSnapshotPoint point)
        : volume_(volume), capture_(std::move(capture)), journal_path_(journal), owned_journal_(owned_journal), revocation_(cancelled, deadline, std::move(still_current)), point_(std::move(point)) {}
    ~OwnedVssCaptureNative() override {
        // Intentional bounded quarantine in the isolated one-shot helper only.
        // Never claim that abandoning an unknown operation cleaned its resources.
        if (!retained_) release_components();
    }
    std::uint32_t initialize() override {
        if ((owned_journal_ ? !owned_journal_->ready_for_owner() : !journal_path_.is_absolute()) || !capture_ || stop_reason()) return raw(E_INVALIDARG);
        VssSnapshotExpectation e;
        e.snapshot[0] = 1; e.snapshot_set[0] = 1; e.provider = bytes(system_provider);
        e.original_volume = volume_;
        if (validate_vss_snapshot_metadata(e, {}).error == VssSnapshotInspectionError::InvalidExpectation)
            return raw(E_INVALIDARG);
        if (GetDriveTypeW(volume_.c_str()) != DRIVE_FIXED) return raw(E_NOTIMPL);
        wchar_t filesystem[16]{};
        if (!GetVolumeInformationW(volume_.c_str(), nullptr, 0, nullptr, nullptr, nullptr,
                                   filesystem, static_cast<DWORD>(std::size(filesystem))))
            return raw(HRESULT_FROM_WIN32(GetLastError()));
        if (std::wstring(filesystem) != L"NTFS") return raw(E_NOTIMPL);
        APTTYPE apartment{}; APTTYPEQUALIFIER qualifier{};
        const auto apartment_result = CoGetApartmentType(&apartment, &qualifier);
        if (apartment_result != S_OK) return raw(apartment_result);
        if (apartment != APTTYPE_MTA) return raw(RPC_E_CHANGED_MODE);
        IVssBackupComponents* created = nullptr;
        auto hr = CreateVssBackupComponents(&created);
        if (hr != S_OK) return raw(hr); // Failed-call output is not valid.
        if (!created) return raw(E_UNEXPECTED);
        components_ = created;
        hr = components_->InitializeForBackup();
        if (hr != S_OK) return raw(hr);
        hr = components_->SetContext(VSS_CTX_FILE_SHARE_BACKUP);
        if (hr != S_OK) return raw(hr);
        BOOL supported = FALSE;
        hr = components_->IsVolumeSupported(system_provider, const_cast<wchar_t*>(volume_.c_str()), &supported);
        if (hr != S_OK) return raw(hr);
        return supported ? raw(S_OK) : raw(E_NOTIMPL);
    }
    std::uint32_t start_set() override {
        if (stop_reason()) return raw(E_ABORT);
        GUID value{};
        const auto hr = components_->StartSnapshotSet(&value);
        if (hr != S_OK) return raw(hr);
        if (IsEqualGUID(value, GUID{})) return raw(E_UNEXPECTED);
        set_ = value;
        return 0;
    }
    std::uint32_t add_volume() override {
        if (stop_reason()) return raw(E_ABORT);
        GUID value{};
        const auto hr = components_->AddToSnapshotSet(const_cast<wchar_t*>(volume_.c_str()), system_provider, &value);
        if (hr != S_OK) return raw(hr);
        if (IsEqualGUID(value, GUID{})) return raw(E_UNEXPECTED);
        snapshot_ = value;
        return 0;
    }
    std::uint32_t begin_create() override {
        if (stop_reason()) return raw(E_ABORT);
        // Durable intent precedes the only snapshot-creation call. Unknown
        // creation or copy I/O leaves this record unresolved across process exit.
        const VssSnapshotExpectation ids{bytes(snapshot_), bytes(set_), bytes(system_provider), volume_};
        if (!(owned_journal_ ? owned_journal_->begin(ids) : journal_.begin(journal_path_, ids)))
            return raw(E_FAIL);
        journal_started_ = true;
        IVssAsync* value = nullptr;
        const auto hr = components_->DoSnapshotSet(&value);
        if (hr != S_OK) return raw(hr);
        if (!value) return raw(E_UNEXPECTED);
        async_ = value;
        return 0;
    }
    std::uint32_t cancel() override { return raw(async_->Cancel()); }
    std::uint32_t query(std::optional<std::uint32_t>& output) override {
        HRESULT value = static_cast<HRESULT>(0x7fffffffU);
        const auto hr = async_->QueryStatus(&value, nullptr);
        output.reset();
        if (hr == S_OK && value != static_cast<HRESULT>(0x7fffffffU)) output = raw(value);
        return raw(hr);
    }
    void release_drained_async() override {
        if (async_) { async_->Release(); async_ = nullptr; }
    }
    VssPropertyObservation inspect() override {
        VssSnapshotExpectation expected{bytes(snapshot_), bytes(set_), bytes(system_provider), volume_};
        const auto result = inspect_native_vss_snapshot(*components_, expected);
        if (result.error == VssSnapshotInspectionError::None) return VssPropertyObservation::Matches;
        if (result.error == VssSnapshotInspectionError::QueryFailed &&
            result.native_hresult == raw(VSS_E_OBJECT_NOT_FOUND)) return VssPropertyObservation::Absent;
        if (result.error == VssSnapshotInspectionError::QueryFailed) return VssPropertyObservation::Unknown;
        return VssPropertyObservation::Rejected;
    }
    SnapshotCaptureOutcome capture_verified_snapshot() override {
        if (!capture_ || stop_reason()) return {raw(E_ABORT), true};
        const VssSnapshotExpectation expected{bytes(snapshot_), bytes(set_), bytes(system_provider), volume_};
        const auto checked = inspect_native_vss_snapshot(*components_, expected);
        if (checked.error != VssSnapshotInspectionError::None || !checked.metadata)
            return {raw(E_UNEXPECTED), true};
        // DoSnapshotSet has drained and this exact snapshot owner was inspected.
        // The original source-phase gate must still be live until authenticated ACK.
        if(point_ && (stop_reason() || !point_(expected) || stop_reason()))
            return {raw(E_ABORT), true};
        BorrowedOwnedSnapshot lease(expected, checked.metadata->device_object, [this] {
            if (stop_reason()) return false;
            if (inspect() != VssPropertyObservation::Matches) snapshot_invalid_ = true;
            return !snapshot_invalid_;
        });
        auto result = capture_(lease);
        // A successful callback cannot conceal lease loss during copy. Unknown
        // source I/O remains unknown even when the binding has also revoked.
        if (!lease.current()) { result.hresult = raw(E_ABORT); }
        return result;
    }
    std::uint32_t abort_backup() override { return raw(components_->AbortBackup()); }
    std::uint32_t delete_owned_snapshot() override {
        // Recheck after AbortBackup and immediately before the narrow delete.
        const auto current = inspect();
        if (current == VssPropertyObservation::Absent) return 0;
        if (current != VssPropertyObservation::Matches) return raw(E_UNEXPECTED);
        LONG deleted = 0;
        GUID not_deleted{};
        const auto hr = components_->DeleteSnapshots(snapshot_, VSS_OBJECT_SNAPSHOT, FALSE,
                                                      &deleted, &not_deleted);
        if (hr != S_OK) return raw(hr);
        if (deleted != 1 || !IsEqualGUID(not_deleted, GUID{})) return raw(E_UNEXPECTED);
        return 0;
    }
    void release_components() override {
        if (components_) { components_->Release(); components_ = nullptr; }
    }
    void retain_uncertain_resources() override {
        if (retained_) return;
        retained_ = true;
        quarantine.components = components_; components_ = nullptr;
        quarantine.async = async_; async_ = nullptr;
        quarantine.set = set_; quarantine.snapshot = snapshot_;
        const auto count = volume_.size() < 63 ? volume_.size() : std::size_t{63};
        for (std::size_t i = 0; i != count; ++i) quarantine.volume[i] = volume_[i];
        quarantine.volume[count] = 0;
    }
    std::optional<VssAsyncStopRequest> stop_reason() override {
        if (snapshot_invalid_) return VssAsyncStopRequest::UserCancelled;
        return revocation_.stop_reason();
    }
    void wait_before_poll() override { Sleep(25); }
    bool finish_journal() { return !journal_started_ || (owned_journal_ ? owned_journal_->record_confirmed_absent() : journal_.record_confirmed_absent()); }
private:
    const std::wstring volume_;
    IVssBackupComponents* components_{};
    IVssAsync* async_{};
    GUID set_{}, snapshot_{};
    bool retained_{};
    OwnedSnapshotCapture capture_;
    const std::filesystem::path journal_path_;
    NativeOwnedJournal* owned_journal_{};
    VssIntentJournal journal_;
    bool journal_started_{};
    CaptureRevocation revocation_;
    bool snapshot_invalid_{};
    OwnedSnapshotPoint point_;
};
#endif
static SnapshotTransactionResult run_owned_vss_capture_impl(
    const std::wstring& volume_guid_root, const std::atomic_bool& cancelled,
    std::chrono::steady_clock::time_point deadline, CaptureStillCurrent still_current, OwnedSnapshotCapture capture, const std::filesystem::path& intent_journal, NativeOwnedJournal* owned_journal,OwnedSnapshotPoint point) {
#ifdef _WIN32
    static std::atomic_bool used{};
    if (used.exchange(true)) {
        SnapshotTransactionResult result;
        result.stage = VssRequesterStage::Done;
        result.failed_stage = VssRequesterStage::Initialize;
        result.hresult = raw(E_UNEXPECTED);
        return result;
    }
    OwnedVssCaptureNative backend(volume_guid_root, cancelled, deadline, std::move(still_current), std::move(capture), intent_journal, owned_journal,std::move(point));
    try {
        auto result = run_snapshot_transaction(backend);
        if (result.cleanup_confirmed && !backend.finish_journal()) {
            // Native deletion is known, but durable accounting is unresolved.
            // Do not report a fully completed diagnostic or usable capture.
            result.cleanup_confirmed = false;
            result.retained_for_reconciliation = true;
            result.failed_stage = VssRequesterStage::ConfirmAbsent;
            result.hresult = raw(E_FAIL);
        }
        return result;
    }
    catch (...) {
        // No exception may cause destructor cleanup while native state is
        // unknown. The helper reports uncertainty, retains, and is not reused.
        backend.retain_uncertain_resources();
        SnapshotTransactionResult result;
        result.stage = VssRequesterStage::Retained;
        result.failed_stage = VssRequesterStage::Initial;
        result.hresult = raw(E_UNEXPECTED);
        result.retained_for_reconciliation = true;
        return result;
    }
#else
    (void)still_current; (void)volume_guid_root; (void)cancelled; (void)deadline; (void)capture; (void)intent_journal; (void)owned_journal;(void)point;
    SnapshotTransactionResult result;
    result.stage = VssRequesterStage::Done;
    result.failed_stage = VssRequesterStage::Initialize;
    result.hresult = 0x80004001U; // E_NOTIMPL; no filesystem or native side effect.
    return result;
#endif
}
SnapshotTransactionResult run_owned_vss_capture(
    const std::wstring& volume,const std::atomic_bool& cancelled,std::chrono::steady_clock::time_point deadline,
    CaptureStillCurrent current,OwnedSnapshotCapture capture,const std::filesystem::path& journal) {
    return run_owned_vss_capture_impl(volume,cancelled,deadline,std::move(current),std::move(capture),journal,nullptr,{});
}
SnapshotTransactionResult run_owned_vss_capture(
    const std::wstring& volume,const std::atomic_bool& cancelled,std::chrono::steady_clock::time_point deadline,
    CaptureStillCurrent current,OwnedSnapshotCapture capture,NativeOwnedJournal& journal,OwnedSnapshotPoint point) {
    return run_owned_vss_capture_impl(volume,cancelled,deadline,std::move(current),std::move(capture),{},&journal,std::move(point));
}
} // namespace stsync::desktop::snapshot
