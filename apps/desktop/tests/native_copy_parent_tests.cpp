#include "native_copy_parent.hpp"
#include "copy_detail/copy_parent_path.hpp"
#include "copy_detail/capture_job_codec.hpp"
#include <test_support.hpp>
#include <type_traits>
using namespace stsync::desktop::snapshot;
static_assert(!std::is_default_constructible_v<NativeCopyParent>);
static_assert(!std::is_copy_constructible_v<NativeCopyParent>);
static_assert(!std::is_move_constructible_v<NativeCopyParent>);
STSYNC_TEST(copy_parent_path_preserves_local_utf16_components) {
    std::vector<std::u16string> parts;
    STSYNC_CHECK(copy_detail::split_copy_parent_path(u"C:\\owned\\目录",parts));
    STSYNC_CHECK(parts.size()==2 && parts[0]==u"owned" && parts[1]==u"目录");
}
STSYNC_TEST(copy_parent_path_rejects_ambiguous_roots_and_components) {
    std::vector<std::u16string> parts;
    for(const auto p:{u"relative",u"C:",u"C:\\",u"C:/owned",u"\\\\server\\root",u"\\\\?\\C:\\owned",
        u"C:\\owned\\",u"C:\\owned\\\\child",u"C:\\owned\\..",u"C:\\owned\\.",u"C:\\owned ",u"C:\\owned.",u"C:\\owned:stream",u"C:\\own*ed"}) {
        parts={u"old"};STSYNC_CHECK(!copy_detail::split_copy_parent_path(p,parts));STSYNC_CHECK(parts.empty());
    }
}
STSYNC_TEST(copy_parent_path_rejects_nul_length_and_depth_before_native_open) {
    std::vector<std::u16string> parts;
    const std::u16string nul{u'C',u':',u'\\',u'a',0,u'b'};
    STSYNC_CHECK(!copy_detail::split_copy_parent_path(nul,parts));
    STSYNC_CHECK(!copy_detail::split_copy_parent_path(u"C:\\"+std::u16string(256,u'a'),parts));
    std::u16string deep=u"C:";for(int i=0;i<129;++i)deep+=u"\\a";
    STSYNC_CHECK(!copy_detail::split_copy_parent_path(deep,parts));
}
#ifndef _WIN32
STSYNC_TEST(copy_parent_nonwindows_does_not_create_or_open_path) {
    CopyParentStatus status;
    STSYNC_CHECK(!NativeCopyParent::open("/not/a/staging/directory",status));
    STSYNC_CHECK(status.error==CopyParentError::Unsupported);
}
#endif

#ifdef _WIN32
STSYNC_TEST(copy_parent_accepts_controller_native_job_after_authenticated_codec) {
    const auto job=stsync::desktop::make_native_capture_job(
        std::filesystem::path(u"D:/isolated/源"),std::filesystem::path(u"D:/isolated/恢复/snapshot-intents"));
    const auto wire=copy_detail::encode_capture_job(job);STSYNC_CHECK(wire.has_value());if(!wire)return;
    const auto received=copy_detail::decode_capture_job(*wire);STSYNC_CHECK(received.has_value());if(!received)return;
    std::vector<std::u16string> parts;
    STSYNC_CHECK(copy_detail::split_copy_parent_path(received->source.u16string(),parts));
    STSYNC_CHECK(parts.back()==u"源");
    STSYNC_CHECK(copy_detail::split_copy_parent_path(received->private_parent.u16string(),parts));
    STSYNC_CHECK(parts.size()==3 && parts[1]==u"恢复");
    const auto invalid=stsync::desktop::make_native_capture_job("D:/source", "D:/owned/../other");
    STSYNC_CHECK(!copy_detail::split_copy_parent_path(invalid.private_parent.u16string(),parts));
}
#endif
