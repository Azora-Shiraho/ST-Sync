#include "runtime/live_source_directory.hpp"
#include <algorithm>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif


namespace stsync::desktop {
struct LiveSourceDirectory::Impl final {
public:
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#else
        if (handle_ >= 0) ::close(handle_);
#endif
    }
    bool matches(const std::filesystem::path& path) const {
        if (path != path_ || !valid()) return false;
        const Impl current(path);
        if (!current.valid()) return false;
#ifdef _WIN32
        BY_HANDLE_FILE_INFORMATION a{}, b{};
        return GetFileInformationByHandle(handle_, &a) && GetFileInformationByHandle(current.handle_, &b) &&
            a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
            a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
#else
        struct stat a{}, b{};
        return ::fstat(handle_, &a) == 0 && ::fstat(current.handle_, &b) == 0 &&
            a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_nlink > 0;
#endif
    }
public:
    explicit Impl(const std::filesystem::path& path) : path_(path) {
#ifdef _WIN32
        // Reject network/device namespaces before opening. Denying delete
        // sharing is defense-in-depth, NOT a portable rename exclusion: modern
        // Windows may rename anyway. matches() must reject any replacement.
        const auto& name = path.native();
        if (name.size() < 3 || name[1] != L':' || (name[2] != L'\\' && name[2] != L'/')) return;
        handle_ = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
#else
        handle_ = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
#endif
    }
    bool valid() const {
#ifdef _WIN32
        BY_HANDLE_FILE_INFORMATION info{};
        return handle_ != INVALID_HANDLE_VALUE && GetFileType(handle_) == FILE_TYPE_DISK &&
            GetFileInformationByHandle(handle_, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
        struct stat info{};
        return handle_ >= 0 && ::fstat(handle_, &info) == 0 && S_ISDIR(info.st_mode) && info.st_nlink > 0;
#endif
    }
    const std::filesystem::path path_;
#ifdef _WIN32
    HANDLE handle_{INVALID_HANDLE_VALUE};
#else
    int handle_{-1};
#endif
};
LiveSourceDirectory::LiveSourceDirectory(const std::filesystem::path& path)
    : impl_(std::make_unique<Impl>(path)) {}
LiveSourceDirectory::~LiveSourceDirectory() = default;
std::shared_ptr<const LiveSourceDirectory> LiveSourceDirectory::capture(const std::filesystem::path& path) {
    if (!path.is_absolute()) return {};
    auto result = std::shared_ptr<LiveSourceDirectory>(new LiveSourceDirectory(path));
    if (!result->impl_->valid()) return {};
    return result;
}
std::optional<snapshot::SourceDirectoryIdentity> LiveSourceDirectory::native_identity() const {
#ifdef _WIN32
    if (!impl_ || !impl_->valid()) return {};
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(impl_->handle_, FileIdInfo, &info, sizeof(info))) return {};
    // Query the GUID form from the held object, not a drive letter mapping.
    const DWORD needed = GetFinalPathNameByHandleW(impl_->handle_, nullptr, 0, VOLUME_NAME_GUID);
    if (!needed || needed > 32768) return {};
    std::vector<wchar_t> path(static_cast<std::size_t>(needed) + 1);
    const DWORD count = GetFinalPathNameByHandleW(impl_->handle_, path.data(),
        static_cast<DWORD>(path.size()), VOLUME_NAME_GUID);
    if (!count || count >= path.size()) return {};
    const std::wstring actual(path.data(), count);
    const auto boundary = actual.find(L"}\\");
    if (boundary == std::wstring::npos) return {};
    snapshot::SourceDirectoryIdentity identity;
    identity.volume_guid_root = actual.substr(0, boundary + 2);
    identity.volume_serial = info.VolumeSerialNumber;
    std::copy_n(info.FileId.Identifier, identity.file_id.size(), identity.file_id.begin());
    if (!snapshot::same_source_directory_identity(identity, identity)) return {};
    FILE_ID_INFO again{};
    if (!impl_->valid() || !GetFileInformationByHandleEx(impl_->handle_, FileIdInfo, &again, sizeof(again)) ||
        again.VolumeSerialNumber != info.VolumeSerialNumber ||
        !std::equal(identity.file_id.begin(), identity.file_id.end(), again.FileId.Identifier)) return {};
    return identity;
#else
    return {};
#endif
}
bool LiveSourceDirectory::matches(const std::filesystem::path& path) const {
    return impl_->matches(path);
}
}
