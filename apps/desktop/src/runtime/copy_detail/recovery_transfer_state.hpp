#pragma once
namespace stsync::desktop::snapshot::copy_detail {
class RecoveryTransferState final {
public:
    enum class Phase { NotAttempted, Duplicating, Transmitted, Unknown, ChildExited };
    bool begin()noexcept{if(phase_!=Phase::NotAttempted)return false;phase_=Phase::Duplicating;return true;}
    bool transmitted()noexcept{if(phase_!=Phase::Duplicating)return false;phase_=Phase::Transmitted;return true;}
    void failed()noexcept{if(phase_!=Phase::ChildExited)phase_=Phase::Unknown;}
    void child_exited()noexcept{phase_=Phase::ChildExited;}
    Phase phase()const noexcept{return phase_;}
    bool release_allowed()const noexcept{return phase_==Phase::ChildExited;}
private:
    Phase phase_=Phase::NotAttempted;
};
}
