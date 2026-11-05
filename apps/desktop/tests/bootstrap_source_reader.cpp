#include "bootstrap_source_reader.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#define STSYNC_SOURCE_READER_POSIX 1
#endif

namespace stsync::desktop::test {
namespace {
bool fail(SourceReadStatus& status, SourceReadError code, std::string detail) {
    status = {code, std::move(detail)};
    return false;
}
struct ReaderState {
    std::shared_ptr<std::atomic_bool> cancelled;
    SourceReaderLimits limits;
    SourceReaderTestHooks hooks;
    SourceNativeIdentity root_identity;
    bool cancellation(SourceReadStatus& status) const {
        return cancelled->load(std::memory_order_relaxed)
            ? fail(status, SourceReadError::Cancelled, "Source read cancelled") : true;
    }
    void hook(SourceReaderHookPoint point, std::string_view path) const {
        if (hooks.at_boundary) hooks.at_boundary(point, path);
    }
    bool device(const SourceNativeIdentity& identity, std::string_view path,
                SourceReadStatus& status) const {
        const auto injected = hooks.device_override ? hooks.device_override(path) : std::nullopt;
        // Fault injection may add a denial, never mask a physical mismatch.
        return identity.device == root_identity.device && (!injected || *injected == root_identity.device)
            ? true : fail(status, SourceReadError::CrossDevice, "Cross-device source traversal rejected");
    }
};
#if defined(STSYNC_SOURCE_READER_POSIX)
struct Fd {
    int value{-1};
    Fd() = default;
    explicit Fd(int fd) : value(fd) {}
    ~Fd() { if (value >= 0) ::close(value); }
    Fd(Fd&& other) noexcept : value(std::exchange(other.value, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value >= 0) ::close(value); value = std::exchange(other.value, -1); }
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
SourceNativeIdentity identity(const struct stat& st) {
    SourceNativeIdentity result;
    result.device = static_cast<std::uint64_t>(st.st_dev);
    result.inode = static_cast<std::uint64_t>(st.st_ino);
    result.size = static_cast<std::uint64_t>(st.st_size);
    result.links = static_cast<std::uint64_t>(st.st_nlink);
    result.mode = static_cast<std::uint64_t>(st.st_mode);
    result.mtime_seconds = st.st_mtim.tv_sec; result.mtime_nanoseconds = st.st_mtim.tv_nsec;
    result.ctime_seconds = st.st_ctim.tv_sec; result.ctime_nanoseconds = st.st_ctim.tv_nsec;
    return result;
}
bool same_object(const SourceNativeIdentity& a, const SourceNativeIdentity& b) {
    return a.device == b.device && a.inode == b.inode && a.mode == b.mode;
}
bool stat_fd(int fd, SourceNativeIdentity& output, SourceReadStatus& status) {
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0)
        return fail(status, SourceReadError::Io, "Cannot measure retained source handle");
    output = identity(st);
    return true;
}
bool stat_child(int fd, const std::string& name, SourceNativeIdentity& output, SourceReadStatus& status) {
    struct stat st{};
    if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || st.st_size < 0)
        return fail(status, SourceReadError::Changed, "Discovered source entry disappeared or is inaccessible");
    output = identity(st);
    return true;
}
struct Directory {
    Fd fd;
    SourceNativeIdentity measured;
    std::shared_ptr<Directory> parent;
    std::string name;
    std::string relative;
};
bool check_directory(const std::shared_ptr<Directory>& directory, const ReaderState& state,
                     SourceReadStatus& status) {
    for (auto node = directory; node; node = node->parent) {
        if (!state.cancellation(status)) return false;
        SourceNativeIdentity current;
        if (!stat_fd(node->fd.value, current, status)) return false;
        if (!same_object(current, node->measured))
            return fail(status, SourceReadError::Changed, "Retained directory identity changed");
        if (!state.device(current, node->relative, status)) return false;
        if (node->parent) {
            if (!stat_child(node->parent->fd.value, node->name, current, status)) return false;
            if (!same_object(current, node->measured))
                return fail(status, SourceReadError::Changed, "Discovered directory binding changed");
        }
    }
    return true;
}
bool check_file(const std::shared_ptr<Directory>& parent, const std::string& name,
                const SourceNativeIdentity& measured, int fd, const ReaderState& state,
                SourceReadStatus& status) {
    if (!check_directory(parent, state, status)) return false;
    SourceNativeIdentity current;
    if (!stat_fd(fd, current, status)) return false;
    if (current != measured)
        return fail(status, SourceReadError::Changed, "Retained file identity or metadata changed");
    if (!stat_child(parent->fd.value, name, current, status)) return false;
    if (current != measured)
        return fail(status, SourceReadError::Changed, "Discovered file binding changed");
    return state.cancellation(status);
}
struct DirectoryStream {
    std::shared_ptr<Directory> directory;
    DIR* stream{};
    explicit DirectoryStream(std::shared_ptr<Directory> value) : directory(std::move(value)) {
        Fd copy(::fcntl(directory->fd.value, F_DUPFD_CLOEXEC, 0));
        if (copy.value >= 0) {
            stream = ::fdopendir(copy.value);
            if (stream) copy.value = -1;
        }
    }
    ~DirectoryStream() { if (stream) ::closedir(stream); }
    DirectoryStream(DirectoryStream&& other) noexcept
        : directory(std::move(other.directory)), stream(std::exchange(other.stream, nullptr)) {}
    DirectoryStream& operator=(DirectoryStream&&) = delete;
    DirectoryStream(const DirectoryStream&) = delete;
    DirectoryStream& operator=(const DirectoryStream&) = delete;
};
#endif
} // namespace

struct BootstrapSourceEntry::Impl {
    std::shared_ptr<ReaderState> state;
    SourceNativeIdentity measured;
    SourceEntryKind kind{SourceEntryKind::File};
    std::string name, relative;
#if defined(STSYNC_SOURCE_READER_POSIX)
    std::shared_ptr<Directory> parent;
#endif
};
struct BootstrapSourceReader::Impl {
    std::shared_ptr<ReaderState> state;
    SourceReadStatus failure;
    std::uint64_t entries{};
#if defined(STSYNC_SOURCE_READER_POSIX)
    std::shared_ptr<Directory> root;
    std::vector<DirectoryStream> stack;
#endif
};
struct BootstrapSourceReadHandle::Impl {
    std::shared_ptr<ReaderState> state;
    SourceNativeIdentity measured;
    std::string name, relative;
    SourceReadStatus failure;
    std::uint64_t offset{};
#if defined(STSYNC_SOURCE_READER_POSIX)
    Fd fd;
    std::shared_ptr<Directory> parent;
#endif
};

BootstrapSourceEntry::BootstrapSourceEntry() = default;
BootstrapSourceEntry::~BootstrapSourceEntry() = default;
BootstrapSourceEntry::BootstrapSourceEntry(BootstrapSourceEntry&&) noexcept = default;
BootstrapSourceEntry& BootstrapSourceEntry::operator=(BootstrapSourceEntry&&) noexcept = default;
std::string_view BootstrapSourceEntry::relative_path() const { return m_impl ? m_impl->relative : std::string_view{}; }
SourceEntryKind BootstrapSourceEntry::kind() const { return m_impl ? m_impl->kind : SourceEntryKind::File; }
const SourceNativeIdentity& BootstrapSourceEntry::identity() const {
    static const SourceNativeIdentity empty;
    return m_impl ? m_impl->measured : empty;
}
BootstrapSourceReader::BootstrapSourceReader(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
BootstrapSourceReader::~BootstrapSourceReader() = default;
const SourceNativeIdentity& BootstrapSourceReader::root_identity() const { return m_impl->state->root_identity; }

std::unique_ptr<BootstrapSourceReader> BootstrapSourceReader::open(
    const std::filesystem::path& absolute_root, SourceReadStatus& status,
    std::shared_ptr<std::atomic_bool> cancelled, SourceReaderLimits limits, SourceReaderTestHooks hooks) {
    status = {};
#if !defined(STSYNC_SOURCE_READER_POSIX)
    (void)absolute_root; (void)cancelled; (void)limits; (void)hooks;
    fail(status, SourceReadError::Unsupported, "Native handle-bound source reader is unavailable on this platform");
    return {};
#else
    const std::string path = absolute_root.native();
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos ||
        path.size() > 32768 || limits.maximum_depth == 0 || limits.maximum_depth > 1024 ||
        limits.maximum_entries == 0 || limits.maximum_chunk_bytes == 0 || limits.maximum_chunk_bytes > 1024 * 1024) {
        fail(status, SourceReadError::InvalidArgument, "Invalid absolute root or reader limits"); return {};
    }
    auto impl = std::make_unique<Impl>();
    impl->state = std::make_shared<ReaderState>();
    auto& state = *impl->state;
    state.cancelled = cancelled ? std::move(cancelled) : std::make_shared<std::atomic_bool>(false);
    state.limits = limits; state.hooks = std::move(hooks);
    if (!state.cancellation(status)) return {};
    auto current = std::make_shared<Directory>();
    current->fd = Fd(::open("/", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (current->fd.value < 0 || !stat_fd(current->fd.value, current->measured, status)) {
        fail(status, SourceReadError::Io, "Cannot anchor root walk"); return {};
    }
    auto check_walk = [&]() {
        for (auto node = current; node && node->parent; node = node->parent) {
            SourceNativeIdentity binding;
            if (!state.cancellation(status) ||
                !stat_child(node->parent->fd.value, node->name, binding, status)) return false;
            if (!same_object(binding, node->measured))
                return fail(status, SourceReadError::Changed, "Root ancestor changed during handle walk");
        }
        return true;
    };
    std::size_t begin = 1, root_depth = 0;
    while (begin < path.size()) {
        const auto end = path.find('/', begin);
        const std::string name = path.substr(begin, end == std::string::npos ? end : end - begin);
        if (name.empty() || name == "." || name == "..") {
            fail(status, SourceReadError::InvalidArgument, "Root contains non-canonical components"); return {};
        }
        if (++root_depth > 256) { fail(status, SourceReadError::LimitExceeded, "Root walk depth exceeded"); return {}; }
        if (!state.cancellation(status) || !check_walk()) return {};
        SourceNativeIdentity discovered;
        if (!stat_child(current->fd.value, name, discovered, status)) return {};
        if (!S_ISDIR(discovered.mode)) { fail(status, SourceReadError::LinkOrSpecial, "Root walk requires native directories"); return {}; }
        state.hook(SourceReaderHookPoint::RootComponentDiscovered, path.substr(0, end));
        if (!state.cancellation(status) || !check_walk()) return {};
        Fd child(::openat(current->fd.value, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        SourceNativeIdentity opened;
        if (child.value < 0 || !stat_fd(child.value, opened, status) || !same_object(discovered, opened)) {
            fail(status, SourceReadError::Changed, "Root directory changed during handle walk"); return {};
        }
        // Recheck the parent binding without following links before retaining the child.
        SourceNativeIdentity rebound;
        if (!stat_child(current->fd.value, name, rebound, status) || !same_object(discovered, rebound)) {
            fail(status, SourceReadError::Changed, "Root component binding changed"); return {};
        }
        auto next = std::make_shared<Directory>();
        next->fd = std::move(child); next->measured = opened;
        next->parent = current; next->name = name;
        current = std::move(next);
        if (!check_walk()) return {};
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    if (!check_walk()) return {};
    impl->root = std::move(current);
    // The initial absolute walk is checked, then the retained root becomes the
    // anchor. Renaming its old pathname later must not redirect the reader.
    impl->root->parent.reset(); impl->root->name.clear();
    if (!stat_fd(impl->root->fd.value, impl->root->measured, status)) return {};
    state.root_identity = impl->root->measured;
    impl->stack.emplace_back(impl->root);
    if (!impl->stack.back().stream) { fail(status, SourceReadError::Io, "Cannot enumerate pinned source root"); return {}; }
    return std::unique_ptr<BootstrapSourceReader>(new BootstrapSourceReader(std::move(impl)));
#endif
}

bool BootstrapSourceReader::next(BootstrapSourceEntry& output, SourceReadStatus& status) {
    output = BootstrapSourceEntry{}; status = {};
#if !defined(STSYNC_SOURCE_READER_POSIX)
    return fail(status, SourceReadError::Unsupported, "Native source reader unavailable");
#else
    auto& impl = *m_impl;
    if (impl.failure.code != SourceReadError::None) { status = impl.failure; return false; }
    auto stop = [&]() { impl.failure = status; impl.stack.clear(); return false; };
    while (!impl.stack.empty()) {
        auto& frame = impl.stack.back();
        if (!check_directory(frame.directory, *impl.state, status)) return stop();
        errno = 0;
        const dirent* item = ::readdir(frame.stream);
        if (!item) {
            if (errno != 0) { fail(status, SourceReadError::Io, "Directory enumeration failed"); return stop(); }
            impl.stack.pop_back(); continue;
        }
        const std::string name = item->d_name;
        if (name == "." || name == "..") continue;
        if (name.empty() || name.find('/') != std::string::npos) {
            fail(status, SourceReadError::InvalidArgument, "Invalid native entry name"); return stop();
        }
        if (++impl.entries > impl.state->limits.maximum_entries) {
            fail(status, SourceReadError::LimitExceeded, "Source entry bound exceeded"); return stop();
        }
        const auto parent = frame.directory;
        auto entry = std::make_unique<BootstrapSourceEntry::Impl>();
        entry->state = impl.state; entry->parent = parent; entry->name = name;
        entry->relative = parent->relative.empty() ? name : parent->relative + '/' + name;
        if (!stat_child(parent->fd.value, name, entry->measured, status)) return stop();
        const auto& measured = entry->measured;
        if (!S_ISDIR(measured.mode) && !S_ISREG(measured.mode)) {
            fail(status, SourceReadError::LinkOrSpecial, "Source links and special files are unsupported"); return stop();
        }
        if (!impl.state->device(measured, entry->relative, status)) return stop();
        if (S_ISREG(measured.mode) && measured.links != 1) {
            fail(status, SourceReadError::HardLink, "Multiply-linked regular source file rejected"); return stop();
        }
        impl.state->hook(SourceReaderHookPoint::EntryDiscovered, entry->relative);
        if (!check_directory(parent, *impl.state, status)) return stop();
        SourceNativeIdentity rebound;
        if (!stat_child(parent->fd.value, name, rebound, status) || rebound != measured) {
            fail(status, SourceReadError::Changed, "Source entry changed during discovery"); return stop();
        }
        if (S_ISDIR(measured.mode)) {
            if (impl.stack.size() >= impl.state->limits.maximum_depth) {
                fail(status, SourceReadError::LimitExceeded, "Source depth bound exceeded"); return stop();
            }
            impl.state->hook(SourceReaderHookPoint::BeforeDirectoryOpen, entry->relative);
            if (!impl.state->cancellation(status)) return stop();
            auto directory = std::make_shared<Directory>();
            directory->fd = Fd(::openat(parent->fd.value, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
            SourceNativeIdentity opened;
            if (directory->fd.value < 0 || !stat_fd(directory->fd.value, opened, status) || opened != measured) {
                fail(status, SourceReadError::Changed, "Source directory changed while opening"); return stop();
            }
            directory->measured = opened; directory->parent = parent;
            directory->name = name; directory->relative = entry->relative;
            if (!check_directory(directory, *impl.state, status)) return stop();
            impl.stack.emplace_back(std::move(directory));
            if (!impl.stack.back().stream) { fail(status, SourceReadError::Io, "Cannot enumerate pinned source directory"); return stop(); }
            entry->kind = SourceEntryKind::Directory;
        }
        output.m_impl = std::move(entry);
        return true;
    }
    return false;
#endif
}

std::unique_ptr<BootstrapSourceReadHandle> BootstrapSourceReader::open_file(
    const BootstrapSourceEntry& entry, SourceReadStatus& status) const {
    status = {};
#if !defined(STSYNC_SOURCE_READER_POSIX)
    (void)entry; fail(status, SourceReadError::Unsupported, "Native source reader unavailable"); return {};
#else
    if (!entry.m_impl || entry.m_impl->state != m_impl->state || entry.m_impl->kind != SourceEntryKind::File) {
        fail(status, SourceReadError::InvalidArgument, "Entry does not belong to this reader or is not a file"); return {};
    }
    const auto& source = *entry.m_impl;
    auto& state = *m_impl->state;
    if (!check_directory(source.parent, state, status)) return {};
    if (!state.device(source.measured, source.relative, status)) return {};
    SourceNativeIdentity bound;
    if (!stat_child(source.parent->fd.value, source.name, bound, status) || bound != source.measured) {
        fail(status, SourceReadError::Changed, "Discovered source file changed before open"); return {};
    }
    // Inject at the actual stat/open boundary: openat flags and the retained
    // handle's fstat, not a later pathname reopen, must close this race.
    state.hook(SourceReaderHookPoint::BeforeFileOpen, source.relative);
    if (!state.cancellation(status)) return {};
    auto file = std::make_unique<BootstrapSourceReadHandle::Impl>();
    file->fd = Fd(::openat(source.parent->fd.value, source.name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (file->fd.value < 0) { fail(status, SourceReadError::Changed, "Source file could not be opened without following links"); return {}; }
    file->state = source.state; file->measured = source.measured; file->name = source.name;
    file->relative = source.relative; file->parent = source.parent;
    state.hook(SourceReaderHookPoint::AfterFileOpen, source.relative);
    if (!check_file(file->parent, file->name, file->measured, file->fd.value, state, status)) return {};
    return std::unique_ptr<BootstrapSourceReadHandle>(new BootstrapSourceReadHandle(std::move(file)));
#endif
}

BootstrapSourceReadHandle::BootstrapSourceReadHandle(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
BootstrapSourceReadHandle::~BootstrapSourceReadHandle() = default;
BootstrapSourceReadHandle::BootstrapSourceReadHandle(BootstrapSourceReadHandle&&) noexcept = default;
BootstrapSourceReadHandle& BootstrapSourceReadHandle::operator=(BootstrapSourceReadHandle&&) noexcept = default;
const SourceNativeIdentity& BootstrapSourceReadHandle::measured_identity() const {
    static const SourceNativeIdentity empty;
    return m_impl ? m_impl->measured : empty;
}
bool BootstrapSourceReadHandle::verify(SourceReadStatus& status) {
    status = {};
    if (!m_impl) return fail(status, SourceReadError::InvalidArgument, "Empty read handle");
    if (m_impl->failure.code != SourceReadError::None) { status = m_impl->failure; return false; }
#if !defined(STSYNC_SOURCE_READER_POSIX)
    return fail(status, SourceReadError::Unsupported, "Native source reader unavailable");
#else
    auto& file = *m_impl;
    if (!check_file(file.parent, file.name, file.measured, file.fd.value, *file.state, status)) {
        file.failure = status; file.fd = Fd{}; return false;
    }
    return true;
#endif
}
std::size_t BootstrapSourceReadHandle::read(std::span<std::byte> output, SourceReadStatus& status) {
    if (!verify(status)) return 0;
#if !defined(STSYNC_SOURCE_READER_POSIX)
    (void)output; return 0;
#else
    auto& file = *m_impl;
    if (output.empty()) {
        fail(status, SourceReadError::InvalidArgument, "Read buffer must not be empty");
        file.failure = status; file.fd = Fd{}; return 0;
    }
    file.state->hook(SourceReaderHookPoint::BeforeChunkRead, file.relative);
    if (!verify(status)) return 0;
    const auto remaining = file.measured.size - file.offset;
    const std::size_t amount = static_cast<std::size_t>(std::min<std::uint64_t>(
        remaining, std::min(output.size(), file.state->limits.maximum_chunk_bytes)));
    std::vector<std::byte> scratch(amount);
    ssize_t count = 0;
    if (amount != 0) {
        do {
            if (!file.state->cancellation(status)) {
                file.failure = status; file.fd = Fd{}; return 0;
            }
            count = ::read(file.fd.value, scratch.data(), scratch.size());
        } while (count < 0 && errno == EINTR);
    }
    file.state->hook(SourceReaderHookPoint::AfterChunkRead, file.relative);
    if (!verify(status)) return 0;
    if (count < 0 || (count == 0 && amount != 0)) {
        fail(status, SourceReadError::Io, "Source file read failed or reached an unexpected end");
        file.failure = status; file.fd = Fd{}; return 0;
    }
    const auto bytes = static_cast<std::size_t>(count);
    std::copy_n(scratch.begin(), bytes, output.begin());
    file.offset += bytes;
    return bytes;
#endif
}
} // namespace stsync::desktop::test
