#pragma once
#include "runtime/owned_snapshot_driver.hpp"
#include <cstddef>
namespace stsync::desktop::snapshot::copy_detail {
class StickyDrain final {
    bool drained_=true;
public:
    StickyDrain()=default;
    StickyDrain(const StickyDrain&)=delete;
    StickyDrain& operator=(const StickyDrain&)=delete;
    void observe(bool drained) noexcept {drained_=drained_&&drained;}
    bool drained() const noexcept {return drained_;}
};
struct CopyStep {bool succeeded{},resources_drained{};};
// Internal sequencing only; it never fabricates native views or source authority.
template<class Copy,class Current>
SnapshotCaptureOutcome capture_selected_batch(std::size_t count,Copy copy,Current current,StickyDrain& drain,bool complete_tree=false) noexcept {
    constexpr std::uint32_t failed=0x80004005U;
    try {
        if((count==0&&!complete_tree)||count>(complete_tree?8192U:256U)||!drain.drained()||!current())return {failed,drain.drained()};
        for(std::size_t i=0;i<count;++i) {
            if(!current())return {failed,drain.drained()};
            const auto step=copy(i);drain.observe(step.resources_drained);
            if(!step.succeeded||!drain.drained()||!current())return {failed,drain.drained()};
        }
        return {current()?0U:failed,drain.drained()};
    }catch(...){drain.observe(false);return {failed,false};}
}
}
