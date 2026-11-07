#include "bootstrap_private_content.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <exception>
#include <limits>
#include <utility>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace stsync::desktop::test {
namespace {
constexpr std::size_t chunk_bytes = 64 * 1024;
constexpr std::uint64_t prototype_ceiling = 64 * 1024 * 1024;
using Error = PrivateCopyError;
using Phase = PrivateCopyPhase;
#if defined(__linux__)
constexpr int required_seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
struct Fd {
    int value{-1};
    explicit Fd(int fd = -1) : value(fd) {}
    ~Fd() { if (value >= 0) ::close(value); }
    Fd(Fd&& other) noexcept : value(std::exchange(other.value, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value >= 0) ::close(value); value = std::exchange(other.value, -1); }
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
bool sealed_file(int fd, std::uint64_t bytes, struct stat* identity = nullptr) {
    struct stat info{};
    const int seals = ::fcntl(fd, F_GET_SEALS);
    if (seals < 0 || (seals & required_seals) != required_seals || ::fstat(fd, &info) != 0 ||
        !S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) != bytes) return false;
    if (identity) *identity = info;
    return true;
}
#endif
} // namespace

struct BootstrapPrivateContentForTest::Impl {
    std::shared_ptr<PrivateCopyControlForTest> control;
    SourceFixtureFileObservation observation;
    PrivateCopyHooksForTest hooks;
#if defined(__linux__)
    Fd fd;
    dev_t device{};
    ino_t inode{};
#endif
    bool expected(Phase phase, PrivateCopyStatus& status) {
        std::lock_guard lock(control->mutex_);
        if (control->phase_ != phase) {
            status = control->failure_;
            if (status.code == Error::None) status.code = Error::InvalidArgument;
            return false;
        }
        status = {};
        return true;
    }
    // Idempotent, nonallocating failure; cancellation/first failure wins.
    void fail(PrivateCopyStatus& status, Error code, int native_error = 0,
              SourceReadError source_error = SourceReadError::None) {
        std::lock_guard lock(control->mutex_);
        if (control->phase_ != Phase::Cancelled && control->phase_ != Phase::Failed) {
            control->phase_ = Phase::Failed;
            control->failure_ = {code, source_error, native_error};
        }
        status = control->failure_;
    }
    void boundary(PrivateCopyBoundaryForTest point) {
        if (hooks.at_boundary) hooks.at_boundary(point);
    }
};

void PrivateCopyControlForTest::cancel() {
    std::lock_guard lock(mutex_);
    if (phase_ == Phase::Cancelled || phase_ == Phase::Failed) return;
    phase_ = Phase::Cancelled;
    failure_ = {Error::Cancelled, SourceReadError::None, 0};
}
PrivateCopyPhase PrivateCopyControlForTest::phase() const {
    std::lock_guard lock(mutex_);
    return phase_;
}
BootstrapPrivateContentForTest::BootstrapPrivateContentForTest(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
BootstrapPrivateContentForTest::~BootstrapPrivateContentForTest() = default;
BootstrapPrivateContentForTest::BootstrapPrivateContentForTest(BootstrapPrivateContentForTest&&) noexcept = default;
BootstrapPrivateContentForTest& BootstrapPrivateContentForTest::operator=(BootstrapPrivateContentForTest&&) noexcept = default;
const SourceFixtureFileObservation& BootstrapPrivateContentForTest::observation() const {
    static const SourceFixtureFileObservation empty;
    return impl_ ? impl_->observation : empty;
}

std::unique_ptr<BootstrapPrivateContentForTest> BootstrapPrivateContentForTest::capture(
    BootstrapSourceSessionForTest& source, const SourceFixtureBinding& current,
    const BootstrapSourceEntry& entry, std::shared_ptr<PrivateCopyControlForTest> control,
    PrivateCopyStatus& status, PrivateCopyLimitsForTest limits, PrivateCopyHooksForTest hooks) {
    status = {};
    if (!control) { status.code = Error::InvalidArgument; return {}; }
    auto impl = std::make_unique<Impl>();
    impl->control = std::move(control);
    impl->hooks = std::move(hooks);
    {
        std::lock_guard lock(impl->control->mutex_);
        if (impl->control->phase_ != Phase::New) {
            status = impl->control->failure_;
            if (status.code == Error::None) status.code = Error::InvalidArgument;
            return {};
        }
        impl->control->phase_ = Phase::Copying;
    }
    try {
        if (!limits.maximum_bytes || limits.maximum_bytes > prototype_ceiling ||
            entry.kind() != SourceEntryKind::File || entry.identity().size > limits.maximum_bytes ||
            impl->hooks.maximum_write_request == 0 || impl->hooks.maximum_write_request > chunk_bytes) {
            impl->fail(status, Error::LimitExceeded); return {};
        }
#if !defined(__linux__)
        (void)source; (void)current;
        impl->fail(status, Error::Unsupported); return {};
#else
        if (!impl->expected(Phase::Copying, status)) return {};
        SourceReadStatus source_status;
        auto stream = source.open_file(current, entry, source_status);
        if (!stream) { impl->fail(status, Error::SourceFailed, 0, source_status.code); return {}; }
        if (!impl->expected(Phase::Copying, status)) return {};
        if (impl->hooks.fault == PrivateCopyFaultForTest::DenyCreate) {
            impl->fail(status, Error::Io, EMFILE); return {};
        }
        impl->fd = Fd(::memfd_create("stsync-synthetic-private-content", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        if (impl->fd.value < 0) { impl->fail(status, Error::Io, errno); return {}; }
        impl->boundary(PrivateCopyBoundaryForTest::Created);
        std::array<std::byte, chunk_bytes> buffer;
        std::uint64_t copied = 0;
        bool write_interrupted = false, verification_interrupted = false;
        for (;;) {
            if (!impl->expected(Phase::Copying, status)) return {};
            const auto count = stream->read(current, buffer, source_status);
            if (source_status.code != SourceReadError::None) {
                impl->fail(status, Error::SourceFailed, 0, source_status.code); return {};
            }
            if (!impl->expected(Phase::Copying, status)) return {};
            if (count == 0) break;
            if (copied > entry.identity().size || count > entry.identity().size - copied ||
                copied > limits.maximum_bytes || count > limits.maximum_bytes - copied) {
                impl->fail(status, Error::LimitExceeded); return {};
            }
            if (impl->hooks.fault == PrivateCopyFaultForTest::DenyWrite) {
                impl->fail(status, Error::Io, ENOSPC); return {};
            }
            std::size_t written = 0;
            while (written < count) {
                if (!impl->expected(Phase::Copying, status)) return {};
                ssize_t n;
                if (impl->hooks.fault == PrivateCopyFaultForTest::ZeroWrite) n = 0;
                else if (impl->hooks.fault == PrivateCopyFaultForTest::InterruptWriteOnce && !write_interrupted) {
                    write_interrupted = true; errno = EINTR; n = -1;
                } else n = ::pwrite(impl->fd.value, buffer.data() + written,
                    std::min(count - written, impl->hooks.maximum_write_request),
                    static_cast<off_t>(copied + written));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) { impl->fail(status, Error::Io, n < 0 ? errno : EIO); return {}; }
                written += static_cast<std::size_t>(n);
            }
            copied += count;
            impl->boundary(PrivateCopyBoundaryForTest::AfterWrite);
        }
        if (copied != entry.identity().size) { impl->fail(status, Error::ContentMismatch); return {}; }
        impl->boundary(PrivateCopyBoundaryForTest::BeforeSeal);
        if (!impl->expected(Phase::Copying, status)) return {};
        // Faults only damage/deny the actual private object; successful seals and
        // verified contents always come from the native calls below.
        if (impl->hooks.fault == PrivateCopyFaultForTest::CorruptBeforeSeal) {
            std::byte changed{0x7f};
            if (copied) {
                if (::pread(impl->fd.value, &changed, 1, 0) != 1) { impl->fail(status, Error::Io, errno); return {}; }
                changed ^= std::byte{0xff};
            }
            if (::pwrite(impl->fd.value, &changed, 1, 0) != 1) { impl->fail(status, Error::Io, errno); return {}; }
        }
        if (impl->hooks.fault == PrivateCopyFaultForTest::TruncateBeforeSeal) {
            if (::ftruncate(impl->fd.value, static_cast<off_t>(copied + 1)) != 0) {
                impl->fail(status, Error::Io, errno); return {};
            }
        }
        if (impl->hooks.fault == PrivateCopyFaultForTest::DenySeal) {
            impl->fail(status, Error::SealFailed, EPERM); return {};
        }
        if (::fcntl(impl->fd.value, F_ADD_SEALS, required_seals) != 0) {
            impl->fail(status, Error::SealFailed, errno); return {};
        }
        impl->boundary(PrivateCopyBoundaryForTest::AfterSeal);
        if (!impl->expected(Phase::Copying, status)) return {};
        struct stat identity{};
        if (!sealed_file(impl->fd.value, copied, &identity)) {
            impl->fail(status, Error::ContentMismatch); return {};
        }
        impl->device = identity.st_dev; impl->inode = identity.st_ino;
        core::Sha256 private_hash;
        std::uint64_t verified = 0;
        while (verified < copied) {
            impl->boundary(PrivateCopyBoundaryForTest::BeforeVerifyRead);
            if (!impl->expected(Phase::Copying, status)) return {};
            if (impl->hooks.fault == PrivateCopyFaultForTest::DenyVerificationRead) {
                impl->fail(status, Error::Io, EIO); return {};
            }
            const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(chunk_bytes, copied - verified));
            ssize_t n;
            if (impl->hooks.fault == PrivateCopyFaultForTest::InterruptVerificationOnce && !verification_interrupted) {
                verification_interrupted = true; errno = EINTR; n = -1;
            } else n = ::pread(impl->fd.value, buffer.data(), amount, static_cast<off_t>(verified));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { impl->fail(status, Error::Io, n < 0 ? errno : EIO); return {}; }
            private_hash.update(buffer.data(), static_cast<std::size_t>(n));
            verified += static_cast<std::uint64_t>(n);
        }
        // Require actual EOF as well as sealed fstat length. No path is reopened.
        ssize_t end;
        do {
            impl->boundary(PrivateCopyBoundaryForTest::BeforeVerifyRead);
            if (!impl->expected(Phase::Copying, status)) return {};
            if (impl->hooks.fault == PrivateCopyFaultForTest::DenyVerificationRead) {
                impl->fail(status, Error::Io, EIO); return {};
            }
            if (impl->hooks.fault == PrivateCopyFaultForTest::InterruptVerificationOnce && !verification_interrupted) {
                verification_interrupted = true; errno = EINTR; end = -1;
            } else end = ::pread(impl->fd.value, buffer.data(), 1, static_cast<off_t>(verified));
        } while (end < 0 && errno == EINTR);
        if (end != 0) { impl->fail(status, Error::ContentMismatch, end < 0 ? errno : 0); return {}; }
        const auto private_digest = "sha256:" + core::to_lower_hex(private_hash.finish());
        if (!impl->expected(Phase::Copying, status)) return {};
        auto observed = stream->finish(current, source_status);
        if (!observed) { impl->fail(status, Error::SourceFailed, 0, source_status.code); return {}; }
        if (observed->bytes != verified || observed->digest != private_digest) {
            impl->fail(status, Error::ContentMismatch); return {};
        }
        impl->observation = std::move(*observed);
        impl->boundary(PrivateCopyBoundaryForTest::BeforeReturn);
        auto result = std::unique_ptr<BootstrapPrivateContentForTest>(new BootstrapPrivateContentForTest(std::move(impl)));
        {
            std::lock_guard lock(result->impl_->control->mutex_);
            if (result->impl_->control->phase_ != Phase::Copying) {
                status = result->impl_->control->failure_; return {};
            }
            result->impl_->control->phase_ = Phase::Sealed;
        }
        return result;
#endif
    } catch (...) {
        // All buffers/owned descriptors are local until successful final commit.
        // The control cannot be reused after an exception, including allocation.
        if (impl) impl->fail(status, Error::Io);
        else status.code = Error::Io;
        return {};
    }
}

std::size_t BootstrapPrivateContentForTest::read_at(
    std::uint64_t offset, std::span<std::byte> output, PrivateCopyStatus& status) {
    status = {};
    if (!impl_) { status.code = Error::InvalidArgument; return 0; }
    auto& data = *impl_;
    try {
        if (!data.expected(Phase::Sealed, status)) return 0;
        if (output.empty() || offset > data.observation.bytes) {
            data.fail(status, Error::InvalidArgument); return 0;
        }
#if !defined(__linux__)
        data.fail(status, Error::Unsupported); return 0;
#else
        struct stat identity{};
        if (!sealed_file(data.fd.value, data.observation.bytes, &identity) ||
            identity.st_dev != data.device || identity.st_ino != data.inode) {
            data.fail(status, Error::SealFailed); return 0;
        }
        std::array<std::byte, chunk_bytes> buffer;
        const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(
            data.observation.bytes - offset, std::min(output.size(), chunk_bytes)));
        std::size_t done = 0;
        while (done < amount) {
            if (!data.expected(Phase::Sealed, status)) return 0;
            const auto count = ::pread(data.fd.value, buffer.data() + done, amount - done,
                                       static_cast<off_t>(offset + done));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) { data.fail(status, Error::Io, count < 0 ? errno : EIO); return 0; }
            done += static_cast<std::size_t>(count);
        }
        data.boundary(PrivateCopyBoundaryForTest::BeforeReadCommit);
        std::lock_guard lock(data.control->mutex_);
        if (data.control->phase_ != Phase::Sealed) { status = data.control->failure_; return 0; }
        std::copy_n(buffer.begin(), done, output.begin());
        return done;
#endif
    } catch (...) { data.fail(status, Error::Io); return 0; }
}

PrivateContentMutationProbeForTest BootstrapPrivateContentForTest::probe_kernel_mutations_for_test() const {
    PrivateContentMutationProbeForTest result;
#if defined(__linux__)
    if (!impl_) return result;
    const auto& data = *impl_;
    const auto fd = data.fd.value;
    const auto bytes = data.observation.bytes;
    const std::byte changed{0x7f};
    errno = 0; result.write_denied = ::pwrite(fd, &changed, 1, 0) == -1 && errno == EPERM;
    errno = 0; result.grow_denied = ::ftruncate(fd, static_cast<off_t>(bytes + 1)) == -1 && errno == EPERM;
    // Empty files cannot shrink. A nonzero test fixture is required for this probe.
    if (bytes) { errno = 0; result.shrink_denied = ::ftruncate(fd, static_cast<off_t>(bytes - 1)) == -1 && errno == EPERM; }
    errno = 0;
    void* mapped = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    result.shared_write_map_denied = mapped == MAP_FAILED && errno == EPERM;
    if (mapped != MAP_FAILED) ::munmap(mapped, 4096);
    errno = 0; result.add_seal_denied = ::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE) == -1 && errno == EPERM;
    const int descriptor_flags = ::fcntl(fd, F_GETFD);
    result.close_on_exec = descriptor_flags >= 0 && (descriptor_flags & FD_CLOEXEC) != 0;
    result.seals_unchanged = sealed_file(fd, bytes);
#endif
    return result;
}
} // namespace stsync::desktop::test
