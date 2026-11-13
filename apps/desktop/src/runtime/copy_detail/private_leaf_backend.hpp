#pragma once
#include "runtime/native_private_leaf.hpp"
namespace stsync::desktop::snapshot {
// Internal native implementation interface, not an authority. Public APIs do not accept it.
// Native implementations create one new exclusive DELETE_ON_CLOSE file relative
// to the pinned parent, never open/replace existing files, and never unlink paths.
class PrivateLeafBackend {
public:
    virtual ~PrivateLeafBackend() = default;
    virtual bool create(std::uintptr_t parent, std::u16string_view name, PrivateLeafStatus&) = 0;
    virtual bool write(std::span<const std::byte>, std::size_t&, PrivateLeafStatus&) = 0;
    virtual bool flush(PrivateLeafStatus&) = 0;
    // Success means the sole writable handle was closed after a reduced-access
    // duplicate was created. No writable handle or mapping is ever exposed.
    virtual bool reduce_to_readonly(PrivateLeafStatus&) = 0;
    virtual bool read_at(std::uint64_t, std::span<std::byte>, std::size_t&, PrivateLeafStatus&) = 0;
    virtual bool close(PrivateLeafStatus&) noexcept = 0;
};


std::unique_ptr<PrivateLeafBackend> make_windows_private_leaf_backend(PrivateLeafStatus&);
}
