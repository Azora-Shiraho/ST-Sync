#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include "native_private_leaf.hpp"
namespace stsync::desktop::snapshot {
class NativePrivateLeaf;
enum class CopyParentError { None, Unsupported, InvalidPath, Busy, Open, Reparse, Filesystem, Security, Uncertain, Closed };
struct CopyParentStatus { CopyParentError error{CopyParentError::None}; std::uint32_t native_error{}; };
// Resource owner, NOT a source/job/publication authority. The helper accepts
// this path only from its authenticated local controller, never from a peer.
// One instance per helper process. The directory must already exist, be local
// NTFS, have no reparse ancestors, and have an explicit protected current-user
// only DACL. No directory creation, ACL repair, pathname deletion, or fallback.
// Source exclusion and actual held-job binding remain controller obligations.
// Calls/destruction are serialized. Unknown native open/close retains handles
// and request storage for helper lifetime; it is not successful cleanup.
class NativeCopyParent final {
public:
    static std::unique_ptr<NativeCopyParent> open(const std::filesystem::path&, CopyParentStatus&);
    ~NativeCopyParent();
    NativeCopyParent(const NativeCopyParent&)=delete;
    NativeCopyParent& operator=(const NativeCopyParent&)=delete;
    bool close(CopyParentStatus&) noexcept;
private:
    struct Impl;
    explicit NativeCopyParent(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
    std::uintptr_t native_handle() const noexcept;
    bool make_leaf_name(std::u16string&, PrivateLeafStatus&) const;
    friend class NativePrivateLeaf;
    friend class PinnedSourceOrigin;
    friend class NativeOwnedJournal;
    friend class NativeRecoveryAdmission;
};
}
