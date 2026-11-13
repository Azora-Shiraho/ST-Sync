#include "native_recovery_admission.hpp"
#include "copy_detail/recovery_admission_lifetime.hpp"
#include "copy_detail/recovery_directory_entries.hpp"
#include <test_support.hpp>
#include <type_traits>
using namespace stsync::desktop::snapshot;
static_assert(!std::is_default_constructible_v<NativeRecoveryAdmission>);
static_assert(!std::is_copy_constructible_v<NativeRecoveryAdmission>);
static_assert(!std::is_move_constructible_v<NativeRecoveryAdmission>);
namespace {
void u32(std::vector<std::byte>& b,std::size_t p,std::uint32_t n){for(unsigned i=0;i<4;++i)b[p+i]=std::byte((n>>(i*8))&255);}
std::vector<std::byte> entry(std::u16string_view name) {
    std::vector<std::byte> b(88+name.size()*2);u32(b,60,static_cast<std::uint32_t>(name.size()*2));b[72]=std::byte{1};
    for(std::size_t i=0;i<name.size();++i){b[88+i*2]=std::byte(name[i]&255);b[89+i*2]=std::byte(name[i]>>8);}return b;
}
bool parse(const std::vector<std::byte>& b){std::vector<copy_detail::RecoveryEntry> out;return copy_detail::recovery_entries(b,out);}
}
STSYNC_TEST(recovery_directory_valid_record_and_lock) {
    for(auto name:{u"vss-intent-abc.tmp",u".admission-lock"}){
        std::vector<copy_detail::RecoveryEntry> out;STSYNC_CHECK(copy_detail::recovery_entries(entry(name),out));
        STSYNC_CHECK_EQ(out.size(),std::size_t{1});STSYNC_CHECK(out[0].name==std::u16string(name));STSYNC_CHECK_EQ(out[0].id[0],std::uint8_t{1});}
}
STSYNC_TEST(recovery_directory_truncated_header_and_name) {
    auto b=entry(u"hello");for(std::size_t n=0;n<b.size();++n)STSYNC_CHECK(!parse(std::vector<std::byte>(b.begin(),b.begin()+n)));
}
STSYNC_TEST(recovery_directory_odd_empty_oversize_name) {
    auto b=entry(u"hello");u32(b,60,1);STSYNC_CHECK(!parse(b));u32(b,60,0);STSYNC_CHECK(!parse(b));
    STSYNC_CHECK(!parse(entry(std::u16string(256,u'x'))));
}
STSYNC_TEST(recovery_directory_paths_and_streams_rejected) {
    for(auto n:{u"a/b",u"a\\b",u"a:b",u"name.",u"name "})STSYNC_CHECK(!parse(entry(n)));
    STSYNC_CHECK(!parse(entry(std::u16string{u'a',0,u'b'})));
}
STSYNC_TEST(recovery_directory_zero_identity_rejected) {auto b=entry(u"x");b[72]=std::byte{};STSYNC_CHECK(!parse(b));}
STSYNC_TEST(recovery_directory_nonregular_reparse_rejected) {
    for(auto attr:{0x10U,0x400U,0x40U}){auto b=entry(u"x");u32(b,56,attr);STSYNC_CHECK(!parse(b));}
    auto b=entry(u"x");u32(b,68,1);STSYNC_CHECK(!parse(b));
}
STSYNC_TEST(recovery_directory_offsets_must_advance_and_fit) {
    for(auto off:{1U,80U,89U,4096U,0xfffffff8U}){auto b=entry(u"x");u32(b,0,off);STSYNC_CHECK(!parse(b));}
}
STSYNC_TEST(recovery_directory_linked_entries) {
    auto a=entry(u"a"),b=entry(u"b");a.resize(96);u32(a,0,96);a.insert(a.end(),b.begin(),b.end());
    std::vector<copy_detail::RecoveryEntry> out;STSYNC_CHECK(copy_detail::recovery_entries(a,out));STSYNC_CHECK_EQ(out.size(),std::size_t{2});STSYNC_CHECK(out[1].name==std::u16string(u"b"));
}
STSYNC_TEST(recovery_directory_dot_entries_not_opened) {
    for(auto name:{u".",u".."}){auto b=entry(name);u32(b,56,0x10);b[72]=std::byte{};
        std::vector<copy_detail::RecoveryEntry> out;STSYNC_CHECK(copy_detail::recovery_entries(b,out));STSYNC_CHECK(out.empty());}
}
STSYNC_TEST(recovery_directory_failure_does_not_publish_partial_list) {
    auto a=entry(u"a"),b=entry(u"b");a.resize(96);u32(a,0,96);b[72]=std::byte{};a.insert(a.end(),b.begin(),b.end());
    std::vector<copy_detail::RecoveryEntry> out{{u"prior",{}}};STSYNC_CHECK(!copy_detail::recovery_entries(a,out));
    STSYNC_CHECK_EQ(out.size(),std::size_t{1});STSYNC_CHECK(out[0].name==std::u16string(u"prior"));
}

STSYNC_TEST(recovery_lifetime_capture_blocks_close_and_revokes) {
    copy_detail::RecoveryAdmissionLifetime s;STSYNC_CHECK(s.begin());STSYNC_CHECK(!s.request_close());
    STSYNC_CHECK(!s.current());STSYNC_CHECK(!s.begin());STSYNC_CHECK(s.finish(true));STSYNC_CHECK(s.request_close());
}
STSYNC_TEST(recovery_lifetime_unknown_is_irreversible) {
    copy_detail::RecoveryAdmissionLifetime s;STSYNC_CHECK(s.begin());STSYNC_CHECK(!s.finish(false));
    STSYNC_CHECK(!s.finish(true));STSYNC_CHECK(!s.request_close());STSYNC_CHECK(!s.drained());STSYNC_CHECK(!s.current());
}
STSYNC_TEST(recovery_lifetime_nested_capture_denied) {
    copy_detail::RecoveryAdmissionLifetime s;STSYNC_CHECK(s.begin());STSYNC_CHECK(!s.begin());STSYNC_CHECK(s.finish(true));STSYNC_CHECK(s.request_close());
}
STSYNC_TEST(recovery_lifetime_unowned_finish_cannot_release) {
    copy_detail::RecoveryAdmissionLifetime s;STSYNC_CHECK(!s.finish(true));STSYNC_CHECK(!s.request_close());STSYNC_CHECK(!s.begin());
}
STSYNC_TEST(recovery_lifetime_successful_close_cannot_revive) {
    copy_detail::RecoveryAdmissionLifetime s;STSYNC_CHECK(s.begin());STSYNC_CHECK(s.finish(true));STSYNC_CHECK(s.request_close());
    STSYNC_CHECK(s.drained());STSYNC_CHECK(!s.current());STSYNC_CHECK(!s.begin());
}
