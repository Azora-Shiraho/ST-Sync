#include "native_private_leaf.hpp"
#include "native_copy_parent.hpp"
#include "copy_detail/private_leaf_backend.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <utility>
namespace stsync::desktop::snapshot {
namespace {
constexpr std::size_t chunk_limit = 64 * 1024;
constexpr std::uint64_t object_limit = kSnapshotFileHardLimit;
bool valid_name(std::u16string_view name) {
    constexpr std::u16string_view prefix = u"stsync-private-";
    if (!name.starts_with(prefix) || name.size() != prefix.size() + 32 + 4 || !name.ends_with(u".tmp")) return false;
    return std::all_of(name.begin() + static_cast<std::ptrdiff_t>(prefix.size()), name.end() - 4,
        [](char16_t c) { return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f'); });
}
}
PrivateLeafCreateOutcome classify_private_leaf_create_result(std::uint32_t call_status,
    std::uint32_t completion_status, std::uint64_t information, bool valid_handle) noexcept {
    if (call_status != 0) {
        // NT_ERROR, not merely !NT_SUCCESS: warning/informational outputs are
        // not assumed terminal and are never interpreted as a valid handle.
        return (call_status & 0xc0000000U) == 0xc0000000U
            ? PrivateLeafCreateOutcome::TerminalFailure : PrivateLeafCreateOutcome::Quarantine;
    }
    if (completion_status != 0 || information != 2 || !valid_handle)
        return PrivateLeafCreateOutcome::Quarantine;
    return PrivateLeafCreateOutcome::Created;
}
NativePrivateLeaf::NativePrivateLeaf(std::unique_ptr<PrivateLeafBackend> b, std::uint64_t max)
    : backend_(std::move(b)), maximum_(max) {}
NativePrivateLeaf::~NativePrivateLeaf() { PrivateLeafStatus ignored; discard(ignored); }
std::unique_ptr<NativePrivateLeaf> NativePrivateLeaf::create(const NativeCopyParent& parent,
    std::uint64_t maximum, PrivateLeafStatus& status) {
    status = {};
    const auto handle = parent.native_handle();
    std::u16string name;
    if (!handle) { status.error = PrivateLeafError::InvalidState; return {}; }
    if (!parent.make_leaf_name(name, status)) return {};
    auto backend = make_windows_private_leaf_backend(status);
    if (!backend) return {};
    return create_owned(handle, name, maximum, std::move(backend), status);
}
#if defined(STSYNC_OWNED_COPY_TEST_BUILD)
std::unique_ptr<NativePrivateLeaf> NativePrivateLeaf::create_for_test(std::uintptr_t parent,
    std::u16string_view name, std::uint64_t maximum, std::unique_ptr<PrivateLeafBackend> backend,
    PrivateLeafStatus& status) {
    return create_owned(parent,name,maximum,std::move(backend),status);
}
#endif
std::unique_ptr<NativePrivateLeaf> NativePrivateLeaf::create_owned(std::uintptr_t parent,
    std::u16string_view name, std::uint64_t maximum, std::unique_ptr<PrivateLeafBackend> backend,
    PrivateLeafStatus& status) {
    status = {};
    if (!backend || parent == 0 || parent == std::numeric_limits<std::uintptr_t>::max() ||
        maximum > object_limit || !valid_name(name)) { status.error = PrivateLeafError::InvalidArgument; return {}; }
    auto result = std::unique_ptr<NativePrivateLeaf>(new NativePrivateLeaf(std::move(backend), maximum));
    if (!result->backend_->create(parent, name, status)) {
        if (status.error == PrivateLeafError::None) status.error = PrivateLeafError::Create;
        PrivateLeafStatus cleanup;
        if (!result->discard(cleanup)) {
            status.cleanup_failed = true;
            status.cleanup_native_error = cleanup.native_error;
        }
        return {};
    }
    return result;
}
bool NativePrivateLeaf::fail(PrivateLeafStatus& status, PrivateLeafError fallback) {
    if (phase_ == PrivateLeafPhase::Failed) { status = failure_; return false; }
    if (status.error == PrivateLeafError::None) status.error = fallback;
    failure_ = status;
    phase_ = PrivateLeafPhase::Failed;
    PrivateLeafStatus cleanup;
    if (!backend_->close(cleanup)) {
        failure_.cleanup_failed = true;
        failure_.cleanup_native_error = cleanup.native_error;
        status = failure_;
    }
    return false;
}
bool NativePrivateLeaf::append(std::span<const std::byte> bytes, PrivateLeafStatus& status) {
    status = {};
    if (phase_ != PrivateLeafPhase::Writing) return fail(status, PrivateLeafError::InvalidState);
    if (bytes.size() > chunk_limit || bytes.size() > maximum_ - size_) return fail(status, PrivateLeafError::Limit);
    std::size_t offset = 0;
    while (offset != bytes.size()) {
        std::size_t written{};
        if (!backend_->write(bytes.subspan(offset), written, status) || written == 0 || written > bytes.size()-offset)
            return fail(status, PrivateLeafError::Write);
        offset += written;
    }
    hash_.update(bytes.data(), bytes.size());
    size_ += bytes.size();
    return true;
}
bool NativePrivateLeaf::finish(PrivateLeafStatus& status) {
    status = {};
    if (phase_ != PrivateLeafPhase::Writing) return fail(status, PrivateLeafError::InvalidState);
    if (!backend_->flush(status)) return fail(status, PrivateLeafError::Flush);
    if (!backend_->reduce_to_readonly(status)) return fail(status, PrivateLeafError::ReduceAccess);
    core::Sha256 verify;
    std::array<std::byte, chunk_limit> buffer{};
    std::uint64_t offset = 0;
    for (;;) {
        std::size_t count{};
        if (!backend_->read_at(offset, buffer, count, status) || count > buffer.size() || count > size_ - offset)
            return fail(status, PrivateLeafError::Verify);
        if (count == 0) break;
        verify.update(buffer.data(), count);
        offset += count;
    }
    if (offset != size_ || verify.finish() != hash_.finish()) return fail(status, PrivateLeafError::Verify);
    phase_ = PrivateLeafPhase::ReadOnlyVerified;
    return true;
}
bool NativePrivateLeaf::read_at(std::uint64_t offset, std::span<std::byte> output,
    std::size_t& count, PrivateLeafStatus& status) {
    status = {};
    if (phase_ != PrivateLeafPhase::ReadOnlyVerified) return fail(status, PrivateLeafError::InvalidState);
    if (output.size() > chunk_limit || offset > size_) return fail(status, PrivateLeafError::InvalidArgument);
    const auto expected = static_cast<std::size_t>(std::min<std::uint64_t>(output.size(), size_ - offset));
    std::array<std::byte, chunk_limit> scratch{};
    std::size_t total = 0;
    while (total < expected) {
        std::size_t got{};
        if (!backend_->read_at(offset + total, std::span(scratch).subspan(total, expected - total), got, status) ||
            got == 0 || got > expected-total) return fail(status, PrivateLeafError::Read);
        total += got;
    }
    std::copy_n(scratch.begin(), total, output.begin());
    count = total;
    return true;
}
bool NativePrivateLeaf::discard(PrivateLeafStatus& status) noexcept {
    status = {};
    if (!backend_->close(status)) {
        if (status.error == PrivateLeafError::None) status.error = PrivateLeafError::Cleanup;
        if (phase_ != PrivateLeafPhase::Failed) failure_ = status;
        phase_ = PrivateLeafPhase::Failed;
        return false;
    }
    phase_ = PrivateLeafPhase::Closed;
    return true;
}
} // namespace stsync::desktop::snapshot

