#include "native_private_leaf.hpp"
#include "copy_detail/private_leaf_backend.hpp"
#include <test_support.hpp>
#include <algorithm>
#include <vector>
#include <array>
using namespace stsync::desktop::snapshot;
namespace {
constexpr auto name = u"stsync-private-0123456789abcdef0123456789abcdef.tmp";
struct State {
    std::vector<std::byte> data;
    bool constant_space{};std::uint64_t stream_size{};
    unsigned creates{}, closes{}, writes{}, reads{};
    bool fail_create{}, fail_write{}, fail_flush{}, fail_reduce{}, fail_read{}, corrupt{}, grow{}, zero_write{},
         bad_count{}, cleanup_failure{}, pending_write{}, pending_read{}, live{}, readonly{};
    std::size_t max_write{65536}, max_read{65536};
};
class Fake final : public PrivateLeafBackend {
    std::shared_ptr<State> s;
public:
    explicit Fake(std::shared_ptr<State> state): s(std::move(state)) {}
    bool create(std::uintptr_t, std::u16string_view, PrivateLeafStatus&) override {
        ++s->creates; s->live = !s->fail_create; return s->live;
    }
    bool write(std::span<const std::byte> b, std::size_t& count, PrivateLeafStatus& status) override {
        ++s->writes;
        if (s->pending_write) {
            s->cleanup_failure = true;
            status = {PrivateLeafError::IoQuarantined,997,true,997};
            return false;
        }
        if (s->fail_write) return false;
        count = s->zero_write ? 0 : std::min(b.size(), s->max_write);
        if(s->constant_space){
            if(!std::all_of(b.begin(),b.begin()+static_cast<std::ptrdiff_t>(count),[](std::byte v){return v==std::byte{};}))return false;
            s->stream_size+=count;
        }else s->data.insert(s->data.end(), b.begin(), b.begin()+static_cast<std::ptrdiff_t>(count));
        return true;
    }
    bool flush(PrivateLeafStatus&) override { return !s->fail_flush; }
    bool reduce_to_readonly(PrivateLeafStatus&) override {
        if (s->fail_reduce) return false;
        s->readonly = true;
        if (s->corrupt && !s->data.empty()) s->data[0] ^= std::byte{1};
        if (s->grow) s->data.push_back(std::byte{1});
        return true;
    }
    bool read_at(std::uint64_t offset, std::span<std::byte> out, std::size_t& count, PrivateLeafStatus& status) override {
        ++s->reads;
        if (s->pending_read) {
            s->cleanup_failure = true;
            status = {PrivateLeafError::IoQuarantined,997,true,997};
            return false;
        }
        if(s->constant_space){
            if(s->fail_read||!s->readonly||offset>s->stream_size||out.size()>65536)return false;
            count=static_cast<std::size_t>(std::min<std::uint64_t>(out.size(),s->stream_size-offset));
            std::fill_n(out.begin(),count,std::byte{});return true;
        }
        if (s->fail_read || !s->readonly || offset > s->data.size()) return false;
        count = std::min({out.size(), s->data.size()-static_cast<std::size_t>(offset), s->max_read});
        std::copy_n(s->data.begin()+static_cast<std::ptrdiff_t>(offset), count, out.begin());
        if (s->bad_count) count = out.size()+1;
        return true;
    }
    bool close(PrivateLeafStatus& status) noexcept override {
        ++s->closes;
        if (s->cleanup_failure) {
            if (s->pending_write || s->pending_read) status = {PrivateLeafError::IoQuarantined,997,true,997};
            return false;
        }
        s->live = false; return true;
    }
};
auto leaf(std::shared_ptr<State> s, PrivateLeafStatus& status, std::uint64_t max = 10) {
    return NativePrivateLeaf::create_for_test(1, name, max, std::make_unique<Fake>(s), status);
}
constexpr std::array<std::byte,3> bytes{std::byte{1},std::byte{2},std::byte{3}};
}
STSYNC_TEST(private_leaf_partial_writes_verify_and_read) {
    auto s=std::make_shared<State>(); s->max_write=1; s->max_read=1;
    PrivateLeafStatus status; auto p=leaf(s,status);
    STSYNC_CHECK(p->append(bytes,status)); STSYNC_CHECK_EQ(s->writes,3U);
    STSYNC_CHECK(p->finish(status)); STSYNC_CHECK_EQ(p->phase(),PrivateLeafPhase::ReadOnlyVerified);
    std::array<std::byte,5> out{}; std::size_t count=99;
    STSYNC_CHECK(p->read_at(1,out,count,status)); STSYNC_CHECK_EQ(count,2U);
    STSYNC_CHECK_EQ(out[0],bytes[1]); STSYNC_CHECK_EQ(out[1],bytes[2]);
    STSYNC_CHECK(p->discard(status)); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_invalid_names_do_not_create) {
    for (auto n : {u"",u"../evil",u"x:ads",u"stsync-private-0123456789abcdef0123456789abcdef.tmp/child"}) {
        auto s=std::make_shared<State>(); PrivateLeafStatus status;
        auto p=NativePrivateLeaf::create_for_test(1,n,10,std::make_unique<Fake>(s),status);
        STSYNC_CHECK(!p); STSYNC_CHECK_EQ(s->creates,0U);
    }
}
STSYNC_TEST(private_leaf_limits_reject_before_write) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status,2);
    STSYNC_CHECK(!p->append(bytes,status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::Limit);
    STSYNC_CHECK_EQ(s->writes,0U); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_empty_content_is_verified) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status,0);
    STSYNC_CHECK(p->finish(status)); STSYNC_CHECK_EQ(s->reads,1U);
}
STSYNC_TEST(private_leaf_create_failure_has_no_live_object) {
    auto s=std::make_shared<State>(); s->fail_create=true; PrivateLeafStatus status;
    STSYNC_CHECK(!leaf(s,status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::Create); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_zero_and_failed_write_invalidate) {
    for(bool zero : {false,true}) {
        auto s=std::make_shared<State>(); s->zero_write=zero; s->fail_write=!zero;
        PrivateLeafStatus status; auto p=leaf(s,status);
        STSYNC_CHECK(!p->append(bytes,status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::Write);
        STSYNC_CHECK(!p->finish(status)); STSYNC_CHECK(!s->live);
    }
}
STSYNC_TEST(private_leaf_flush_and_reduction_fail_closed) {
    for(bool flush : {false,true}) {
        auto s=std::make_shared<State>(); s->fail_flush=flush; s->fail_reduce=!flush;
        PrivateLeafStatus status; auto p=leaf(s,status); STSYNC_CHECK(p->append(bytes,status));
        STSYNC_CHECK(!p->finish(status)); STSYNC_CHECK(!s->live); STSYNC_CHECK_EQ(s->reads,0U);
    }
}
STSYNC_TEST(private_leaf_corruption_growth_and_read_failure_fail_closed) {
    for(unsigned mode=0;mode!=4;++mode) {
        auto s=std::make_shared<State>(); s->corrupt=mode==0; s->grow=mode==1; s->fail_read=mode==2; s->bad_count=mode==3;
        PrivateLeafStatus status; auto p=leaf(s,status); STSYNC_CHECK(p->append(bytes,status));
        STSYNC_CHECK(!p->finish(status)); STSYNC_CHECK_EQ(p->phase(),PrivateLeafPhase::Failed); STSYNC_CHECK(!s->live);
    }
}
STSYNC_TEST(private_leaf_read_failure_preserves_output_and_count) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status);
    STSYNC_CHECK(p->append(bytes,status)); STSYNC_CHECK(p->finish(status)); s->fail_read=true;
    auto out=bytes; std::size_t count=99; STSYNC_CHECK(!p->read_at(0,out,count,status));
    STSYNC_CHECK(out==bytes); STSYNC_CHECK_EQ(count,99U); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_no_write_after_verified) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status);
    STSYNC_CHECK(p->finish(status)); STSYNC_CHECK(!p->append(bytes,status)); STSYNC_CHECK_EQ(s->writes,0U);
}
STSYNC_TEST(private_leaf_explicit_cleanup_failure_is_observable) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status); s->cleanup_failure=true;
    STSYNC_CHECK(!p->discard(status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::Cleanup); STSYNC_CHECK(s->live);
    s->cleanup_failure=false; STSYNC_CHECK(p->discard(status)); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_failed_io_retains_cleanup_failure) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status);
    s->fail_write=true; s->cleanup_failure=true;
    STSYNC_CHECK(!p->append(bytes,status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::Write);
    STSYNC_CHECK(status.cleanup_failed); STSYNC_CHECK(s->live);
    s->cleanup_failure=false; STSYNC_CHECK(p->discard(status)); STSYNC_CHECK(!s->live);
}
STSYNC_TEST(private_leaf_destructor_closes_only_owned_backend) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status;
    { auto p=leaf(s,status); STSYNC_CHECK(s->live); }
    STSYNC_CHECK(!s->live);
}
#ifndef _WIN32
STSYNC_TEST(private_leaf_nonwindows_has_no_path_fallback) {
    PrivateLeafStatus status; STSYNC_CHECK(!make_windows_private_leaf_backend(status));
    STSYNC_CHECK_EQ(status.error,PrivateLeafError::Unsupported);
}
#endif

STSYNC_TEST(private_leaf_create_errors_never_grant_handle_ownership) {
    for (const auto code : {0xc0000022U, 0xc0000035U, 0xc0000120U}) {
        STSYNC_CHECK_EQ(classify_private_leaf_create_result(code,0,2,true), PrivateLeafCreateOutcome::TerminalFailure);
        STSYNC_CHECK_EQ(classify_private_leaf_create_result(code,0x103,0,false), PrivateLeafCreateOutcome::TerminalFailure);
    }
}
STSYNC_TEST(private_leaf_create_pending_information_and_warning_are_quarantined) {
    for (const auto code : {0x103U, 1U, 0x40000000U, 0x80000005U})
        STSYNC_CHECK_EQ(classify_private_leaf_create_result(code,0,2,true), PrivateLeafCreateOutcome::Quarantine);
}
STSYNC_TEST(private_leaf_create_only_exact_completed_created_handle_is_owned) {
    STSYNC_CHECK_EQ(classify_private_leaf_create_result(0,0,2,true), PrivateLeafCreateOutcome::Created);
    STSYNC_CHECK_EQ(classify_private_leaf_create_result(0,0x103,2,true), PrivateLeafCreateOutcome::Quarantine);
    STSYNC_CHECK_EQ(classify_private_leaf_create_result(0,0xc0000022,2,true), PrivateLeafCreateOutcome::Quarantine);
    STSYNC_CHECK_EQ(classify_private_leaf_create_result(0,0,1,true), PrivateLeafCreateOutcome::Quarantine);
    STSYNC_CHECK_EQ(classify_private_leaf_create_result(0,0,2,false), PrivateLeafCreateOutcome::Quarantine);
}

STSYNC_TEST(private_leaf_pending_io_never_interprets_count_as_completion) {
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(false,997,0,65536),PrivateLeafIoOutcome::Quarantine);
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(false,997,999999,65536),PrivateLeafIoOutcome::Quarantine);
}
STSYNC_TEST(private_leaf_failed_io_ignores_undefined_count) {
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(false,5,0,64),PrivateLeafIoOutcome::Failed);
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(false,5,999999,64),PrivateLeafIoOutcome::Failed);
}
STSYNC_TEST(private_leaf_successful_io_requires_bounded_count) {
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(true,997,0,0),PrivateLeafIoOutcome::Completed);
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(true,0,65536,65536),PrivateLeafIoOutcome::Completed);
    STSYNC_CHECK_EQ(classify_private_leaf_io_result(true,0,65537,65536),PrivateLeafIoOutcome::Failed);
}
STSYNC_TEST(private_leaf_pending_write_discard_never_claims_drained) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status);
    s->pending_write=true;
    STSYNC_CHECK(!p->append(bytes,status)); STSYNC_CHECK_EQ(status.error,PrivateLeafError::IoQuarantined);
    STSYNC_CHECK(status.cleanup_failed); STSYNC_CHECK_EQ(status.cleanup_native_error,997U);
    for(unsigned i=0;i<3;++i) {
        STSYNC_CHECK(!p->discard(status)); STSYNC_CHECK(status.cleanup_failed);
        STSYNC_CHECK_EQ(p->phase(),PrivateLeafPhase::Failed); STSYNC_CHECK(s->live);
    }
}
STSYNC_TEST(private_leaf_pending_read_preserves_output_and_cleanup_uncertainty) {
    auto s=std::make_shared<State>(); PrivateLeafStatus status; auto p=leaf(s,status);
    STSYNC_CHECK(p->append(bytes,status)); STSYNC_CHECK(p->finish(status)); s->pending_read=true;
    auto output=bytes; std::size_t count=77;
    STSYNC_CHECK(!p->read_at(0,output,count,status)); STSYNC_CHECK(output==bytes); STSYNC_CHECK_EQ(count,77U);
    STSYNC_CHECK(status.cleanup_failed); STSYNC_CHECK_EQ(status.error,PrivateLeafError::IoQuarantined);
    STSYNC_CHECK(!p->discard(status)); STSYNC_CHECK(s->live); STSYNC_CHECK(status.cleanup_failed);
}


STSYNC_TEST(private_leaf_observed_205mib_file_is_chunked_without_whole_file_memory) {
    constexpr std::uint64_t actual_size=215638191;
    auto state=std::make_shared<State>();state->constant_space=true;
    PrivateLeafStatus status;auto value=leaf(state,status,actual_size);STSYNC_CHECK(value!=nullptr);
    if(!value)return;
    std::array<std::byte,65536> chunk{};
    for(std::uint64_t offset=0;offset<actual_size;){
        const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(),actual_size-offset));
        STSYNC_CHECK(value->append(std::span(chunk).first(n),status));offset+=n;
    }
    STSYNC_CHECK(value->finish(status));STSYNC_CHECK_EQ(value->size(),actual_size);
    std::size_t count{};STSYNC_CHECK(value->read_at(actual_size-1,chunk,count,status));STSYNC_CHECK_EQ(count,1U);
    STSYNC_CHECK(state->data.empty());STSYNC_CHECK(state->writes>3000&&state->reads>3000);
    STSYNC_CHECK(value->discard(status));
    auto rejected=std::make_shared<State>();
    STSYNC_CHECK(!leaf(rejected,status,kSnapshotFileHardLimit+1));STSYNC_CHECK_EQ(rejected->creates,0U);
}
