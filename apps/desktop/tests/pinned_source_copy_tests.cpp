#include "pinned_source_origin.hpp"
#include "copy_detail/snapshot_path.hpp"
#include "copy_detail/snapshot_file_copy_driver.hpp"
#include "copy_detail/private_leaf_backend.hpp"
#include <test_support.hpp>
#include <algorithm>
#include <type_traits>
using namespace stsync::desktop::snapshot;
static_assert(!std::is_default_constructible_v<PinnedSourceOrigin>);
static_assert(!std::is_copy_constructible_v<PinnedSourceOrigin>);
static_assert(!std::is_move_constructible_v<PinnedSourceOrigin>);
namespace {
struct TargetState {std::vector<std::byte> bytes;unsigned creates{},writes{},closes{};bool readonly{},corrupt{},close_fail{};};
struct Target final:PrivateLeafBackend {
    std::shared_ptr<TargetState> state;
    explicit Target(std::shared_ptr<TargetState> s):state(std::move(s)){}
    bool create(std::uintptr_t,std::u16string_view,PrivateLeafStatus&)override {++state->creates;return true;}
    bool write(std::span<const std::byte> data,std::size_t& n,PrivateLeafStatus&)override {++state->writes;state->bytes.insert(state->bytes.end(),data.begin(),data.end());n=data.size();return true;}
    bool flush(PrivateLeafStatus&)override{return true;}
    bool reduce_to_readonly(PrivateLeafStatus&)override {state->readonly=true;if(state->corrupt&&!state->bytes.empty())state->bytes[0]^=std::byte{1};return true;}
    bool read_at(std::uint64_t offset,std::span<std::byte> data,std::size_t& n,PrivateLeafStatus&)override {
        if(!state->readonly || offset>state->bytes.size())return false;
        n=std::min(data.size(),state->bytes.size()-static_cast<std::size_t>(offset));
        std::copy_n(state->bytes.begin()+static_cast<std::ptrdiff_t>(offset),n,data.begin());return true;
    }
    bool close(PrivateLeafStatus& status)noexcept override {
        ++state->closes;if(state->close_fail){status={PrivateLeafError::IoQuarantined,997,true,997};return false;}return true;
    }
};
struct Source {
    std::vector<std::byte> bytes{std::byte{1},std::byte{2},std::byte{3}};
    bool live=true,closed{},close_fail{},revoke_during_read{},revoke_during_close{},bad_count{},empty_read{},fail_finish{},throw_read{};
    std::uint64_t reported_size{3};unsigned reads{},closes{},checks{};
    std::uint64_t size()const{return reported_size;}
    bool current(SnapshotFileStatus& status){++checks;if(!live){status.error=SnapshotFileError::Revoked;return false;}return true;}
    bool read(std::uint64_t offset,std::span<std::byte> out,std::size_t& count,SnapshotFileStatus&) {
        ++reads;if(throw_read)throw 1;
        count=empty_read?0:std::min(out.size(),bytes.size()-static_cast<std::size_t>(offset));
        std::copy_n(bytes.begin()+static_cast<std::ptrdiff_t>(offset),count,out.begin());
        if(bad_count)count=out.size()+1;
        if(revoke_during_read)live=false;
        return true;
    }
    bool finish(SnapshotFileStatus& status){if(fail_finish){status.error=SnapshotFileError::Changed;return false;}return current(status);}
    bool close(SnapshotFileStatus& status)noexcept {++closes;closed=true;if(revoke_during_close)live=false;if(close_fail){status.error=SnapshotFileError::Uncertain;return false;}return true;}
    bool final_current(SnapshotFileStatus& status){return current(status);}
};
auto copy(Source& source,std::shared_ptr<TargetState> target) {
    return copy_detail::copy_file_resource(source,[&](std::uint64_t maximum,PrivateLeafStatus& status){
        return NativePrivateLeaf::create_for_test(1,u"stsync-private-0123456789abcdef0123456789abcdef.tmp",maximum,std::make_unique<Target>(target),status);
    });
}
}
STSYNC_TEST(snapshot_copy_resource_success_closes_source_before_returning_verified_leaf) {
    Source source;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(result.content && result.resources_drained && source.closed && source.closes==1);
    STSYNC_CHECK(result.content->phase()==PrivateLeafPhase::ReadOnlyVerified);
    STSYNC_CHECK(state->bytes==source.bytes);
}
STSYNC_TEST(snapshot_copy_resource_preexisting_revocation_never_creates_target) {
    Source source;source.live=false;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && state->creates==0 && source.reads==0 && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_revoke_during_read_never_appends_returned_bytes) {
    Source source;source.revoke_during_read=true;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && state->writes==0 && source.closed && result.resources_drained);
}
STSYNC_TEST(snapshot_copy_resource_revoke_during_close_never_returns_stale_leaf) {
    Source source;source.revoke_during_close=true;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && state->closes>0 && result.resources_drained && result.status.error==SnapshotFileError::Revoked);
}
STSYNC_TEST(snapshot_copy_resource_unknown_source_close_prevents_content) {
    Source source;source.close_fail=true;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && !result.resources_drained && state->closes>0);
}
STSYNC_TEST(snapshot_copy_resource_unknown_target_cleanup_keeps_pending_object) {
    Source source;source.revoke_during_read=true;auto state=std::make_shared<TargetState>();state->close_fail=true;auto result=copy(source,state);
    STSYNC_CHECK(!result.content && result.cleanup_pending && !result.resources_drained && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_bad_count_or_early_eof_never_accepts_partial_file) {
    for(const auto bad:{false,true}) {
        Source source;source.bad_count=bad;source.empty_read=!bad;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
        STSYNC_CHECK(!result.content && state->writes==0 && source.closed);
    }
}
STSYNC_TEST(snapshot_copy_resource_source_final_change_discards_verified_target) {
    Source source;source.fail_finish=true;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && state->readonly && state->closes>0 && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_corrupt_readback_prevents_content) {
    Source source;auto state=std::make_shared<TargetState>();state->corrupt=true;auto result=copy(source,state);
    STSYNC_CHECK(!result.content && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_exception_is_not_evidence_of_drain) {
    Source source;source.throw_read=true;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && !result.resources_drained && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_unknown_target_create_keeps_snapshot_undrained) {
    Source source;auto result=copy_detail::copy_file_resource(source,[](std::uint64_t,PrivateLeafStatus& status)->std::unique_ptr<NativePrivateLeaf>{status={PrivateLeafError::CreateQuarantined,997,true,997};return {};});
    STSYNC_CHECK(!result.content && !result.resources_drained && source.closed);
}
STSYNC_TEST(snapshot_copy_resource_size_limit_precedes_target_creation) {
    Source source;source.reported_size=kSnapshotFileHardLimit+1;auto state=std::make_shared<TargetState>();auto result=copy(source,state);
    STSYNC_CHECK(!result.content && state->creates==0 && source.reads==0);
}
STSYNC_TEST(snapshot_copy_paths_reject_device_aliases_and_relative_escapes) {
    STSYNC_CHECK(copy_detail::valid_volume_root(L"\\\\?\\Volume{12345678-1234-1234-1234-123456789abc}\\"));
    STSYNC_CHECK(!copy_detail::valid_volume_root(L"C:\\"));
    STSYNC_CHECK(copy_detail::valid_shadow_device(L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy12"));
    STSYNC_CHECK(!copy_detail::valid_shadow_device(L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy12\\data"));
    STSYNC_CHECK(copy_detail::valid_relative_file({u"profiles",u"名字.json"}));
    for(const auto& path:std::vector<std::vector<std::u16string>>{{},{u".."},{u"a/b"},{u"a\\b"},{u"x:stream"},{u"x "},{u"."},{u""}})
        STSYNC_CHECK(!copy_detail::valid_relative_file(path));
}
#ifndef _WIN32
STSYNC_TEST(snapshot_copy_native_origin_unsupported_without_callbacks_or_io) {
    SnapshotFileStatus status;bool called=false;
    auto result=PinnedSourceOrigin::open("C:\\not-real",std::make_shared<std::atomic_bool>(false),
        std::chrono::steady_clock::now()+std::chrono::seconds(30),[&]{called=true;return true;},status);
    STSYNC_CHECK(!result && !called && status.error==SnapshotFileError::Unsupported);
}
#endif
