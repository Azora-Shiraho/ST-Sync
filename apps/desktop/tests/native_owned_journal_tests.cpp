#include "native_owned_journal.hpp"
#include "engine/vss_intent_record.hpp"
#include "engine/vss_intent_journal.hpp"
#include <test_support.hpp>
#include <type_traits>
#include <fstream>
#include <chrono>
using namespace stsync::desktop;
namespace {
detail::VssSnapshotExpectation ids(){detail::VssSnapshotExpectation v;v.snapshot[0]=1;v.snapshot_set[0]=2;v.provider[0]=3;
    v.original_volume=L"\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\";return v;}
}
static_assert(!std::is_default_constructible_v<snapshot::NativeOwnedJournal>);
static_assert(!std::is_copy_constructible_v<snapshot::NativeOwnedJournal>);
static_assert(!std::is_move_constructible_v<snapshot::NativeOwnedJournal>);
STSYNC_TEST(journal_v1_pending_format_is_byte_exact) {
    const auto bytes=detail::pending_vss_intent_record(ids());
    STSYNC_CHECK_EQ(bytes,std::string("STSYNC-VSS-INTENT-1\n01000000000000000000000000000000\n02000000000000000000000000000000\n03000000000000000000000000000000\n\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\\nPENDING\n"));
}
STSYNC_TEST(journal_v1_pending_is_not_terminal) {
    const auto bytes=detail::pending_vss_intent_record(ids());
    STSYNC_CHECK(!detail::has_complete_vss_intent_record(bytes));
    STSYNC_CHECK(detail::has_complete_vss_intent_record(bytes+"CONFIRMED-ABSENT\n"));
}
STSYNC_TEST(journal_v1_all_torn_prefixes_reject) {
    const auto bytes=detail::pending_vss_intent_record(ids())+"CONFIRMED-ABSENT\n";
    for(std::size_t n=0;n<bytes.size();++n)STSYNC_CHECK(!detail::has_complete_vss_intent_record(std::string_view(bytes).substr(0,n)));
}
STSYNC_TEST(journal_v1_suffix_junk_or_repeat_reject) {
    const auto bytes=detail::pending_vss_intent_record(ids())+"CONFIRMED-ABSENT\n";
    STSYNC_CHECK(!detail::has_complete_vss_intent_record(bytes+"x"));
    STSYNC_CHECK(!detail::has_complete_vss_intent_record(bytes+"CONFIRMED-ABSENT\n"));
}
STSYNC_TEST(journal_v1_zero_native_ids_reject) {
    auto v=ids();v.snapshot.fill(0);STSYNC_CHECK(detail::pending_vss_intent_record(v).empty());
    v=ids();v.snapshot_set.fill(0);STSYNC_CHECK(detail::pending_vss_intent_record(v).empty());
    v=ids();v.provider.fill(0);STSYNC_CHECK(detail::pending_vss_intent_record(v).empty());
}
STSYNC_TEST(journal_v1_malformed_volume_or_hex_reject) {
    auto v=ids();v.original_volume+=L"x";STSYNC_CHECK(detail::pending_vss_intent_record(v).empty());
    auto bytes=detail::pending_vss_intent_record(ids())+"CONFIRMED-ABSENT\n";bytes[20]='X';
    STSYNC_CHECK(!detail::has_complete_vss_intent_record(bytes));
}
STSYNC_TEST(journal_v1_existing_recovery_parser_agrees) {
    const auto pending=detail::pending_vss_intent_record(ids());
    STSYNC_CHECK(!detail::VssIntentJournal::has_complete_terminal_record(pending));
    STSYNC_CHECK(detail::VssIntentJournal::has_complete_terminal_record(pending+"CONFIRMED-ABSENT\n"));
}
STSYNC_TEST(journal_v1_legacy_disk_writer_remains_compatible) {
    const auto root=std::filesystem::temp_directory_path()/std::filesystem::path("stsync-journal-codec-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    STSYNC_CHECK(std::filesystem::create_directory(root));
    const auto path=root/"intent.record";
    {
        detail::VssIntentJournal journal;STSYNC_CHECK(journal.begin(path,ids()));
        STSYNC_CHECK(journal.record_confirmed_absent());STSYNC_CHECK(!journal.record_confirmed_absent());
    }
    std::ifstream file(path,std::ios::binary);const std::string bytes((std::istreambuf_iterator<char>(file)),{});file.close();
    STSYNC_CHECK_EQ(bytes,detail::pending_vss_intent_record(ids())+"CONFIRMED-ABSENT\n");
    {
        detail::VssIntentJournal other;STSYNC_CHECK(!other.begin(path,ids()));
    }
    STSYNC_CHECK(std::filesystem::remove(path));STSYNC_CHECK(std::filesystem::remove(root));
}
