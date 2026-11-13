#include "runtime/copy_detail/recovery_custody_wire.hpp"
#include "runtime/copy_detail/recovery_transfer_state.hpp"
#include "runtime/helper_recovery_custody.hpp"
#include <test_support.hpp>
#include <type_traits>
using namespace stsync::desktop::snapshot::copy_detail;
static_assert(!std::is_default_constructible_v<stsync::desktop::ReceivedRecoveryCustody>);
static_assert(!std::is_copy_constructible_v<stsync::desktop::ReceivedRecoveryCustody>);
namespace {RecoveryCustodyWire wire(){RecoveryCustodyWire w;w.directory=0x40;w.lock=0x44;w.volume=0x1234;w.directory_id[0]=1;w.lock_id[0]=2;return w;}}
STSYNC_TEST(custody_wire_exact_canonical_roundtrip) {auto w=wire();const auto t=recovery_custody_token(w);STSYNC_CHECK_EQ(t.size(),std::size_t{116});const auto p=parse_recovery_custody(t);STSYNC_CHECK(p);STSYNC_CHECK_EQ(recovery_custody_token(*p),t);}
STSYNC_TEST(custody_wire_truncation_extensions_reject) {auto t=recovery_custody_token(wire());for(std::size_t n=0;n<t.size();++n)STSYNC_CHECK(!parse_recovery_custody(t.substr(0,n)));STSYNC_CHECK(!parse_recovery_custody(t+"0"));}
STSYNC_TEST(custody_wire_zero_alias_and_pseudohandles_reject) {auto w=wire();w.directory=0;STSYNC_CHECK(!valid_recovery_custody(w));w=wire();w.lock=w.directory;STSYNC_CHECK(!valid_recovery_custody(w));for(std::uint64_t h=1;h<8;++h){w=wire();w.lock=0-h;STSYNC_CHECK(!valid_recovery_custody(w));}}
STSYNC_TEST(custody_wire_invalid_identity_rejects) {auto w=wire();w.volume=0;STSYNC_CHECK(!valid_recovery_custody(w));w=wire();w.directory_id.fill(0);STSYNC_CHECK(!valid_recovery_custody(w));w=wire();w.lock_id=w.directory_id;STSYNC_CHECK(!valid_recovery_custody(w));}
STSYNC_TEST(custody_wire_noncanonical_hex_rejects) {auto t=recovery_custody_token(wire());for(char c:{'A','g',' ','-','+'}){auto bad=t;bad[0]=c;STSYNC_CHECK(!parse_recovery_custody(bad));}for(auto p:{16,33,50,83}){auto bad=t;bad[p]='0';STSYNC_CHECK(!parse_recovery_custody(bad));}}
STSYNC_TEST(custody_transfer_cannot_release_on_transmission) {RecoveryTransferState s;STSYNC_CHECK(!s.release_allowed());STSYNC_CHECK(s.begin());STSYNC_CHECK(s.transmitted());STSYNC_CHECK(!s.release_allowed());s.child_exited();STSYNC_CHECK(s.release_allowed());}
STSYNC_TEST(custody_transfer_partial_duplicate_never_retries) {RecoveryTransferState s;STSYNC_CHECK(s.begin());s.failed();STSYNC_CHECK(!s.begin());STSYNC_CHECK(!s.transmitted());STSYNC_CHECK(!s.release_allowed());}
STSYNC_TEST(custody_transfer_send_loss_keeps_custody) {RecoveryTransferState s;STSYNC_CHECK(s.begin());STSYNC_CHECK(s.transmitted());s.failed();STSYNC_CHECK(!s.release_allowed());STSYNC_CHECK(!s.begin());}
STSYNC_TEST(custody_transfer_exit_is_terminal) {RecoveryTransferState s;s.child_exited();s.failed();STSYNC_CHECK(s.release_allowed());STSYNC_CHECK(!s.begin());STSYNC_CHECK(!s.transmitted());}
STSYNC_TEST(custody_transfer_duplicate_publish_denied) {RecoveryTransferState s;STSYNC_CHECK(!s.transmitted());STSYNC_CHECK(s.begin());STSYNC_CHECK(s.transmitted());STSYNC_CHECK(!s.transmitted());STSYNC_CHECK(!s.begin());}
