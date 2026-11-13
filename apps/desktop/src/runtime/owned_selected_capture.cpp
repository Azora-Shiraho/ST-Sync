#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Selected capture is restricted to the dedicated snapshot helper."
#endif
#include "owned_selected_capture.hpp"
#include "captured_tree_export.hpp"
#include "native_owned_journal.hpp"
#include "copy_detail/snapshot_path.hpp"
#include "copy_detail/selected_capture_batch.hpp"
#include <utility>
namespace stsync::desktop::snapshot {
// Defined only in the composition implementation. No public caller may assert
// that a capture drained or unlock an in-flight native capture.
class SelectedCaptureAdmission final {
    NativeRecoveryAdmission& admission_;
    const copy_detail::StickyDrain& drain_;
    bool active_;
public:
    SelectedCaptureAdmission(NativeRecoveryAdmission& admission,const NativeCopyParent& parent,const copy_detail::StickyDrain& drain)
        :admission_(admission),drain_(drain),active_(admission.begin_capture(parent)){}
    ~SelectedCaptureAdmission(){if(active_)admission_.finish_capture(drain_.drained());}
    bool active()const noexcept{return active_;}
    SelectedCaptureAdmission(const SelectedCaptureAdmission&)=delete;
    SelectedCaptureAdmission& operator=(const SelectedCaptureAdmission&)=delete;
};
static SelectedCaptureResult capture_owned_files(
    const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const std::vector<std::vector<std::u16string>>& selected,
    const NativeCopyParent& parent,NativeRecoveryAdmission& admission,
    std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point deadline,CaptureStillCurrent still_current,bool whole_tree,const copy_detail::ResourceEmit& emit={},SnapshotCaptureBudget budget={},OwnedSnapshotPoint snapshot_point={}) {
    SelectedCaptureResult result;copy_detail::StickyDrain drain;
    std::unique_ptr<copy_detail::TreeResourceWriter> stream;
    const auto final_current=still_current;
    if(emit)stream=std::make_unique<copy_detail::TreeResourceWriter>(emit);
    SelectedCaptureAdmission admitted(admission,parent,drain);
    if(!admitted.active()) {
        drain.observe(admission.resources_drained());
        result.resources_drained=drain.drained();
        result.status.error=SnapshotFileError::Revoked;
        return result;
    }
    const auto discard=[&]() noexcept {
        for(auto& file:result.files) {
            drain.observe(file.resources_drained);
            if(file.content) {
                PrivateLeafStatus cleanup;
                if(!file.content->discard(cleanup)) {
                    file.resources_drained=false;drain.observe(false);file.status.target=cleanup;
                    file.cleanup_pending=std::move(file.content);
                }else file.content.reset();
            }
        }
        result.resources_drained=drain.drained();
    };
    try {
        if(!admission.current(parent)||!cancelled||!still_current||!valid_source_directory_identity(expected)||
            (!whole_tree&&(selected.empty()||selected.size()>256))) {
            result.status.error=SnapshotFileError::InvalidArgument;return result;
        }
        for(std::size_t i=0;i<selected.size();++i) {
            if(!copy_detail::valid_relative_file(selected[i])) {
                result.status.error=SnapshotFileError::InvalidArgument;return result;
            }
            for(std::size_t j=0;j<i;++j)if(selected[i]==selected[j]) {
                result.status.error=SnapshotFileError::InvalidArgument;return result;
            }
        }
        auto frozen_selection=selected;
        std::vector<SnapshotTreeEntry> captured_tree;
        std::vector<const SnapshotTreeEntry*> captured_entries;
        result.files.resize(frozen_selection.size());
        auto origin=PinnedSourceOrigin::open_bound(source,expected,cancelled,deadline,std::move(still_current),result.status,budget);
        if(!origin) {
            // A failed native open can retain ancestry/request resources. Without
            // a returned owner there is no explicit close receipt; stay conservative.
            if(result.status.error!=SnapshotFileError::Unsupported && result.status.error!=SnapshotFileError::InvalidArgument)drain.observe(false);
            result.resources_drained=drain.drained();return result;
        }
        OwnedJournalStatus journal_status;
        auto journal=NativeOwnedJournal::prepare(*origin,parent,admission,journal_status);
        if(!journal){
            drain.observe(journal_status.resources_drained);
            SnapshotFileStatus closed;drain.observe(origin->close(closed));
            result.status.error=SnapshotFileError::Target;result.resources_drained=drain.drained();return result;
        }
        result.journal_leaf=journal->leaf_name();
        // Origin owns the original callback/cancel/deadline; every VSS and copy
        // boundary checks that same irrevocable validity state.
        const auto current=[&](){SnapshotFileStatus status;return admission.current(parent)&&origin->current(status)&&admission.current(parent);};
        result.transaction_invoked=true;
        result.transaction=run_owned_vss_capture(origin->identity().volume_guid_root,*cancelled,deadline,current,
            [&](const BorrowedOwnedSnapshot& view) {
                if(whole_tree) {
                    auto inventory=origin->enumerate_tree(view,parent);drain.observe(inventory.resources_drained);
                    if(!inventory.completed){result.status=inventory.status;return SnapshotCaptureOutcome{0x80004005U,drain.drained()};}
                    captured_tree=std::move(inventory.entries);frozen_selection.clear();
                    for(const auto& entry:captured_tree)if(!stream&&!entry.directory){frozen_selection.push_back(entry.components);captured_entries.push_back(&entry);}
                    result.files.resize(stream?1:frozen_selection.size());
                }
                SnapshotCaptureOutcome outcome{0,drain.drained()};
                if(stream) {
                    const auto stream_current=[&](){return current()&&view.current();};
                    for(const auto& entry:captured_tree) {
                        if(!stream_current()){outcome.hresult=0x80004005U;break;}
                        if(entry.directory) {
                            std::filesystem::path path;for(const auto& c:entry.components)path/=std::filesystem::path(c);
                            const auto utf8=path.generic_u8string();
                            if(!stream->directory(std::string(utf8.begin(),utf8.end()))){outcome.hresult=0x80004005U;break;}
                        }else {
                            auto& file=result.files[0];
                            file=origin->copy_file(view,entry.components,parent,&entry);
                            drain.observe(file.resources_drained);
                            const bool sent=file.content&&file.status.error==SnapshotFileError::None&&drain.drained()&&
                                export_captured_file(entry,*file.content,*stream,stream_current);
                            discard(); // Explicit close before admitting the next file.
                            if(!sent||!drain.drained()){outcome.hresult=0x80004005U;break;}
                        }
                    }
                    outcome.resources_drained=drain.drained();
                } else {
                outcome=copy_detail::capture_selected_batch(frozen_selection.size(),[&](std::size_t i){
                    result.files[i]=origin->copy_file(view,frozen_selection[i],parent,whole_tree?captured_entries[i]:nullptr);
                    const auto& file=result.files[i];
                    return copy_detail::CopyStep{static_cast<bool>(file.content)&&file.status.error==SnapshotFileError::None&&
                        (!whole_tree||file.content->size()==captured_entries[i]->size),file.resources_drained};
                },[&](){return current()&&view.current();},drain,whole_tree);
                }
                if(whole_tree&&outcome.hresult==0) {
                    auto after=origin->enumerate_tree(view,parent);drain.observe(after.resources_drained);
                    if(!after.completed||after.entries!=captured_tree) {
                        result.status=after.status;if(result.status.error==SnapshotFileError::None)result.status.error=SnapshotFileError::Changed;
                        outcome.hresult=0x80004005U;
                    }
                }
                if(outcome.hresult!=0){discard();outcome.resources_drained=drain.drained();}
                result.resources_drained=drain.drained();return outcome;
            },*journal,[&](const detail::VssSnapshotExpectation& point){
                // Recheck pinned live-source identity and source-phase gate on
                // both sides of the native point handoff. After ACK the same
                // callback switches to the independent copy cancellation scope.
                return current()&&(!snapshot_point||snapshot_point(point))&&current();
            });
        if(result.transaction.retained_for_reconciliation)drain.observe(false);
        result.completed=result.transaction.capture_succeeded&&result.transaction.cleanup_confirmed&&
            !result.transaction.retained_for_reconciliation&&drain.drained()&&current();
        drain.observe(journal->resources_drained());
        drain.observe(journal->close(journal_status));
        if(!drain.drained())result.completed=false;
        SnapshotFileStatus closed;
        if(!origin->close(closed)){drain.observe(false);result.completed=false;result.status=closed;}
        if(!result.completed){if(result.status.error==SnapshotFileError::None)result.status.error=SnapshotFileError::Revoked;discard();}
        result.resources_drained=drain.drained();
        if(stream&&result.completed) {
            // No pipe RPC after T: controller changes from pump to actual-exit wait.
            if(!admission.current(parent)||!final_current||!final_current()||cancelled->load()||
                std::chrono::steady_clock::now()>=deadline||!stream->finish()) {
                result.completed=false;result.status.error=SnapshotFileError::Revoked;
            }
        }
        if(whole_tree&&result.completed){result.tree=std::move(captured_tree);result.complete_tree=true;}
        if(stream&&result.resources_drained)result.files.clear();
        return result;
    }catch(...) {
        drain.observe(false);result.completed=false;result.status.error=SnapshotFileError::Exception;discard();return result;
    }
}

SelectedCaptureResult capture_owned_selected_files(const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const std::vector<std::vector<std::u16string>>& selected,const NativeCopyParent& parent,NativeRecoveryAdmission& admission,
    std::shared_ptr<const std::atomic_bool> cancelled,std::chrono::steady_clock::time_point deadline,CaptureStillCurrent current) {
    return capture_owned_files(source,expected,selected,parent,admission,std::move(cancelled),deadline,std::move(current),false);
}
SelectedCaptureResult capture_owned_tree(const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const NativeCopyParent& parent,NativeRecoveryAdmission& admission,std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point deadline,CaptureStillCurrent current) {
    return capture_owned_files(source,expected,{},parent,admission,std::move(cancelled),deadline,std::move(current),true);
}
SelectedCaptureResult capture_owned_tree_stream(const std::filesystem::path& source,const SourceDirectoryIdentity& expected,
    const NativeCopyParent& parent,NativeRecoveryAdmission& admission,std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point deadline,CaptureStillCurrent current,const copy_detail::ResourceEmit& emit,SnapshotCaptureBudget budget,OwnedSnapshotPoint point) {
    if(!emit){SelectedCaptureResult r;r.status.error=SnapshotFileError::InvalidArgument;return r;}
    return capture_owned_files(source,expected,{},parent,admission,std::move(cancelled),deadline,std::move(current),true,emit,budget,std::move(point));
}

}
