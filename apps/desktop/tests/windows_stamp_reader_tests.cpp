#include "windows_stamp_reader.hpp"
#include <test_support.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace {
using namespace stsync::desktop::test;
using Error = WindowsStampError;
using InspectionError = WindowsSourceInspectionError;

// Entirely synthetic policy tests, including on Windows. Handles are monotonically
// assigned integers. These tests do not establish NTFS or native race behavior.
struct FakeBackend final : WindowsStampBackendForTest {
    struct Handle {
        bool directory{};
        std::wstring name;
        std::string contents;
        std::size_t offset{}, inspections{};
    };
    enum class Fault { None, Fail, Cancel, Throw, OutOfMemory, NullHandle, InvalidHandle };
    std::map<std::uintptr_t, Handle> live;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    std::vector<std::string> operations;
    std::uintptr_t next{1};
    std::size_t fault_at{}, peak{}, created{}, closed{}, invalid_closes{}, leaf_opens{}, bucket_opens{};
    Fault fault{Fault::None};
    std::string contents{"{\"kind\":\"file\",\"path\":\"data/x\"}"};
    std::size_t chunk_limit{4096};
    std::optional<std::int64_t> reported_size;
    bool overreport_read{}, omit_observation{};
    std::function<void(const Handle&, WindowsSourceMetadataSample&)> change;
    std::optional<InspectionError> inspection_error;
    bool tick(const char* operation) {
        operations.emplace_back(operation);
        if (operations.size() != fault_at) return false;
        if (fault == Fault::Throw) throw std::runtime_error("Injected backend exception");
        if (fault == Fault::OutOfMemory) throw std::bad_alloc();
        if (fault == Fault::Cancel) cancelled->store(true);
        return fault == Fault::Fail;
    }
    std::uintptr_t allocate(bool directory, std::wstring_view name) {
        const auto handle = next++;
        live.emplace(handle, Handle{directory, std::wstring(name), directory ? std::string{} : contents, 0, 0});
        ++created; peak = std::max(peak, live.size());
        return handle;
    }
    std::uintptr_t opened(bool directory, std::wstring_view name, bool failed, WindowsStampStatus& status) {
        if (operations.size() == fault_at && fault == Fault::NullHandle) return 0;
        if (operations.size() == fault_at && fault == Fault::InvalidHandle)
            return std::numeric_limits<std::uintptr_t>::max();
        if (failed) status = {Error::Open, 123, "Injected open failure with owned handle"};
        return allocate(directory, name); // Nonzero error handles must still be closed.
    }
    std::uintptr_t open_drive(wchar_t letter, WindowsStampStatus& status) override {
        STSYNC_CHECK(letter == L'C' || letter == L'c');
        const bool failed = tick("drive");
        return opened(true, L"drive", failed, status);
    }
    bool local_ntfs(std::uintptr_t handle, WindowsStampStatus& status) override {
        STSYNC_CHECK(live.contains(handle));
        if (tick("local")) { status = {Error::Unsupported, 124, "Injected filesystem rejection"}; return false; }
        return true;
    }
    std::uintptr_t open_child(std::uintptr_t parent, std::wstring_view name, bool directory,
                              WindowsStampStatus& status) override {
        STSYNC_CHECK(live.contains(parent));
        STSYNC_CHECK(live.at(parent).directory);
        STSYNC_CHECK(!name.empty() && name.find_first_of(L"\\/:") == name.npos);
        const bool failed = tick(directory ? "directory" : "leaf");
        if (directory && name.size() == 2) ++bucket_opens;
        if (!directory) { ++leaf_opens; STSYNC_CHECK(name.size() == 64); }
        return opened(directory, name, failed, status);
    }
    WindowsSourceInspectionResult inspect(std::uintptr_t handle, std::optional<std::uint64_t> volume,
                                          const std::atomic_bool* cancellation) override {
        STSYNC_CHECK(cancellation == cancelled.get());
        STSYNC_CHECK(live.contains(handle));
        const bool failed = tick("inspect");
        if (failed || inspection_error) {
            WindowsSourceInspectionStatus status;
            status.code = inspection_error.value_or(InspectionError::QueryFailed);
            status.native_error = 125;
            return {status, {}};
        }
        if (omit_observation) return {};
        auto& item = live.at(handle); ++item.inspections;
        WindowsSourceMetadataSample sample;
        sample.file_type = windows_source_metadata::file_type_disk;
        sample.id.volume_serial_number = 42;
        sample.id.file_id[0] = static_cast<std::uint8_t>(handle & 255);
        sample.id.file_id[1] = static_cast<std::uint8_t>((handle >> 8) & 255);
        sample.standard = {65536, item.directory ? 0 : reported_size.value_or(static_cast<std::int64_t>(item.contents.size())), 1, false, item.directory};
        sample.basic = {10, 20, 30, 40, item.directory ? windows_source_metadata::attribute_directory : 0};
        sample.attribute_tag.attributes = sample.basic.attributes;
        if (change) change(item, sample);
        if (volume && sample.id.volume_serial_number != *volume) {
            WindowsSourceInspectionStatus status; status.code = InspectionError::VolumeMismatch;
            return {status, {}};
        }
        return {{}, WindowsSourceObservation{sample, sample}};
    }
    bool read(std::uintptr_t handle, std::span<char> bytes, std::size_t& count, WindowsStampStatus& status) override {
        STSYNC_CHECK(live.contains(handle));
        if (tick("read")) { status = {Error::Read, 126, "Injected read failure"}; return false; }
        auto& item = live.at(handle);
        STSYNC_CHECK(!item.directory);
        const auto actual = std::min({bytes.size(), chunk_limit, item.contents.size() - item.offset});
        std::copy_n(item.contents.data() + item.offset, actual, bytes.data());
        item.offset += actual;
        count = overreport_read ? bytes.size() + 1 : actual;
        return true;
    }
    void close(std::uintptr_t handle) noexcept override {
        if (live.erase(handle) != 1) ++invalid_closes;
        else ++closed;
    }
};
std::string key_for(unsigned bucket = 0) {
    constexpr char hex[] = "0123456789abcdef";
    std::string key(64, 'a'); key[0] = hex[(bucket >> 4) & 15]; key[1] = hex[bucket & 15]; return key;
}
std::unique_ptr<WindowsStampReader> open_reader(const std::shared_ptr<FakeBackend>& fake, WindowsStampStatus& status,
                                               std::wstring_view root = L"C:\\snapshot") {
    return WindowsStampReader::open_for_test(root, fake, status, fake->cancelled);
}
void clean(const std::shared_ptr<FakeBackend>& fake) {
    STSYNC_CHECK(fake->live.empty()); STSYNC_CHECK(fake->created == fake->closed); STSYNC_CHECK(fake->invalid_closes == 0);
}
void failed_read(WindowsStampReader& reader, const std::shared_ptr<FakeBackend>& fake, Error expected,
                 std::string_view key = key_for()) {
    WindowsStampStatus status;
    std::string output = "unchanged";
    STSYNC_CHECK(!reader.read(key, output, status));
    STSYNC_CHECK(status.code == expected); STSYNC_CHECK(output == "unchanged"); clean(fake);
    const auto calls = fake->operations.size(); const auto first = status;
    fake->cancelled->store(false); fake->fault = FakeBackend::Fault::None;
    STSYNC_CHECK(!reader.read(key_for(), output, status));
    STSYNC_CHECK(status.code == first.code && status.native_error == first.native_error && status.detail == first.detail);
    STSYNC_CHECK(output == "unchanged" && fake->operations.size() == calls); clean(fake);
}
} // namespace

STSYNC_TEST(windows_stamp_policy_fresh_reads_raw_bytes_and_bucket_reuse) {
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status;
    auto reader = open_reader(fake, status); STSYNC_CHECK(reader != nullptr); if (!reader) return;
    std::string output;
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == fake->contents);
    const auto inspections = std::count(fake->operations.begin(), fake->operations.end(), "inspect");
    fake->contents = std::string("corrupt\0JSON\xff", 13);
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == fake->contents);
    STSYNC_CHECK(fake->leaf_opens == 2 && fake->bucket_opens == 1);
    STSYNC_CHECK(std::count(fake->operations.begin(), fake->operations.end(), "inspect") > inspections);
    reader.reset(); clean(fake);
}

STSYNC_TEST(windows_stamp_policy_rejects_invalid_paths_before_backend_access) {
    const std::vector<std::wstring> invalid{L"", L"C:\\", L"C:relative", L"/tmp/snapshot", L"\\\\server\\share\\snapshot",
        L"\\\\.\\C:\\snapshot", L"\\\\?\\UNC\\server\\snapshot", L"C:/snapshot", L"1:\\snapshot", L"C:\\a\\",
        L"C:\\a\\\\b", L"C:\\.\\b", L"C:\\..\\b", L"C:\\a.\\b", L"C:\\a \\b", L"C:\\a:b", L"C:\\a/b",
        L"C:\\a*b", L"C:\\a?b", L"C:\\a\"b", L"C:\\a<b", L"C:\\a>b", L"C:\\a|b", L"C:\\a\nb",
        std::wstring(L"C:\\a\0b", 6), L"C:\\" + std::wstring(32761, L'x')};
    for (const auto& path : invalid) {
        auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status;
        STSYNC_CHECK(!open_reader(fake, status, path)); STSYNC_CHECK(status.code == Error::InvalidArgument);
        STSYNC_CHECK(fake->operations.empty()); clean(fake);
    }
    WindowsStampStatus status;
    STSYNC_CHECK(!WindowsStampReader::open_for_test(L"C:\\a", {}, status)); STSYNC_CHECK(status.code == Error::InvalidArgument);
}

STSYNC_TEST(windows_stamp_policy_depth_64_and_all_256_buckets_are_bounded) {
    std::wstring root = L"C:"; for (int i = 0; i < 64; ++i) root += L"\\x";
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status;
    auto reader = open_reader(fake, status, root); STSYNC_CHECK(reader != nullptr); if (!reader) return;
    std::string output;
    for (unsigned i = 0; i < 256; ++i) STSYNC_CHECK(reader->read(key_for(i), output, status));
    STSYNC_CHECK(fake->bucket_opens == 256 && fake->leaf_opens == 256);
    STSYNC_CHECK(fake->peak == 323 && fake->live.size() == 322);
    for (unsigned i = 0; i < 256; ++i) STSYNC_CHECK(reader->read(key_for(i), output, status));
    STSYNC_CHECK(fake->bucket_opens == 256 && fake->leaf_opens == 512 && fake->peak == 323);
    reader.reset(); clean(fake);
    auto too_deep = std::make_shared<FakeBackend>();
    STSYNC_CHECK(!open_reader(too_deep, status, root + L"\\x"));
    STSYNC_CHECK(status.code == Error::InvalidArgument && too_deep->operations.empty()); clean(too_deep);
    for (const auto& path : {std::wstring(L"c:\\雪\\snapshot"), std::wstring(L"\\\\?\\C:\\snapshot")}) {
        auto accepted = std::make_shared<FakeBackend>(); auto opened = open_reader(accepted, status, path);
        STSYNC_CHECK(opened != nullptr); opened.reset(); clean(accepted);
    }
}

STSYNC_TEST(windows_stamp_policy_invalid_keys_poison_and_release_retained_handles) {
    auto nul = key_for(); nul[3] = '\0';
    for (const auto& key : {std::string{}, std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'),
                           std::string(64, 'g'), std::string(64, '/'), std::string(64, '\\'), std::string(64, ':'), nul}) {
        auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
        STSYNC_CHECK(reader != nullptr); if (!reader) continue;
        failed_read(*reader, fake, Error::InvalidArgument, key);
    }
}

STSYNC_TEST(windows_stamp_policy_every_operation_failure_cancel_and_exception_cleans_up) {
    using Fault = FakeBackend::Fault;
    auto baseline = std::make_shared<FakeBackend>(); WindowsStampStatus status;
    auto reader = open_reader(baseline, status); STSYNC_CHECK(reader != nullptr); if (!reader) return;
    const auto setup_calls = baseline->operations.size(); std::string output;
    STSYNC_CHECK(reader->read(key_for(), output, status));
    STSYNC_CHECK(reader->read(key_for(), output, status)); // Include cached-bucket path.
    const auto operations = baseline->operations; reader.reset(); clean(baseline);
    for (const auto fault : {Fault::Fail, Fault::Cancel, Fault::Throw, Fault::OutOfMemory}) {
        for (std::size_t at = 1; at <= operations.size(); ++at) {
            auto fake = std::make_shared<FakeBackend>(); fake->fault = fault; fake->fault_at = at;
            auto subject = open_reader(fake, status);
            if (at <= setup_calls) { STSYNC_CHECK(!subject); STSYNC_CHECK(status.code != Error::None); }
            else {
                STSYNC_CHECK(subject != nullptr); if (!subject) continue;
                output = "sentinel";
                bool ok = subject->read(key_for(), output, status);
                if (ok) { output = "sentinel"; ok = subject->read(key_for(), output, status); }
                STSYNC_CHECK(!ok && output == "sentinel" && status.code != Error::None);
                if (fault == Fault::Cancel) STSYNC_CHECK(status.code == Error::Cancelled);
                if (fault == Fault::Throw || fault == Fault::OutOfMemory) STSYNC_CHECK(status.code == Error::Exception);
                const auto failure = status; const auto calls = fake->operations.size();
                fake->cancelled->store(false); fake->fault = Fault::None;
                STSYNC_CHECK(!subject->read(key_for(), output, status));
                STSYNC_CHECK(status.code == failure.code && status.native_error == failure.native_error);
                STSYNC_CHECK(output == "sentinel" && fake->operations.size() == calls);
            }
            clean(fake); // Failure releases retained handles before destruction.
            subject.reset(); clean(fake);
        }
    }
    for (const auto fault : {Fault::NullHandle, Fault::InvalidHandle}) {
        for (std::size_t at = 1; at <= operations.size(); ++at) {
            if (operations[at - 1] != "drive" && operations[at - 1] != "directory" && operations[at - 1] != "leaf") continue;
            auto fake = std::make_shared<FakeBackend>(); fake->fault = fault; fake->fault_at = at;
            auto subject = open_reader(fake, status);
            if (subject) { output = "sentinel"; if (subject->read(key_for(), output, status)) { output = "sentinel"; STSYNC_CHECK(!subject->read(key_for(), output, status)); } STSYNC_CHECK(output == "sentinel"); }
            STSYNC_CHECK(status.code == Error::Open); subject.reset(); clean(fake);
        }
    }
}

STSYNC_TEST(windows_stamp_policy_precancel_and_cancel_between_calls) {
    auto fake = std::make_shared<FakeBackend>(); fake->cancelled->store(true); WindowsStampStatus status;
    STSYNC_CHECK(!open_reader(fake, status)); STSYNC_CHECK(status.code == Error::Cancelled && fake->operations.empty()); clean(fake);
    fake->cancelled->store(false); auto reader = open_reader(fake, status); STSYNC_CHECK(reader != nullptr); if (!reader) return;
    fake->cancelled->store(true); failed_read(*reader, fake, Error::Cancelled);
}

STSYNC_TEST(windows_stamp_policy_inspector_rejections_and_missing_observations_fail_closed) {
    for (const auto error : {InspectionError::Unsupported, InspectionError::InvalidHandle, InspectionError::Cancelled,
        InspectionError::QueryFailed, InspectionError::NotDisk, InspectionError::InconsistentMetadata, InspectionError::InvalidSize,
        InspectionError::DeletePending, InspectionError::HardLink, InspectionError::VolumeMismatch, InspectionError::ReparsePoint,
        InspectionError::UnsupportedAttribute, InspectionError::Changed}) {
        auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
        STSYNC_CHECK(reader != nullptr); if (!reader) continue;
        fake->inspection_error = error; failed_read(*reader, fake, Error::Inspection);
    }
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    fake->omit_observation = true; failed_read(*reader, fake, Error::Inspection);
}

STSYNC_TEST(windows_stamp_policy_retained_directory_and_leaf_identity_changes_fail_closed) {
    for (const auto& name : {std::wstring(L"drive"), std::wstring(L"snapshot"), std::wstring(L"keys"), std::wstring(L"00")}) {
        auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
        STSYNC_CHECK(reader != nullptr); if (!reader) continue; std::string output;
        STSYNC_CHECK(reader->read(key_for(), output, status));
        fake->change = [name](const auto& item, auto& sample) { if (item.name == name) ++sample.id.file_id[0]; };
        failed_read(*reader, fake, Error::Changed);
    }
    for (unsigned field = 0; field < 8; ++field) {
        auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
        STSYNC_CHECK(reader != nullptr); if (!reader) continue;
        fake->change = [field](const auto& item, auto& sample) {
            if (item.directory || item.inspections < 2) return;
            switch (field) {
            case 0: ++sample.id.file_id[0]; break;
            case 1: ++sample.standard.end_of_file; break;
            case 2: ++sample.standard.allocation_size; break;
            case 3: ++sample.basic.creation_time; break;
            case 4: ++sample.basic.change_time; break;
            case 5: ++sample.basic.last_write_time; break;
            case 6: sample.basic.attributes |= 0x20; sample.attribute_tag.attributes |= 0x20; break;
            default: sample.standard.directory = true; sample.basic.attributes = windows_source_metadata::attribute_directory; sample.attribute_tag.attributes = sample.basic.attributes; break;
            }
        };
        failed_read(*reader, fake, Error::Changed);
    }
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    fake->change = [](const auto&, auto& sample) { ++sample.id.volume_serial_number; };
    failed_read(*reader, fake, Error::Inspection);
}

STSYNC_TEST(windows_stamp_policy_access_time_and_directory_timestamp_changes_are_not_file_mutations) {
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    fake->change = [](const auto& item, auto& sample) {
        sample.basic.last_access_time += static_cast<std::int64_t>(item.inspections);
        if (item.directory) {
            sample.basic.last_write_time += static_cast<std::int64_t>(item.inspections);
            sample.basic.change_time += static_cast<std::int64_t>(item.inspections);
        }
    };
    std::string output;
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == fake->contents);
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == fake->contents);
    reader.reset(); clean(fake);
}

STSYNC_TEST(windows_stamp_policy_size_eof_short_reads_and_overreported_counts) {
    for (const auto size : {std::size_t{0}, std::size_t{1}, std::size_t{4095}, std::size_t{4096}, std::size_t{32768}}) {
        for (const auto chunk : {std::size_t{1}, std::size_t{17}, std::size_t{4096}}) {
            auto fake = std::make_shared<FakeBackend>(); fake->contents.assign(size, 'x'); fake->chunk_limit = chunk;
            WindowsStampStatus status; auto reader = open_reader(fake, status); STSYNC_CHECK(reader != nullptr); if (!reader) continue;
            std::string output = "old"; STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == fake->contents);
            reader.reset(); clean(fake);
        }
    }
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        auto fake = std::make_shared<FakeBackend>();
        if (scenario == 0) fake->contents.assign(32769, 'x');
        if (scenario == 1) { fake->contents.assign(32769, 'x'); fake->reported_size = 32768; }
        if (scenario == 2) fake->reported_size = static_cast<std::int64_t>(fake->contents.size() + 1);
        if (scenario == 3) fake->reported_size = static_cast<std::int64_t>(fake->contents.size() - 1);
        if (scenario == 4) fake->overreport_read = true;
        WindowsStampStatus status; auto reader = open_reader(fake, status); STSYNC_CHECK(reader != nullptr); if (!reader) continue;
        failed_read(*reader, fake, (scenario == 2 || scenario == 3) ? Error::Changed : Error::Limit);
    }
}

STSYNC_TEST(windows_stamp_policy_deterministic_raw_read_differential_replay) {
    // Original successful raw stamp contract: size <=32768, readAll returns the
    // bytes unchanged; JSON, path and kind validation remain the caller's job.
    // This model intentionally does not claim to run QFile or native Windows I/O.
    std::uint32_t random = 0xabc12345;
    const auto next = [&]() { random = random * 1664525U + 1013904223U; return random; };
    auto fake = std::make_shared<FakeBackend>(); WindowsStampStatus status; auto reader = open_reader(fake, status);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    std::string output;
    for (unsigned iteration = 0; iteration < 1024; ++iteration) {
        const auto size = static_cast<std::size_t>(next() % 32769);
        fake->contents.resize(size); for (auto& byte : fake->contents) byte = static_cast<char>(next() & 255);
        fake->chunk_limit = static_cast<std::size_t>(next() % 4096 + 1);
        const std::string original_raw_result = fake->contents;
        STSYNC_CHECK(reader->read(key_for(iteration % 256), output, status));
        STSYNC_CHECK(status.code == Error::None && output == original_raw_result);
        STSYNC_CHECK(fake->live.size() <= 259 && fake->peak <= 260);
    }
    STSYNC_CHECK(fake->leaf_opens == 1024 && fake->bucket_opens == 256);
    reader.reset(); clean(fake);
}

#if !defined(_WIN32)
STSYNC_TEST(windows_stamp_policy_native_entry_is_unsupported_off_windows) {
    WindowsStampStatus status;
    STSYNC_CHECK(!WindowsStampReader::open(L"C:\\snapshot", status)); STSYNC_CHECK(status.code == Error::Unsupported);
}
#endif

#if defined(_WIN32) && defined(STSYNC_WINDOWS_STAMP_NATIVE_PROBE)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>

namespace {
struct NativeStampFixture {
    std::filesystem::path base, root, leaf;
    NativeStampFixture() {
        const auto temp = std::filesystem::temp_directory_path();
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            const auto candidate = temp / ("stsync-stamp-native-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(GetTickCount64()) + "-" + std::to_string(attempt));
            if (std::filesystem::create_directory(candidate)) { base = candidate; break; }
        }
        if (base.empty()) throw std::runtime_error("Cannot create dedicated native stamp fixture");
        root = base / "snapshot";
        std::filesystem::create_directories(root / "keys" / "00");
        leaf = root / "keys" / "00" / key_for();
    }
    ~NativeStampFixture() { std::error_code ignored; std::filesystem::remove_all(base, ignored); }
    void write(std::string_view bytes, const std::filesystem::path& destination = {}) {
        std::ofstream stream(destination.empty() ? leaf : destination, std::ios::binary | std::ios::trunc);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); stream.close();
        if (!stream) throw std::runtime_error("Native fixture write failed");
    }
    std::unique_ptr<WindowsStampReader> open(WindowsStampStatus& status) {
        return WindowsStampReader::open(root.wstring(), status);
    }
};
}

STSYNC_TEST(windows_stamp_native_fresh_raw_bytes_limits_and_pinned_bucket) {
    NativeStampFixture fixture; fixture.write("{\"kind\":\"file\"}"); WindowsStampStatus status;
    auto reader = fixture.open(status);
    if (!reader) throw std::runtime_error("Native prerequisite unavailable; acceptance NOT established: " + status.detail);
    std::string output;
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == "{\"kind\":\"file\"}");
    const std::string corrupt("bad\0json\xff", 9); fixture.write(corrupt);
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output == corrupt);
    // Retained directory handles must refuse renaming the observed bucket.
    std::error_code rename_error;
    std::filesystem::rename(fixture.root / "keys" / "00", fixture.root / "keys" / "moved", rename_error);
    STSYNC_CHECK(static_cast<bool>(rename_error));
    fixture.write(std::string(32768, 'x'));
    STSYNC_CHECK(reader->read(key_for(), output, status)); STSYNC_CHECK(output.size() == 32768);
    fixture.write(std::string(32769, 'y')); output = "unchanged";
    STSYNC_CHECK(!reader->read(key_for(), output, status));
    STSYNC_CHECK(status.code == Error::Limit && output == "unchanged");
    reader.reset();
    rename_error.clear();
    std::filesystem::rename(fixture.root / "keys" / "00", fixture.root / "keys" / "moved", rename_error);
    STSYNC_CHECK(!rename_error); // Destruction/failure must release the pin.
}

STSYNC_TEST(windows_stamp_native_hardlink_leaf_rejected) {
    NativeStampFixture fixture; fixture.write("ordinary");
    std::error_code ec;
    std::filesystem::create_hard_link(fixture.leaf, fixture.base / "alias", ec);
    if (ec) throw std::runtime_error("Native hardlink fixture unavailable; acceptance NOT established: " + ec.message());
    WindowsStampStatus status; auto reader = fixture.open(status);
    if (!reader) throw std::runtime_error("Native reader unavailable: " + status.detail);
    std::string output = "unchanged";
    STSYNC_CHECK(!reader->read(key_for(), output, status));
    STSYNC_CHECK(status.code == Error::Inspection && output == "unchanged");
}

STSYNC_TEST(windows_stamp_native_leaf_and_bucket_reparse_rejected) {
    // Requires symlink-capable Windows execution (Developer Mode or privilege).
    // An unavailable fixture fails explicitly rather than silently skipping a
    // security boundary and reporting native acceptance.
    for (const bool directory : {false, true}) {
        NativeStampFixture fixture; fixture.write("ordinary");
        const auto target = fixture.base / (directory ? "outside-directory" : "outside-file");
        const auto link = directory ? fixture.root / "keys" / "00" : fixture.leaf;
        if (directory) {
            std::filesystem::create_directory(target);
            fixture.write("outside", target / key_for());
            std::filesystem::remove(fixture.leaf); std::filesystem::remove(link);
        } else {
            fixture.write("outside", target); std::filesystem::remove(link);
        }
        const DWORD flags = (directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) | 0x2; // ALLOW_UNPRIVILEGED_CREATE
        bool linked = CreateSymbolicLinkW(link.c_str(), target.c_str(), flags) != FALSE;
        if (!linked && GetLastError() == ERROR_INVALID_PARAMETER)
            linked = CreateSymbolicLinkW(link.c_str(), target.c_str(), directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) != FALSE;
        if (!linked) throw std::runtime_error("Native symlink fixture unavailable; acceptance NOT established, Win32 error " + std::to_string(GetLastError()));
        WindowsStampStatus status; auto reader = fixture.open(status);
        if (!reader) throw std::runtime_error("Native reader unavailable: " + status.detail);
        std::string output = "unchanged";
        STSYNC_CHECK(!reader->read(key_for(), output, status));
        STSYNC_CHECK(status.code != Error::None && output == "unchanged");
    }
}
#endif
