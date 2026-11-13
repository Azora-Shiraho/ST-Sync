#pragma once
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#define STSYNC_JOURNAL_RESTORE_NOMINMAX
#endif
#include "vss_snapshot_inspection.hpp"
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
            !valid_expectation(ids))
            return false;
        attempted_ = true;
        std::string record = "STSYNC-VSS-INTENT-1\n";
        for (const auto& id : {ids.snapshot, ids.snapshot_set, ids.provider}) {
            for (const auto b : id) { record += hex[b >> 4]; record += hex[b & 15]; }
            record += '\n';
        }
        for (const auto c : ids.original_volume) record += static_cast<char>(c);
        record += "\nPENDING\n";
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
        // Strict parsing is only for display; NOT sufficient to recover access.
        constexpr std::string_view prefix = "STSYNC-VSS-INTENT-1\n";
        constexpr std::string_view suffix = "\nPENDING\nCONFIRMED-ABSENT\n";
        constexpr std::size_t volume_length = 49;
        if (bytes.size() != prefix.size() + 3 * 33 + volume_length + suffix.size() ||
            !bytes.starts_with(prefix) || !bytes.ends_with(suffix)) return false;
        VssSnapshotExpectation ids;
        std::size_t p = prefix.size();
        for (auto* id : {&ids.snapshot, &ids.snapshot_set, &ids.provider}) {
            for (auto& b : *id) {
                const auto hi = std::string_view(hex).find(bytes[p++]);
                const auto lo = std::string_view(hex).find(bytes[p++]);
                if (hi == std::string_view::npos || lo == std::string_view::npos) return false;
                b = static_cast<std::uint8_t>((hi << 4) | lo);
            }
            if (bytes[p++] != '\n') return false;
        }
        for (std::size_t i = 0; i < volume_length; ++i) ids.original_volume += static_cast<wchar_t>(bytes[p++]);
        return valid_expectation(ids);
    }
private:
    static bool valid_expectation(const VssSnapshotExpectation& ids) {
        for (const auto& id : {ids.snapshot, ids.snapshot_set, ids.provider}) {
            bool nonzero = false;
            for (const auto b : id) nonzero = nonzero || b != 0;
            if (!nonzero) return false;
        }
        const auto& v = ids.original_volume;
        if (v.size() != 49 || v.substr(0, 11) != L"\\\\?\\Volume{" || v.substr(47) != L"}\\") return false;
        for (std::size_t i = 11; i < 47; ++i) {
            const auto p = i - 11;
            const auto c = v[i];
            if (p == 8 || p == 13 || p == 18 || p == 23) { if (c != L'-') return false; }
            else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'))) return false;
        }
        return true;
    }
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
    static constexpr char hex[] = "0123456789abcdef";
    bool attempted_{}, ready_{}, finished_{};
#ifdef _WIN32
    HANDLE file_{INVALID_HANDLE_VALUE};
#else
    int file_{-1};
#endif
};
} // namespace stsync::desktop::detail
