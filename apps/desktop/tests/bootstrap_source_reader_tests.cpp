#include "bootstrap_source_reader.hpp"
#include <test_support.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace stsync::desktop::test;
static_assert(!std::is_copy_constructible_v<BootstrapSourceEntry>);
static_assert(!std::is_copy_constructible_v<BootstrapSourceReadHandle>);
static_assert(!std::is_constructible_v<BootstrapSourceReadHandle, fs::path>);

#if defined(__linux__)
void require(bool condition, const std::string& detail = "fixture prerequisite failed") {
    if (!condition) throw std::runtime_error(detail);
}
struct Fixture {
    fs::path base, source, outside;
    Fixture() {
        std::string pattern = (fs::canonical(fs::temp_directory_path()) / "stsync-source-reader-XXXXXX").string();
        char* created = ::mkdtemp(pattern.data());
        require(created != nullptr, "Cannot create synthetic temporary root");
        base = created; source = base / "source"; outside = base / "outside";
        fs::create_directories(source); fs::create_directories(outside);
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(base, ignored); }
};
void write(const fs::path& path, const std::string& value) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(value.data(), static_cast<std::streamsize>(value.size()));
    require(out.good(), "Synthetic file write failed");
}
std::string read_fixture(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
std::unique_ptr<BootstrapSourceReader> reader(Fixture& f, SourceReaderTestHooks hooks = {},
                                             SourceReaderLimits limits = {},
                                             std::shared_ptr<std::atomic_bool> cancel = {}) {
    SourceReadStatus status;
    auto result = BootstrapSourceReader::open(f.source, status, std::move(cancel), limits, std::move(hooks));
    require(result != nullptr, status.detail);
    return result;
}
BootstrapSourceEntry find(BootstrapSourceReader& source, const std::string& path) {
    SourceReadStatus status;
    BootstrapSourceEntry entry;
    while (source.next(entry, status)) if (entry.relative_path() == path) return entry;
    throw std::runtime_error("Cannot discover " + path + ": " + status.detail);
}
std::unique_ptr<BootstrapSourceReadHandle> open_file(BootstrapSourceReader& source, const BootstrapSourceEntry& entry) {
    SourceReadStatus status;
    auto handle = source.open_file(entry, status);
    require(handle != nullptr, status.detail);
    STSYNC_CHECK(handle->measured_identity() == entry.identity());
    return handle;
}
std::string read_all(BootstrapSourceReadHandle& file, std::size_t bound = 64 * 1024) {
    std::array<std::byte, 150000> buffer;
    std::string result;
    SourceReadStatus status;
    for (;;) {
        const auto count = file.read(buffer, status);
        require(status.code == SourceReadError::None, status.detail);
        STSYNC_CHECK(count <= bound);
        if (count == 0) break;
        result.append(reinterpret_cast<const char*>(buffer.data()), count);
    }
    STSYNC_CHECK(file.verify(status));
    return result;
}
struct stat measured(const fs::path& path) {
    struct stat value{}; require(::stat(path.c_str(), &value) == 0); return value;
}
#define MTIME(value) ((value).st_mtim)
#define ATIME(value) ((value).st_atim)
#define CTIME(value) ((value).st_ctim)
void mutate_restore_mtime(const fs::path& path, const std::string& value) {
    const auto before = measured(path);
    // Real kernel timestamps, not injected metadata. Give even a coarse local
    // filesystem a distinct write time, then restore only the original mtime.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    write(path, value);
    const timespec times[2] = {ATIME(before), MTIME(before)};
    require(::utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
    const auto after = measured(path);
    require(before.st_size == after.st_size);
    require(MTIME(before).tv_sec == MTIME(after).tv_sec && MTIME(before).tv_nsec == MTIME(after).tv_nsec);
    require(CTIME(before).tv_sec != CTIME(after).tv_sec || CTIME(before).tv_nsec != CTIME(after).tv_nsec,
            "Test filesystem cannot demonstrate distinct native ctime");
}
struct Sentinel {
    fs::path path;
    struct stat before{};
    explicit Sentinel(Fixture& f) : path(f.outside / "sentinel") {
        write(path, "OUTSIDE MUST NOT BE READ OR WRITTEN");
        const timespec times[2] = {{631152000, 0}, {631152000, 0}};
        require(::utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
        const auto control_before = measured(path);
        require(read_fixture(path) == "OUTSIDE MUST NOT BE READ OR WRITTEN");
        const auto control_after = measured(path);
        require(ATIME(control_before).tv_sec != ATIME(control_after).tv_sec ||
                ATIME(control_before).tv_nsec != ATIME(control_after).tv_nsec,
                "Sentinel fixture requires observable atime: actual-read positive control failed");
        // Reset the same sentinel after calibration, before the reader/attack.
        // A noatime filesystem must report an unmet fixture prerequisite rather
        // than silently turning unchanged atime into evidence of no read.
        require(::utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
        before = measured(path);
    }
    void unchanged() const {
        const auto after = measured(path);
        // This fixture calibrated a real read on this exact inode, then reset
        // atime before the attack. Also check content, mtime and ctime. All data
        // is newly synthetic; the reader has no write API.
        STSYNC_CHECK_EQ(ATIME(after).tv_sec, ATIME(before).tv_sec);
        STSYNC_CHECK_EQ(ATIME(after).tv_nsec, ATIME(before).tv_nsec);
        STSYNC_CHECK_EQ(MTIME(after).tv_sec, MTIME(before).tv_sec);
        STSYNC_CHECK_EQ(CTIME(after).tv_sec, CTIME(before).tv_sec);
        STSYNC_CHECK_EQ(CTIME(after).tv_nsec, CTIME(before).tv_nsec);
        STSYNC_CHECK_EQ(read_fixture(path), std::string("OUTSIDE MUST NOT BE READ OR WRITTEN"));
    }
};

STSYNC_TEST(source_reader_positive_unicode_zero_and_bounded_chunks) {
    Fixture f;
    const std::string unicode = "\xe8\xb5\x84\xe6\x96\x99/\xf0\x9f\x8c\x9f.json";
    const std::string large(340123, 'x');
    write(f.source / unicode, "unicode contents"); write(f.source / "zero", ""); write(f.source / "large", large);
    auto source = reader(f, {}, {128, 1000000, 4093});
    std::map<std::string, std::string> actual;
    BootstrapSourceEntry entry; SourceReadStatus status;
    while (source->next(entry, status)) {
        STSYNC_CHECK(entry.identity().device == source->root_identity().device);
        if (entry.kind() == SourceEntryKind::Directory) continue;
        auto handle = open_file(*source, entry);
        actual.emplace(entry.relative_path(), read_all(*handle, 4093));
    }
    STSYNC_CHECK_EQ(status.code, SourceReadError::None);
    STSYNC_CHECK_EQ(actual.size(), std::size_t{3});
    STSYNC_CHECK_EQ(actual[unicode], std::string("unicode contents"));
    STSYNC_CHECK_EQ(actual["zero"], std::string{}); STSYNC_CHECK_EQ(actual["large"], large);
}

STSYNC_TEST(source_reader_renamed_root_stays_pinned_after_path_replacement) {
    Fixture f; Sentinel outside(f); write(f.source / "file", "PINNED");
    auto source = reader(f);
    const auto identity = source->root_identity();
    fs::rename(f.source, f.base / "old-root");
    fs::create_directory_symlink(f.outside, f.source);
    auto entry = find(*source, "file"); auto handle = open_file(*source, entry);
    STSYNC_CHECK_EQ(read_all(*handle), std::string("PINNED"));
    STSYNC_CHECK(source->root_identity() == identity); outside.unchanged();
}

STSYNC_TEST(source_reader_root_symlink_and_dotdot_are_rejected) {
    Fixture f; Sentinel outside(f);
    fs::create_directory_symlink(f.outside, f.base / "alias");
    SourceReadStatus status;
    auto source = BootstrapSourceReader::open(f.base / "alias", status);
    STSYNC_CHECK(!source); STSYNC_CHECK_EQ(status.code, SourceReadError::LinkOrSpecial);
    source = BootstrapSourceReader::open(f.base / "alias" / ".." / "source", status);
    STSYNC_CHECK(!source);
    source = BootstrapSourceReader::open("relative/path", status);
    STSYNC_CHECK(!source); STSYNC_CHECK_EQ(status.code, SourceReadError::InvalidArgument);
    outside.unchanged();
}

STSYNC_TEST(source_reader_root_component_swap_and_ancestor_swap_fail_closed) {
    for (const bool swap_ancestor : {false, true}) {
        Fixture f; Sentinel outside(f); fs::create_directories(f.source / "nested");
        const fs::path chosen = swap_ancestor ? f.source / "nested" : f.source;
        bool injected = false;
        SourceReaderTestHooks hooks;
        hooks.at_boundary = [&](SourceReaderHookPoint point, std::string_view path) {
            if (!injected && point == SourceReaderHookPoint::RootComponentDiscovered && path == chosen.string()) {
                injected = true; fs::rename(f.source, f.base / "old-source");
                fs::create_directory_symlink(f.outside, f.source);
            }
        };
        SourceReadStatus status;
        auto source = BootstrapSourceReader::open(chosen, status, {}, {}, std::move(hooks));
        STSYNC_CHECK(injected); STSYNC_CHECK(!source); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
        outside.unchanged();
    }
}

STSYNC_TEST(source_reader_discovery_link_and_directory_swaps_fail_closed) {
    for (const bool directory : {false, true}) {
      for (const auto boundary : {SourceReaderHookPoint::EntryDiscovered, SourceReaderHookPoint::BeforeDirectoryOpen}) {
        if (!directory && boundary == SourceReaderHookPoint::BeforeDirectoryOpen) continue;
        Fixture f; Sentinel outside(f);
        if (directory) fs::create_directories(f.source / "entry"); else write(f.source / "entry", "inside");
        bool injected = false;
        SourceReaderTestHooks hooks;
        hooks.at_boundary = [&](SourceReaderHookPoint point, std::string_view path) {
            if (!injected && point == boundary && path == "entry") {
                injected = true; fs::rename(f.source / "entry", f.base / "old-entry");
                fs::create_symlink(directory ? f.outside : outside.path, f.source / "entry");
            }
        };
        auto source = reader(f, hooks); BootstrapSourceEntry entry; SourceReadStatus status;
        STSYNC_CHECK(!source->next(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
        STSYNC_CHECK(injected); outside.unchanged();
      }
    }
}

STSYNC_TEST(source_reader_file_swap_before_and_after_open_never_reads_replacement) {
    for (const auto boundary : {SourceReaderHookPoint::BeforeFileOpen, SourceReaderHookPoint::AfterFileOpen}) {
        for (const bool link : {false, true}) {
            Fixture f; Sentinel outside(f); write(f.source / "file", "inside");
            bool injected = false;
            SourceReaderTestHooks hooks;
            hooks.at_boundary = [&](SourceReaderHookPoint point, std::string_view path) {
                if (!injected && point == boundary && path == "file") {
                    injected = true; fs::rename(f.source / "file", f.base / "old-file");
                    if (link) fs::create_symlink(outside.path, f.source / "file");
                    else write(f.source / "file", "substitute");
                }
            };
            auto source = reader(f, hooks); auto entry = find(*source, "file"); SourceReadStatus status;
            STSYNC_CHECK(!source->open_file(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
            STSYNC_CHECK(injected); outside.unchanged();
        }
    }
}

STSYNC_TEST(source_reader_retained_parent_and_ancestor_binding_replacements_rejected) {
    for (const bool symlink : {false, true}) {
        Fixture f; Sentinel outside(f); write(f.source / "a/b/file", "inside");
        auto source = reader(f); auto entry = find(*source, "a/b/file");
        auto handle = open_file(*source, entry);
        fs::rename(f.source / "a", f.base / "old-a");
        if (symlink) fs::create_directory_symlink(f.outside, f.source / "a");
        else write(f.source / "a/b/file", "replacement");
        SourceReadStatus status;
        STSYNC_CHECK(!source->open_file(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
        std::array<std::byte, 64> buffer; buffer.fill(std::byte{0x55});
        STSYNC_CHECK_EQ(handle->read(buffer, status), std::size_t{0});
        STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
        STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](std::byte x) { return x == std::byte{0x55}; }));
        BootstrapSourceEntry next; STSYNC_CHECK(!source->next(next, status));
        STSYNC_CHECK_EQ(status.code, SourceReadError::Changed); outside.unchanged();
    }
}

STSYNC_TEST(source_reader_links_special_files_and_hardlink_aliases_rejected) {
    for (const int kind : {0, 1, 2, 3}) {
        Fixture f; Sentinel outside(f);
        if (kind == 0) fs::create_symlink(outside.path, f.source / "entry");
        if (kind == 1) fs::create_directory_symlink(f.outside, f.source / "entry");
        if (kind == 2) require(::mkfifo((f.source / "entry").c_str(), 0600) == 0);
        if (kind == 3) { write(f.source / "entry", "hardlink"); fs::create_hard_link(f.source / "entry", f.outside / "alias"); }
        auto source = reader(f); BootstrapSourceEntry entry; SourceReadStatus status;
        STSYNC_CHECK(!source->next(entry, status));
        STSYNC_CHECK_EQ(status.code, kind == 3 ? SourceReadError::HardLink : SourceReadError::LinkOrSpecial);
        outside.unchanged();
    }
}

STSYNC_TEST(source_reader_same_length_write_with_restored_mtime_detected_at_open_and_read) {
    for (const auto boundary : {SourceReaderHookPoint::BeforeFileOpen, SourceReaderHookPoint::BeforeChunkRead,
                               SourceReaderHookPoint::AfterChunkRead}) {
        Fixture f; write(f.source / "file", "before"); bool injected = false;
        SourceReaderTestHooks hooks;
        hooks.at_boundary = [&](SourceReaderHookPoint point, std::string_view path) {
            if (!injected && point == boundary && path == "file") {
                injected = true; mutate_restore_mtime(f.source / "file", "after!");
            }
        };
        auto source = reader(f, hooks); auto entry = find(*source, "file"); SourceReadStatus status;
        auto handle = source->open_file(entry, status);
        if (boundary == SourceReaderHookPoint::BeforeFileOpen) STSYNC_CHECK(!handle);
        else {
            require(handle != nullptr, status.detail);
            std::array<std::byte, 64> buffer; buffer.fill(std::byte{0x55});
            STSYNC_CHECK_EQ(handle->read(buffer, status), std::size_t{0});
            STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](std::byte x) { return x == std::byte{0x55}; }));
            STSYNC_CHECK(!handle->verify(status));
        }
        STSYNC_CHECK(injected); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
    }
}

STSYNC_TEST(source_reader_final_verify_rejects_write_after_last_delivered_chunk) {
    Fixture f; write(f.source / "file", "before"); auto source = reader(f);
    auto entry = find(*source, "file"); auto handle = open_file(*source, entry);
    std::array<std::byte, 64> buffer; SourceReadStatus status;
    STSYNC_CHECK_EQ(handle->read(buffer, status), std::size_t{6});
    mutate_restore_mtime(f.source / "file", "after!");
    STSYNC_CHECK(!handle->verify(status)); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
}

STSYNC_TEST(source_reader_cancellation_before_open_discovery_and_during_chunk) {
    Fixture f; write(f.source / "file", std::string(100000, 'x'));
    auto cancel = std::make_shared<std::atomic_bool>(true); SourceReadStatus status;
    STSYNC_CHECK(!BootstrapSourceReader::open(f.source, status, cancel));
    STSYNC_CHECK_EQ(status.code, SourceReadError::Cancelled);
    cancel->store(false); auto source = reader(f, {}, {}, cancel); cancel->store(true);
    BootstrapSourceEntry entry; STSYNC_CHECK(!source->next(entry, status));
    STSYNC_CHECK_EQ(status.code, SourceReadError::Cancelled);
    for (const auto boundary : {SourceReaderHookPoint::BeforeFileOpen, SourceReaderHookPoint::BeforeChunkRead,
                               SourceReaderHookPoint::AfterChunkRead}) {
        cancel = std::make_shared<std::atomic_bool>(false);
        SourceReaderTestHooks hooks;
        hooks.at_boundary = [=](SourceReaderHookPoint point, std::string_view) { if (point == boundary) cancel->store(true); };
        source = reader(f, hooks, {}, cancel); entry = find(*source, "file");
        auto handle = source->open_file(entry, status);
        if (boundary == SourceReaderHookPoint::BeforeFileOpen) STSYNC_CHECK(!handle);
        else {
            require(handle != nullptr, status.detail);
            std::array<std::byte, 64> buffer; buffer.fill(std::byte{0x55});
            STSYNC_CHECK_EQ(handle->read(buffer, status), std::size_t{0});
            STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](std::byte x) { return x == std::byte{0x55}; }));
            cancel->store(false); STSYNC_CHECK(!handle->verify(status)); // Failure stays terminal.
        }
        STSYNC_CHECK_EQ(status.code, SourceReadError::Cancelled);
    }
}

STSYNC_TEST(source_reader_unit_injected_cross_device_policy_not_real_mount) {
    for (const bool directory : {false, true}) {
        Fixture f;
        if (directory) fs::create_directory(f.source / "entry"); else write(f.source / "entry", "file");
        const auto actual_device = static_cast<std::uint64_t>(measured(f.source).st_dev);
        SourceReaderTestHooks hooks;
        hooks.device_override = [=](std::string_view path) -> std::optional<std::uint64_t> {
            return path == "entry" ? std::optional<std::uint64_t>{actual_device ^ 1U} : std::nullopt;
        };
        auto source = reader(f, hooks); BootstrapSourceEntry entry; SourceReadStatus status;
        STSYNC_CHECK(!source->next(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::CrossDevice);
    }
}

STSYNC_TEST(source_reader_depth_entry_and_chunk_bounds) {
    Fixture f; write(f.source / "a/b/file", "file");
    auto source = reader(f, {}, {2, 100, 1}); BootstrapSourceEntry entry; SourceReadStatus status;
    STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(!source->next(entry, status));
    STSYNC_CHECK_EQ(status.code, SourceReadError::LimitExceeded);
    source = reader(f, {}, {128, 1, 1}); STSYNC_CHECK(source->next(entry, status));
    STSYNC_CHECK(!source->next(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::LimitExceeded);
    STSYNC_CHECK(!BootstrapSourceReader::open(f.source, status, {}, {128, 1, 1024 * 1024 + 1}));
    STSYNC_CHECK_EQ(status.code, SourceReadError::InvalidArgument);
}

STSYNC_TEST(source_reader_foreign_or_empty_entry_is_not_a_path_capability) {
    Fixture f; write(f.source / "file", "file");
    auto first = reader(f), second = reader(f); auto entry = find(*first, "file");
    SourceReadStatus status; BootstrapSourceEntry empty;
    STSYNC_CHECK(!first->open_file(empty, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::InvalidArgument);
    STSYNC_CHECK(!second->open_file(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::InvalidArgument);
}

STSYNC_TEST(source_reader_read_handle_owns_scope_after_reader_and_entry_destruction) {
    Fixture f; write(f.source / "a/file", "owned"); std::unique_ptr<BootstrapSourceReadHandle> handle;
    {
        auto source = reader(f); auto entry = find(*source, "a/file"); handle = open_file(*source, entry);
        auto moved = std::move(entry); STSYNC_CHECK(entry.relative_path().empty()); STSYNC_CHECK_EQ(moved.relative_path(), "a/file");
    }
    BootstrapSourceReadHandle moved(std::move(*handle)); handle.reset();
    STSYNC_CHECK_EQ(read_all(moved), std::string("owned"));
}

#if defined(__linux__)
std::size_t open_fd_count() {
    DIR* directory = ::opendir("/proc/self/fd"); require(directory != nullptr);
    std::size_t count = 0;
    while (const dirent* item = ::readdir(directory)) if (item->d_name[0] != '.') ++count;
    ::closedir(directory); return count;
}
STSYNC_TEST(source_reader_repeated_failures_and_early_destruction_release_all_descriptors) {
    Fixture f; Sentinel outside(f); write(f.source / "a/file", "file");
    const auto before = open_fd_count();
    for (int i = 0; i != 150; ++i) {
        {
            auto source = reader(f); auto entry = find(*source, "a/file"); auto handle = open_file(*source, entry);
            std::array<std::byte, 1> buffer; SourceReadStatus status; STSYNC_CHECK_EQ(handle->read(buffer, status), std::size_t{1});
        }
        {
            auto source = reader(f); auto entry = find(*source, "a/file");
            fs::rename(f.source / "a/file", f.source / "a/old");
            fs::create_symlink(outside.path, f.source / "a/file"); SourceReadStatus status;
            STSYNC_CHECK(!source->open_file(entry, status)); STSYNC_CHECK_EQ(status.code, SourceReadError::Changed);
            fs::remove(f.source / "a/file"); fs::rename(f.source / "a/old", f.source / "a/file");
        }
        {
            auto cancel = std::make_shared<std::atomic_bool>(false);
            auto source = reader(f, {}, {}, cancel); auto entry = find(*source, "a/file"); auto handle = open_file(*source, entry);
            cancel->store(true); SourceReadStatus status; STSYNC_CHECK(!handle->verify(status));
        }
    }
    STSYNC_CHECK_EQ(open_fd_count(), before); outside.unchanged();
}
#endif
#else
STSYNC_TEST(source_reader_native_platform_unavailable_fails_closed) {
    SourceReadStatus status;
    auto source = BootstrapSourceReader::open(fs::path("synthetic-unopened-source"), status);
    STSYNC_CHECK(!source); STSYNC_CHECK_EQ(status.code, SourceReadError::Unsupported);
}
#endif
} // namespace
