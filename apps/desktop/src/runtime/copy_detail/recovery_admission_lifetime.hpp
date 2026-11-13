#pragma once
namespace stsync::desktop::snapshot::copy_detail {
// Pure denial/lifetime policy. It cannot create a native guard or authorize I/O.
class RecoveryAdmissionLifetime final {
    bool active_{},revoked_{},retained_{};
public:
    bool current()const noexcept{return !revoked_&&!retained_;}
    bool drained()const noexcept{return !active_&&!retained_;}
    bool begin()noexcept{if(active_||!current())return false;active_=true;return true;}
    void revoke()noexcept{revoked_=true;}
    bool finish(bool drained)noexcept{
        if(!active_||!drained){retained_=true;revoked_=true;return false;}
        active_=false;return !retained_;
    }
    bool request_close()noexcept{revoke();return drained();}
};
}
