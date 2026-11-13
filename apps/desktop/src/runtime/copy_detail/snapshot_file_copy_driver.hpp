#pragma once
#include "runtime/pinned_source_origin.hpp"
#include <array>
#include <algorithm>
namespace stsync::desktop::snapshot::copy_detail {
// Internal ordering algorithm. Only the native public factory instantiates it
// in production; injected sources/factories belong to standalone policy tests.
// Source current/read/finish/close must retain unknown I/O rather than release.
template<class Source,class TargetFactory>
SnapshotFileCopyResult copy_file_resource(Source& source,TargetFactory make_target) noexcept {
    SnapshotFileCopyResult result;
    std::unique_ptr<NativePrivateLeaf> target;
    const auto fail=[&](SnapshotFileError reason) {
        if(result.status.error==SnapshotFileError::None)result.status.error=reason;
        if(result.status.target.cleanup_failed)result.resources_drained=false;
        if(target) {
            PrivateLeafStatus cleanup;
            if(!target->discard(cleanup)) {
                result.resources_drained=false;result.status.target=cleanup;
                result.cleanup_pending=std::move(target);
            } else target.reset();
        }
    };
    try {
        if(!source.current(result.status))fail(SnapshotFileError::Revoked);
        else if(source.size()>kSnapshotFileHardLimit)fail(SnapshotFileError::Limit);
        else {
            target=make_target(source.size(),result.status.target);
            if(!target)fail(SnapshotFileError::Target);
            else {
                std::array<std::byte,65536> buffer{};
                std::uint64_t offset=0;
                bool success=true;
                while(offset<source.size()) {
                    if(!source.current(result.status)){success=false;break;}
                    const auto limit=static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(),source.size()-offset));
                    std::size_t count{};
                    if(!source.read(offset,std::span(buffer).first(limit),count,result.status) ||
                       count==0 || count>limit || !source.current(result.status)) {
                        success=false;break;
                    }
                    if(!target->append(std::span(buffer).first(count),result.status.target)) {success=false;break;}
                    offset+=count;
                    if(!source.current(result.status)){success=false;break;}
                }
                if(!success || offset!=source.size())fail(SnapshotFileError::Read);
                else if(!source.current(result.status) || !target->finish(result.status.target) ||
                    !source.current(result.status) || !source.finish(result.status) || !source.current(result.status))
                    fail(SnapshotFileError::Changed);
            }
        }
    } catch(...) { result.resources_drained=false;fail(SnapshotFileError::Exception); }
    SnapshotFileStatus cleanup;
    if(!source.close(cleanup)) {
        result.resources_drained=false;
        if(result.status.error==SnapshotFileError::None)result.status=cleanup;
        fail(SnapshotFileError::Cleanup);
    }
    // A close can block. Recheck revocation after it rather than returning a
    // stale successful leaf if the fixed lease expired during source cleanup.
    try {
        if(result.status.error==SnapshotFileError::None && !source.final_current(result.status))fail(SnapshotFileError::Revoked);
    } catch(...) {fail(SnapshotFileError::Exception);}
    // Close completes before any object can escape as successful content.
    if(result.status.error==SnapshotFileError::None && result.resources_drained) result.content=std::move(target);
    else fail(SnapshotFileError::Cleanup);
    return result;
}
}
