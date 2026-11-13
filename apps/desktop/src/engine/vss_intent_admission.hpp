#pragma once
#include "vss_intent_journal.hpp"
#include <memory>
#include <system_error>
#include <vector>
#include <cerrno>
#ifdef _WIN32
#include <aclapi.h>
#else
#include <dirent.h>
#include <sys/file.h>
#endif

namespace stsync::desktop { class OwnedHelperProcess; }
namespace stsync::desktop::detail {
// Cooperative task admission only. No source authority or automatic cleanup.
// The guard is retained until the worker drains, not merely until UI cancel.
class VssIntentAdmission final {
public:
    VssIntentAdmission(const VssIntentAdmission&) = delete;
    VssIntentAdmission& operator=(const VssIntentAdmission&) = delete;
    ~VssIntentAdmission() {
#ifdef _WIN32
        if (lock_ != INVALID_HANDLE_VALUE) CloseHandle(lock_);
        if (directory_ != INVALID_HANDLE_VALUE) CloseHandle(directory_);
#else
        if (lock_ >= 0) ::close(lock_);
        if (directory_ >= 0) ::close(directory_);
#endif
    }
    static std::shared_ptr<VssIntentAdmission> acquire(const std::filesystem::path& path, std::string& error) {
        error.clear();
        auto guard = std::shared_ptr<VssIntentAdmission>(new VssIntentAdmission);
        if (!path.is_absolute()) { error = "Recovery directory must be absolute"; return {}; }
        if (!guard->open_protected(path)) { error = "Recovery directory is unavailable or not protected"; return {}; }
        if (!guard->lock_and_check(path)) { error = "Recovery records are busy, incomplete, invalid or uninspectable"; return {}; }
        return guard;
    }
private:
    VssIntentAdmission() = default;
    friend class ::stsync::desktop::OwnedHelperProcess;
#ifdef _WIN32
    bool open_protected(const std::filesystem::path& path) {
        // Reject network/device paths before any filesystem side effect.
        const auto& name = path.native();
        if (name.size() < 3 || name[1] != L':' || (name[2] != L'\\' && name[2] != L'/')) return false;
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        if (!size || size > 65536) { CloseHandle(token); return false; }
        std::vector<unsigned char> storage(size);
        const BOOL got = GetTokenInformation(token, TokenUser, storage.data(), size, &size);
        CloseHandle(token);
        if (!got) return false;
        const auto user = reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid;
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = FILE_ALL_ACCESS;
        access.grfAccessMode = SET_ACCESS;
        access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_USER;
        access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user);
        PACL acl = nullptr;
        if (SetEntriesInAclW(1, &access, nullptr, &acl) != ERROR_SUCCESS) return false;
        SECURITY_DESCRIPTOR sd{};
        const bool prepared = InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) &&
            SetSecurityDescriptorOwner(&sd, user, FALSE) && SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) &&
            SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), &sd, FALSE};
        const BOOL created = prepared ? CreateDirectoryW(path.c_str(), &sa) : FALSE;
        const DWORD result = GetLastError();
        LocalFree(acl);
        if (!prepared || (!created && result != ERROR_ALREADY_EXISTS)) return false;
        directory_ = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (directory_ == INVALID_HANDLE_VALUE) return false;
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (!GetFileInformationByHandleEx(directory_, FileAttributeTagInfo, &tag, sizeof(tag)) ||
            !(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        wchar_t fs[16]{};
        if (!GetVolumeInformationByHandleW(directory_, nullptr, 0, nullptr, nullptr, nullptr, fs, 16) ||
            std::wstring_view(fs) != L"NTFS") return false;
        PSID owner = nullptr; PACL actual_acl = nullptr; PSECURITY_DESCRIPTOR actual = nullptr;
        if (GetSecurityInfo(directory_, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            &owner, nullptr, &actual_acl, nullptr, &actual) != ERROR_SUCCESS) return false;
        SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision = 0;
        bool valid = owner && EqualSid(owner, user) && actual_acl && actual_acl->AceCount == 1 &&
            GetSecurityDescriptorControl(actual, &control, &revision) && (control & SE_DACL_PROTECTED);
        void* ace = nullptr;
        if (valid && GetAce(actual_acl, 0, &ace)) {
            const auto* allow = static_cast<ACCESS_ALLOWED_ACE*>(ace);
            valid = allow->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
                !(allow->Header.AceFlags & INHERIT_ONLY_ACE) &&
                EqualSid(const_cast<DWORD*>(&allow->SidStart), user) && allow->Mask == FILE_ALL_ACCESS;
        } else valid = false;
        LocalFree(actual);
        return valid;
    }
    bool lock_and_check(const std::filesystem::path& path) {
        lock_ = CreateFileW((path / L".admission-lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (lock_ == INVALID_HANDLE_VALUE) return false;
        FILE_ATTRIBUTE_TAG_INFO lock_tag{};
        if (!GetFileInformationByHandleEx(lock_, FileAttributeTagInfo, &lock_tag, sizeof(lock_tag)) ||
            (lock_tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
        std::error_code ec;
        std::filesystem::directory_iterator iterator(path, ec), end;
        std::size_t count = 0;
        for (; !ec && iterator != end; iterator.increment(ec)) {
            if (++count > 4096) return false;
            if (iterator->path().filename() == L".admission-lock") continue;
            HANDLE file = CreateFileW(iterator->path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            FILE_ATTRIBUTE_TAG_INFO tag{}; LARGE_INTEGER size{}; char bytes[512]{}; DWORD read = 0;
            const bool valid = GetFileType(file) == FILE_TYPE_DISK &&
                GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag)) &&
                !(tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 512 &&
                ReadFile(file, bytes, static_cast<DWORD>(size.QuadPart), &read, nullptr) &&
                static_cast<LONGLONG>(read) == size.QuadPart && VssIntentJournal::has_complete_terminal_record(std::string_view(bytes, read));
            CloseHandle(file);
            if (!valid) return false;
        }
        return !ec;
    }
    HANDLE directory_{INVALID_HANDLE_VALUE}, lock_{INVALID_HANDLE_VALUE};
#else
    bool open_protected(const std::filesystem::path& path) {
        // Never repair permissions on an existing directory. Reject it instead.
        if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return false;
        directory_ = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        struct stat st{};
        return directory_ >= 0 && ::fstat(directory_, &st) == 0 && st.st_uid == ::geteuid() &&
            (st.st_mode & 0777) == 0700;
    }
    bool lock_and_check(const std::filesystem::path&) {
        lock_ = ::openat(directory_, ".admission-lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        struct stat lock_st{};
        if (lock_ < 0 || ::fstat(lock_, &lock_st) != 0 || !S_ISREG(lock_st.st_mode) ||
            lock_st.st_nlink != 1 || lock_st.st_uid != ::geteuid() || (lock_st.st_mode & 0777) != 0600 ||
            ::flock(lock_, LOCK_EX | LOCK_NB) != 0) return false;
        const int copy = ::dup(directory_);
        if (copy < 0) return false;
        DIR* stream = ::fdopendir(copy);
        if (!stream) { ::close(copy); return false; }
        bool valid = true; std::size_t count = 0;
        while (valid) {
            errno = 0;
            const auto* entry = ::readdir(stream);
            if (!entry) { valid = errno == 0; break; }
            const std::string_view name(entry->d_name);
            if (name == "." || name == ".." || name == ".admission-lock") continue;
            if (++count > 4096) { valid = false; break; }
            const int file = ::openat(directory_, entry->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            struct stat st{}; char bytes[512]{};
            valid = file >= 0 && ::fstat(file, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
                st.st_uid == ::geteuid() && (st.st_mode & 0077) == 0 && st.st_size > 0 && st.st_size <= 512;
            if (valid) {
                const auto got = ::read(file, bytes, sizeof(bytes));
                valid = got == st.st_size && VssIntentJournal::has_complete_terminal_record(std::string_view(bytes, static_cast<std::size_t>(got)));
            }
            if (file >= 0) ::close(file);
            if (!valid) break;
        }
        ::closedir(stream);
        return valid;
    }
    int directory_{-1}, lock_{-1};
#endif
};
} // namespace stsync::desktop::detail
