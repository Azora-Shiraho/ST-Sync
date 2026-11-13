#pragma once
#include "runtime/copy_detail/recovery_custody_wire.hpp"
#include <memory>
namespace stsync::desktop {
class HelperCaptureChannel;
// A validated diagnostic custody receipt. No raw handles, source reader, VSS,
// admission promotion, release receipt, path, or publication interface.
class ReceivedRecoveryCustody final {
public:
    ~ReceivedRecoveryCustody();
    ReceivedRecoveryCustody(const ReceivedRecoveryCustody&)=delete;
    ReceivedRecoveryCustody& operator=(const ReceivedRecoveryCustody&)=delete;
    bool current() noexcept;
private:
    struct Impl;
    explicit ReceivedRecoveryCustody(std::unique_ptr<Impl>);
    static std::unique_ptr<ReceivedRecoveryCustody> accept(const snapshot::copy_detail::RecoveryCustodyWire&);
    std::unique_ptr<Impl> impl_;
    friend class HelperCaptureChannel;
};
namespace detail {
// Observation only. Numeric results are never native custody. Called by the
// owned controller before duplication and by the authenticated helper receiver.
bool observe_recovery_handles(void* directory,void* lock,snapshot::copy_detail::RecoveryCustodyWire&) noexcept;
}
}
