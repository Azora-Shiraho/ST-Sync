#pragma once
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#define STSYNC_JOURNAL_RESTORE_NOMINMAX
#endif
#include "vss_intent_record.hpp"
#include <filesystem>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef STSYNC_JOURNAL_RESTORE_NOMINMAX
#undef NOMINMAX
#undef STSYNC_JOURNAL_RESTORE_NOMINMAX
#endif

namespace stsync::desktop::detail {
// Diagnostic evidence, NEVER deletion/source authority. Files are immutable
// intents plus a terminal suffix. Even a completed file is not reused/deleted.
// Caller supplies a dedicated protected local directory outside the source.
// A crash, failed flush, or torn terminal write leaves an unresolved record.
class VssIntentJournal final {
public:
    VssIntentJournal() = default;
    VssIntentJournal(const VssIntentJournal&) = delete;
    VssIntentJournal& operator=(const VssIntentJournal&) = delete;
    ~VssIntentJournal() {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (file_ >= 0) ::close(file_);
#endif
    }
    bool begin(const std::filesystem::path& path, const VssSnapshotExpectation& ids) {
        if (attempted_ || !path.is_absolute() ||
            !valid_vss_intent_expectation(ids))
            return false;
        attempted_ = true;
        const auto record = pending_vss_intent_record(ids);
#ifdef _WIN32
        file_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return false;
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (GetFileType(file_) != FILE_TYPE_DISK ||
            !GetFileInformationByHandleEx(file_, FileAttributeTagInfo, &tag, sizeof(tag)) ||
            (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return false;
        if (!append(record)) return false;
#else
        file_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (file_ < 0 || !append(record)) return false;
        // Persist the directory entry too. No snapshot may be requested unless
        // both the new file and its containing directory have been flushed.
        const int parent = ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0) return false;
        const int flushed = ::fsync(parent);
        ::close(parent);
        if (flushed != 0) return false;
#endif
        ready_ = true;
        return true;
    }
    // Only the live owner may call this AFTER its native absence query. The
    // journal itself cannot validate the query and exposes no restored owner.
    bool record_confirmed_absent() {
        if (!ready_ || finished_) return false;
        finished_ = true; // No retry after an ambiguous or partial append.
        return append("CONFIRMED-ABSENT\n");
    }
    static bool has_complete_terminal_record(std::string_view bytes) {
        return has_complete_vss_intent_record(bytes);
    }
private:
    bool append(std::string_view bytes) {
#ifdef _WIN32
        DWORD written = 0;
        if (!WriteFile(file_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
            written != bytes.size()) return false;
        return FlushFileBuffers(file_) != 0;
#else
        const auto written = ::write(file_, bytes.data(), bytes.size());
        return written >= 0 && static_cast<std::size_t>(written) == bytes.size() && ::fsync(file_) == 0;
#endif
    }
    bool attempted_{}, ready_{}, finished_{};
#ifdef _WIN32
    HANDLE file_{INVALID_HANDLE_VALUE};
#else
    int file_{-1};
#endif
};
} // namespace stsync::desktop::detail
