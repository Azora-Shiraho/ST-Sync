#include "owned_selected_capture.hpp"
#include "copy_detail/selected_capture_batch.hpp"
#include <test_support.hpp>
using namespace stsync::desktop::snapshot;
namespace {
SourceDirectoryIdentity identity(){SourceDirectoryIdentity i;i.volume_guid_root=L"\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\";i.volume_serial=123;i.file_id[0]=1;return i;}
}
STSYNC_TEST(selected_identity_requires_all_native_fields) {
    auto a=identity(),b=a;STSYNC_CHECK(same_source_directory_identity(a,b));
    b.volume_serial++;STSYNC_CHECK(!same_source_directory_identity(a,b));b=a;b.file_id[15]=1;STSYNC_CHECK(!same_source_directory_identity(a,b));
    b=a;b.volume_guid_root[12]=L'F';STSYNC_CHECK(!same_source_directory_identity(a,b));
}
STSYNC_TEST(selected_identity_guid_case_only_is_ignored) {
    auto a=identity(),b=a;for(auto& c:b.volume_guid_root)if(c>=L'a'&&c<=L'z')c=static_cast<wchar_t>(c-32);
    STSYNC_CHECK(same_source_directory_identity(a,b));
}
STSYNC_TEST(selected_identity_rejects_zero_or_malformed) {
    auto a=identity();a.volume_serial=0;STSYNC_CHECK(!valid_source_directory_identity(a));
    a=identity();a.file_id.fill(0);STSYNC_CHECK(!valid_source_directory_identity(a));
    a=identity();a.volume_guid_root=L"\\\\?\\Volume{00000000-0000-0000-0000-000000000000}\\";STSYNC_CHECK(!valid_source_directory_identity(a));
    a=identity();a.volume_guid_root+=L"x";STSYNC_CHECK(!valid_source_directory_identity(a));
}
STSYNC_TEST(selected_batch_success_requires_final_check) {
    copy_detail::StickyDrain d;int checks=0,copies=0;
    auto r=copy_detail::capture_selected_batch(2,[&](std::size_t){++copies;return copy_detail::CopyStep{true,true};},[&](){++checks;return true;},d);
    STSYNC_CHECK(r.hresult==0&&r.resources_drained&&copies==2&&checks==6);
}
STSYNC_TEST(selected_batch_sticky_unknown_cannot_be_reset) {
    copy_detail::StickyDrain d;d.observe(false);d.observe(true);int copies=0;
    auto r=copy_detail::capture_selected_batch(1,[&](std::size_t){++copies;return copy_detail::CopyStep{true,true};},[]{return true;},d);
    STSYNC_CHECK(r.hresult!=0&&!r.resources_drained&&copies==0);
}
STSYNC_TEST(selected_batch_unknown_first_stops_remaining) {
    copy_detail::StickyDrain d;int copies=0;
    auto r=copy_detail::capture_selected_batch(2,[&](std::size_t){++copies;return copy_detail::CopyStep{true,false};},[]{return true;},d);
    STSYNC_CHECK(r.hresult!=0&&!r.resources_drained&&copies==1);
}
STSYNC_TEST(selected_batch_failure_drained_is_distinct) {
    copy_detail::StickyDrain d;
    auto r=copy_detail::capture_selected_batch(2,[](std::size_t){return copy_detail::CopyStep{false,true};},[]{return true;},d);
    STSYNC_CHECK(r.hresult!=0&&r.resources_drained);
}
STSYNC_TEST(selected_batch_exception_is_unknown) {
    copy_detail::StickyDrain d;
    auto r=copy_detail::capture_selected_batch(1,[](std::size_t)->copy_detail::CopyStep{throw 1;},[]{return true;},d);
    STSYNC_CHECK(r.hresult!=0&&!r.resources_drained);
}
STSYNC_TEST(selected_batch_revoke_after_copy_rejects_payload) {
    copy_detail::StickyDrain d;bool current=true;
    auto r=copy_detail::capture_selected_batch(1,[&](std::size_t){current=false;return copy_detail::CopyStep{true,true};},[&](){return current;},d);
    STSYNC_CHECK(r.hresult!=0&&r.resources_drained);
}
STSYNC_TEST(selected_batch_bounds_do_not_copy) {
    copy_detail::StickyDrain d;int copies=0;
    auto copy=[&](std::size_t){++copies;return copy_detail::CopyStep{true,true};};
    STSYNC_CHECK(copy_detail::capture_selected_batch(0,copy,[]{return true;},d).hresult!=0);
    STSYNC_CHECK(copy_detail::capture_selected_batch(257,copy,[]{return true;},d).hresult!=0);STSYNC_CHECK(copies==0);
}

STSYNC_TEST(complete_tree_batch_keeps_empty_and_large_inventory_distinct_from_selection) {
    copy_detail::StickyDrain d;std::size_t copies=0;
    auto copy=[&](std::size_t){++copies;return copy_detail::CopyStep{true,true};};
    STSYNC_CHECK(copy_detail::capture_selected_batch(0,copy,[]{return true;},d,true).hresult==0);
    STSYNC_CHECK(copy_detail::capture_selected_batch(8192,copy,[]{return true;},d,true).hresult==0);
    STSYNC_CHECK(copies==8192);
    STSYNC_CHECK(copy_detail::capture_selected_batch(8193,copy,[]{return true;},d,true).hresult!=0);
    STSYNC_CHECK(copies==8192);
}
