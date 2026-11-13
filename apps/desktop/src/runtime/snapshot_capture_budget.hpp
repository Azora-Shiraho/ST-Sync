#pragma once
#include <cstdint>
namespace stsync::desktop::snapshot {
// Explicit receiver-derived resource ceiling, not a promise about source size.
// Per-file leaves remain capped at 64MiB; larger objects fail closed.
struct SnapshotCaptureBudget {
    std::uint64_t max_bytes=64ULL*1024*1024, max_file_bytes=64ULL*1024*1024;
    std::uint32_t max_entries=8192;
    std::uint64_t max_metadata_bytes=8ULL*1024*1024;
    bool valid() const noexcept {
        return max_bytes>0&&max_bytes<=8ULL*1024*1024*1024&&max_file_bytes>0&&
            max_file_bytes<=max_bytes&&max_file_bytes<=64ULL*1024*1024&&
            max_entries>0&&max_entries<=100000&&max_metadata_bytes>=256&&max_metadata_bytes<=32ULL*1024*1024;
    }
};
}
