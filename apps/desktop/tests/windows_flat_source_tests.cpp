#include "windows_flat_source.hpp"
#include <test_support.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace {
using namespace stsync::desktop::test;
using Error = WindowsFlatError;
using InspectionError = WindowsSourceInspectionError;
namespace metadata = windows_source_metadata;

// These portable tests exercise the real policy, not the native adapter. Integer
// handles and fabricated observations establish no Windows/NTFS acceptance.
struct FakeState {
    struct File { WindowsFlatEntry entry; std::string contents; };
    struct Handle {
        bool directory{};
        std::u16string name;
        WindowsSourceMetadataSample sample;
        std::string contents;
        std::size_t offset{}, inspections{};
    };
    enum class Fault { None, Fail, Cancel, Throw, OutOfMemory, NullHandle, InvalidHandle };
    std::vector<File> files;
    std::map<std::uintptr_t, Handle> live;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    std::vector<std::string> operations;
    std::vector<std::pair<std::uintptr_t, bool>> enumerations;
    std::function<void(Handle&, WindowsSourceMetadataSample&)> change;
    std::function<void(std::string_view)> after;
    std::optional<InspectionError> inspection_error, leaf_inspection_error;
    std::uintptr_t next_handle{1};
    std::size_t cursor{}, peak{}, created{}, closed{}, invalid_closes{}, destroyed{}, leaf_opens{}, restarts{}, zero_reads{};
    std::size_t fault_at{}, chunk_limit{256 * 1024}, largest_read_span{};
    Fault fault{Fault::None};
    bool omit_observation{}, overreport_read{}, early_eof{};

    void add(std::u16string name = u"file.bin", std::string contents = "binary data", bool directory = false) {
        WindowsFlatEntry entry;
        entry.name = std::move(name);
        entry.file_id[0] = static_cast<std::uint8_t>(files.size() + 1);
        entry.file_id[15] = 0xa7; // Deliberately nonzero above the legacy 64-bit ID.
        entry.size = directory ? 0 : static_cast<std::int64_t>(contents.size());
        entry.last_write_time = 30; entry.change_time = 40; entry.directory = directory;
        entry.attributes = directory ? metadata::attribute_directory : 0;
        files.push_back({std::move(entry), std::move(contents)});
    }
    bool tick(const char* operation) {
        operations.emplace_back(operation);
        if (operations.size() != fault_at) return false;
        if (fault == Fault::Throw) throw std::runtime_error("Injected flat backend exception");
        if (fault == Fault::OutOfMemory) throw std::bad_alloc();
        if (fault == Fault::Cancel) cancelled->store(true);
        return fault == Fault::Fail;
    }
    void completed(std::string_view operation) { if (after) after(operation); }
};
struct FakeBackend final : WindowsFlatBackendForTest {
    std::shared_ptr<FakeState> state;
    explicit FakeBackend(std::shared_ptr<FakeState> value) : state(std::move(value)) {}
    ~FakeBackend() override { ++state->destroyed; }
    std::uintptr_t allocate(bool directory, std::u16string_view name, const FakeState::File* file,
                            bool failed, WindowsFlatStatus& status) {
        auto& s = *state;
        if (s.operations.size() == s.fault_at && s.fault == FakeState::Fault::NullHandle) return 0;
        if (s.operations.size() == s.fault_at && s.fault == FakeState::Fault::InvalidHandle)
            return std::numeric_limits<std::uintptr_t>::max();
        if (failed) status = {Error::Open, 123, "Injected failure with owned handle"};
        const auto handle = s.next_handle++;
        WindowsSourceMetadataSample sample;
        sample.file_type = metadata::file_type_disk;
        sample.id.volume_serial_number = 42;
        sample.id.file_id[0] = static_cast<std::uint8_t>(handle);
        sample.id.file_id[1] = static_cast<std::uint8_t>(handle >> 8);
        sample.id.file_id[15] = 0xdd;
        sample.standard = {65536, 0, 1, false, directory};
        sample.basic = {10, 20, 30, 40, directory ? metadata::attribute_directory : 0};
        if (file) {
            sample.id.file_id = file->entry.file_id;
            sample.standard.end_of_file = file->entry.size;
            sample.standard.directory = file->entry.directory;
            sample.basic.last_write_time = file->entry.last_write_time;
            sample.basic.change_time = file->entry.change_time;
            sample.basic.attributes = file->entry.attributes;
            sample.attribute_tag.reparse_tag = file->entry.reparse_tag;
        }
        sample.attribute_tag.attributes = sample.basic.attributes;
        s.live.emplace(handle, FakeState::Handle{directory, std::u16string(name), sample,
            file ? file->contents : std::string{}, 0, 0});
        ++s.created; s.peak = std::max(s.peak, s.live.size());
        return handle;
    }
    std::uintptr_t open_drive(char16_t letter, WindowsFlatStatus& status) override {
        STSYNC_CHECK(letter == u'C' || letter == u'c');
        const bool failed = state->tick("drive");
        const auto result = allocate(true, u"drive", nullptr, failed, status);
        state->completed("drive"); return result;
    }
    bool local_ntfs(std::uintptr_t handle, WindowsFlatStatus& status) override {
        STSYNC_CHECK(state->live.contains(handle));
        const bool failed = state->tick("local");
        if (failed) status = {Error::Unsupported, 124, "Injected non-local filesystem"};
        state->completed("local"); return !failed;
    }
    std::uintptr_t open_child(std::uintptr_t parent, std::u16string_view name, bool directory,
                              WindowsFlatStatus& status) override {
        STSYNC_CHECK(state->live.contains(parent));
        STSYNC_CHECK(state->live.at(parent).directory);
        STSYNC_CHECK(!name.empty() && name.find_first_of(u"\\/:") == name.npos);
        const bool failed = state->tick(directory ? "directory" : "leaf");
        const FakeState::File* file = nullptr;
        if (!directory) {
            ++state->leaf_opens;
            for (const auto& item : state->files) if (item.entry.name == name) { file = &item; break; }
            if (!file) { status = {Error::Open, 2, "Fake leaf is absent"}; return 0; }
        }
        const auto result = allocate(directory, name, file, failed, status);
        state->completed(directory ? "directory" : "leaf"); return result;
    }
    WindowsSourceInspectionResult inspect(std::uintptr_t handle, std::optional<std::uint64_t> volume,
                                          const std::atomic_bool* cancellation) override {
        STSYNC_CHECK(cancellation == state->cancelled.get());
        STSYNC_CHECK(state->live.contains(handle));
        const bool failed = state->tick("inspect");
        const auto rejection = !state->live.at(handle).directory && state->leaf_inspection_error
            ? state->leaf_inspection_error : state->inspection_error;
        if (failed || rejection) {
            WindowsSourceInspectionStatus status;
            status.code = rejection.value_or(InspectionError::QueryFailed);
            status.native_error = 125;
            return {status, {}};
        }
        if (state->omit_observation) return {};
        auto& item = state->live.at(handle); ++item.inspections;
        auto sample = item.sample;
        if (state->change) state->change(item, sample);
        if (volume && sample.id.volume_serial_number != *volume) {
            WindowsSourceInspectionStatus status; status.code = InspectionError::VolumeMismatch;
            return {status, {}};
        }
        state->completed("inspect");
        return {{}, WindowsSourceObservation{sample, sample}};
    }
    bool next(std::uintptr_t handle, bool restart, WindowsFlatEntry& entry, bool& ended,
              WindowsFlatStatus& status) override {
        STSYNC_CHECK(state->live.contains(handle) && state->live.at(handle).directory);
        const bool failed = state->tick("next");
        state->enumerations.emplace_back(handle, restart);
        if (restart) { ++state->restarts; state->cursor = 0; }
        ended = state->cursor == state->files.size();
        if (!ended) entry = state->files.at(state->cursor++).entry;
        else entry.name = u"backend EOF must not escape";
        if (failed) status = {Error::Enumeration, 126, "Injected enumeration failure"};
        state->completed("next"); return !failed;
    }
    bool read(std::uintptr_t handle, std::span<char> bytes, std::size_t& count,
              WindowsFlatStatus& status) override {
        STSYNC_CHECK(state->live.contains(handle) && !state->live.at(handle).directory);
        const bool failed = state->tick("read");
        state->largest_read_span = std::max(state->largest_read_span, bytes.size());
        auto& item = state->live.at(handle);
        const auto actual = state->early_eof ? 0 : std::min({bytes.size(), state->chunk_limit, item.contents.size() - item.offset});
        std::copy_n(item.contents.data() + item.offset, actual, bytes.data());
        item.offset += actual; count = state->overreport_read ? bytes.size() + 1 : actual;
        if (actual == 0) ++state->zero_reads;
        if (failed) {
            std::fill(bytes.begin(), bytes.end(), '!');
            status = {Error::Read, 127, "Injected read failure after scratch write"};
        }
        state->completed("read"); return !failed;
    }
    void close(std::uintptr_t handle) noexcept override {
        if (state->live.erase(handle) != 1) ++state->invalid_closes;
        else ++state->closed;
    }
};
std::shared_ptr<FakeState> fixture() { auto s = std::make_shared<FakeState>(); s->add(); return s; }
std::unique_ptr<WindowsFlatSource> open_source(const std::shared_ptr<FakeState>& s, WindowsFlatStatus& status,
                                             std::u16string_view root = u"C:\\source", std::uint64_t maximum = 1000000) {
    return WindowsFlatSource::open_for_test(root, std::make_unique<FakeBackend>(s), status, s->cancelled, maximum);
}
void clean(const std::shared_ptr<FakeState>& s) {
    STSYNC_CHECK(s->live.empty()); STSYNC_CHECK(s->created == s->closed); STSYNC_CHECK(s->invalid_closes == 0);
}
bool same_entry(const WindowsFlatEntry& a, const WindowsFlatEntry& b) {
    return a.name == b.name && a.file_id == b.file_id && a.size == b.size && a.last_write_time == b.last_write_time &&
        a.change_time == b.change_time && a.attributes == b.attributes && a.reparse_tag == b.reparse_tag && a.directory == b.directory;
}
WindowsFlatEntry sentinel_entry() { WindowsFlatEntry e; e.name = u"unchanged"; e.size = 987; e.file_id[12] = 9; return e; }
bool select_file(WindowsFlatSource& source, WindowsFlatStatus& status) {
    auto entry = sentinel_entry();
    return source.next(entry, status) && source.open_file(status);
}
bool collect(WindowsFlatSource& source, std::string& output, WindowsFlatStatus& status, std::size_t size = 7) {
    std::vector<char> buffer(size, '#'); std::string collected;
    for (std::size_t reads = 0; reads < 1000000; ++reads) {
        std::fill(buffer.begin(), buffer.end(), '#');
        const auto count = source.read(buffer, status);
        if (status.code != Error::None) {
            STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](char c) { return c == '#'; }));
            return false;
        }
        STSYNC_CHECK(count <= buffer.size());
        if (count > buffer.size()) return false;
        if (count == 0) {
            if (!source.finish(status)) return false;
            output = std::move(collected); return true;
        }
        collected.append(buffer.data(), count);
    }
    STSYNC_FAIL("Read never reached actual EOF"); return false;
}
void sticky(WindowsFlatSource& source, const std::shared_ptr<FakeState>& s, WindowsFlatStatus first) {
    STSYNC_CHECK(first.code != Error::None);
    if (first.code == Error::None) return;
    clean(s);
    const auto calls = s->operations.size();
    s->cancelled->store(false); s->fault = FakeState::Fault::None; s->after = {}; s->change = {};
    const auto check = [&](const WindowsFlatStatus& status) {
        STSYNC_CHECK(status.code == first.code && status.native_error == first.native_error && status.detail == first.detail);
        STSYNC_CHECK(s->operations.size() == calls); clean(s);
    };
    WindowsFlatStatus status; auto entry = sentinel_entry(); const auto original = entry;
    STSYNC_CHECK(!source.next(entry, status)); STSYNC_CHECK(same_entry(entry, original)); check(status);
    STSYNC_CHECK(!source.open_file(status)); check(status);
    std::array<char, 9> buffer; buffer.fill('#');
    STSYNC_CHECK(source.read(buffer, status) == 0);
    STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](char c) { return c == '#'; })); check(status);
    STSYNC_CHECK(!source.finish(status)); check(status);
    STSYNC_CHECK(!source.restart(status)); check(status);
    STSYNC_CHECK(source.opened_metadata() == nullptr);
}
// Perform one operation after preparing a valid state for that operation.
// 0 next, 1 open_file, 2 read, 3 finish, 4 restart.
bool prepare(WindowsFlatSource& source, unsigned operation, WindowsFlatStatus& status) {
    if (operation == 0 || operation == 4) return true;
    WindowsFlatEntry entry;
    if (!source.next(entry, status)) return false;
    if (operation == 1) return true;
    if (!source.open_file(status)) return false;
    if (operation == 2) return true;
    std::array<char, 64> buffer;
    do { if (source.read(buffer, status) == 0) return status.code == Error::None; }
    while (status.code == Error::None);
    return false;
}
bool operation(WindowsFlatSource& source, unsigned which, WindowsFlatStatus& status) {
    auto entry = sentinel_entry(); const auto original = entry;
    std::array<char, 8> buffer; buffer.fill('#');
    switch (which) {
    case 0: {
        const bool result = source.next(entry, status);
        if (!result) STSYNC_CHECK(same_entry(entry, original));
        return result;
    }
    case 1: return source.open_file(status);
    case 2: {
        const auto count = source.read(buffer, status);
        if (status.code != Error::None) STSYNC_CHECK(std::all_of(buffer.begin(), buffer.end(), [](char c) { return c == '#'; }));
        return count > 0 || status.code == Error::None;
    }
    case 3: return source.finish(status);
    default: return source.restart(status);
    }
}
} // namespace

STSYNC_TEST(windows_flat_policy_raw_bytes_actual_eof_and_complete_metadata) {
    for (const auto size : {std::size_t{0}, std::size_t{1}, std::size_t{17}, std::size_t{65537}, std::size_t{262145}}) {
        auto s = std::make_shared<FakeState>(); std::string bytes(size, '\0');
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>(i & 255);
        s->add(u"雪-\U0001f642.bin", bytes); s->chunk_limit = 4093;
        WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        STSYNC_CHECK(select_file(*source, status));
        const auto* observed = source->opened_metadata(); STSYNC_CHECK(observed != nullptr);
        if (observed) {
            STSYNC_CHECK(observed->id.file_id == s->files[0].entry.file_id);
            STSYNC_CHECK(observed->standard.end_of_file == static_cast<std::int64_t>(size));
            STSYNC_CHECK(observed->id.volume_serial_number == 42);
        }
        std::string output = "old"; STSYNC_CHECK(collect(*source, output, status, 65536));
        STSYNC_CHECK(output == bytes && s->zero_reads == 1);
        auto entry = sentinel_entry(); const auto original = entry;
        STSYNC_CHECK(!source->next(entry, status) && status.code == Error::None);
        STSYNC_CHECK(same_entry(entry, original));
        source.reset(); clean(s); STSYNC_CHECK(s->destroyed == 1);
    }
}

STSYNC_TEST(windows_flat_policy_exact_length_does_not_substitute_for_actual_eof) {
    auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    STSYNC_CHECK(select_file(*source, status)); std::array<char, 64> bytes;
    STSYNC_CHECK(source->read(bytes, status) == s->files[0].contents.size());
    STSYNC_CHECK(s->zero_reads == 0); STSYNC_CHECK(!source->finish(status)); sticky(*source, s, status);
}

STSYNC_TEST(windows_flat_policy_premature_finish_and_read_without_leaf_fail_closed) {
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        if (scenario == 0) STSYNC_CHECK(select_file(*source, status));
        if (scenario < 2) STSYNC_CHECK(!source->finish(status));
        else { std::array<char, 3> bytes{'x', 'y', 'z'}; const auto old = bytes;
            STSYNC_CHECK(source->read(bytes, status) == 0); STSYNC_CHECK(bytes == old); }
        sticky(*source, s, status);
    }
}

STSYNC_TEST(windows_flat_policy_short_chunks_size_mismatch_and_overreported_read_fail_closed) {
    for (const auto chunk : {std::size_t{1}, std::size_t{3}, std::size_t{64}}) {
        auto s = fixture(); s->chunk_limit = chunk; WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        STSYNC_CHECK(select_file(*source, status)); std::string output;
        STSYNC_CHECK(collect(*source, output, status) && output == s->files[0].contents); source.reset(); clean(s);
    }
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        auto s = fixture();
        if (scenario == 0) ++s->files[0].entry.size;
        if (scenario == 1) --s->files[0].entry.size;
        if (scenario == 2) s->overreport_read = true;
        if (scenario == 3) s->early_eof = true;
        WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        STSYNC_CHECK(select_file(*source, status)); std::string output = "unchanged";
        STSYNC_CHECK(!collect(*source, output, status)); STSYNC_CHECK(output == "unchanged"); sticky(*source, s, status);
    }
}

STSYNC_TEST(windows_flat_policy_read_scratch_is_bounded_and_empty_buffer_fails_closed) {
    auto s = fixture(); s->files[0].contents.assign(300001, 'x');
    s->files[0].entry.size = static_cast<std::int64_t>(s->files[0].contents.size());
    WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    STSYNC_CHECK(select_file(*source, status)); std::string output;
    STSYNC_CHECK(collect(*source, output, status, 1024 * 1024));
    STSYNC_CHECK(output == s->files[0].contents && s->largest_read_span == 256 * 1024);
    source.reset(); clean(s);
    auto empty = fixture(); auto reader = open_source(empty, status);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    STSYNC_CHECK(select_file(*reader, status));
    STSYNC_CHECK(reader->read({}, status) == 0); STSYNC_CHECK(status.code == Error::InvalidArgument);
    sticky(*reader, empty, status);
}

STSYNC_TEST(windows_flat_policy_every_public_operation_rechecks_every_retained_root) {
    for (unsigned which = 0; which < 5; ++which) {
        for (const auto& name : {std::u16string(u"drive"), std::u16string(u"ancestor"), std::u16string(u"source")}) {
            for (const auto id_byte : {0U, 8U, 15U}) {
                auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status, u"C:\\ancestor\\source");
                STSYNC_CHECK(source != nullptr); if (!source) continue;
                STSYNC_CHECK(prepare(*source, which, status));
                s->change = [name, id_byte](auto& item, auto& sample) { if (item.name == name) ++sample.id.file_id[id_byte]; };
                STSYNC_CHECK(!operation(*source, which, status)); STSYNC_CHECK(status.code == Error::Changed); sticky(*source, s, status);
            }
        }
    }
}

STSYNC_TEST(windows_flat_policy_backend_operation_is_followed_by_root_recheck) {
    for (unsigned which = 0; which < 3; ++which) {
        auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        STSYNC_CHECK(prepare(*source, which, status));
        s->after = [s, which](std::string_view op) {
            const auto target = which == 0 ? "next" : which == 1 ? "leaf" : "read";
            if (op == target) s->change = [](auto& item, auto& sample) { if (item.directory) ++sample.id.file_id[15]; };
        };
        STSYNC_CHECK(!operation(*source, which, status)); STSYNC_CHECK(status.code == Error::Changed);
        s->after = {}; sticky(*source, s, status);
    }
}

STSYNC_TEST(windows_flat_policy_discovered_identity_and_metadata_must_match_opened_leaf) {
    for (unsigned field = 0; field < 8; ++field) {
        auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue; WindowsFlatEntry entry;
        STSYNC_CHECK(source->next(entry, status)); auto& changed = s->files[0].entry;
        switch (field) {
        case 0: ++changed.file_id[0]; break;
        case 1: ++changed.file_id[8]; break;
        case 2: ++changed.file_id[15]; break;
        case 3: ++changed.size; break;
        case 4: ++changed.last_write_time; break;
        case 5: ++changed.change_time; break;
        case 6: changed.attributes |= 0x20; break;
        default: changed.directory = true; changed.attributes |= metadata::attribute_directory; break;
        }
        STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None); sticky(*source, s, status);
    }
}

STSYNC_TEST(windows_flat_policy_opened_leaf_changes_before_after_read_and_at_finish) {
    for (unsigned phase = 0; phase < 3; ++phase) {
        for (unsigned field = 0; field < 9; ++field) {
            auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
            STSYNC_CHECK(source != nullptr); if (!source) continue;
            STSYNC_CHECK(prepare(*source, phase == 2 ? 3 : 2, status));
            const auto change = [field](auto& item, auto& sample) {
                if (item.directory) return;
                switch (field) {
                case 0: ++sample.id.file_id[15]; break;
                case 1: ++sample.standard.end_of_file; break;
                case 2: ++sample.standard.allocation_size; break;
                case 3: ++sample.basic.creation_time; break;
                case 4: ++sample.basic.last_write_time; break;
                case 5: ++sample.basic.change_time; break;
                case 6: ++sample.standard.number_of_links; break;
                case 7: sample.standard.delete_pending = true; break;
                default: sample.basic.attributes |= 0x20; sample.attribute_tag.attributes |= 0x20; break;
                }
            };
            if (phase == 1) s->after = [s, change](std::string_view op) { if (op == "read") s->change = change; };
            else s->change = change;
            STSYNC_CHECK(!operation(*source, phase == 2 ? 3 : 2, status)); STSYNC_CHECK(status.code != Error::None);
            s->after = {}; sticky(*source, s, status);
        }
    }
}

STSYNC_TEST(windows_flat_policy_directory_entries_are_not_implicitly_opened_or_recursed) {
    auto s = std::make_shared<FakeState>(); s->add(u"nested", {}, true);
    WindowsFlatStatus status; auto source = open_source(s, status); STSYNC_CHECK(source != nullptr); if (!source) return;
    WindowsFlatEntry entry; STSYNC_CHECK(source->next(entry, status) && entry.directory);
    const auto opens = s->leaf_opens;
    STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None && s->leaf_opens == opens);
    sticky(*source, s, status);
}

STSYNC_TEST(windows_flat_policy_restart_uses_same_root_fresh_enumeration_and_fresh_bytes) {
    auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    STSYNC_CHECK(select_file(*source, status)); std::string output;
    STSYNC_CHECK(collect(*source, output, status)); WindowsFlatEntry entry;
    STSYNC_CHECK(!source->next(entry, status) && status.code == Error::None);
    const auto first_root = s->enumerations.front().first; const auto opens = s->created;
    s->files.clear(); s->add(u"fresh-雪.bin", std::string("new\0bytes\xff", 10));
    s->files[0].entry.file_id[15] = 0xb8; s->files[0].entry.last_write_time = 100;
    STSYNC_CHECK(source->restart(status)); STSYNC_CHECK(source->next(entry, status));
    STSYNC_CHECK(entry.name == u"fresh-雪.bin" && entry.file_id[15] == 0xb8);
    STSYNC_CHECK(source->open_file(status)); STSYNC_CHECK(collect(*source, output, status));
    STSYNC_CHECK(output == s->files[0].contents && s->leaf_opens == 2 && s->created == opens + 1);
    STSYNC_CHECK(s->restarts == 2);
    for (const auto& call : s->enumerations) STSYNC_CHECK(call.first == first_root);
    source.reset(); clean(s);
}

STSYNC_TEST(windows_flat_policy_next_abandons_leaf_and_restart_drops_active_state) {
    auto s = fixture(); s->add(u"second", "second"); WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    STSYNC_CHECK(select_file(*source, status)); STSYNC_CHECK(s->live.size() == 3);
    WindowsFlatEntry entry; STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(entry.name == u"second");
    STSYNC_CHECK(source->opened_metadata() == nullptr && s->live.size() == 2);
    STSYNC_CHECK(source->open_file(status)); STSYNC_CHECK(source->restart(status));
    STSYNC_CHECK(source->opened_metadata() == nullptr && s->live.size() == 2);
    STSYNC_CHECK(source->next(entry, status) && entry.name == u"file.bin"); source.reset(); clean(s);
}

STSYNC_TEST(windows_flat_policy_directory_timestamps_and_access_time_are_not_file_changes) {
    auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    s->change = [](auto& item, auto& sample) {
        sample.basic.last_access_time += static_cast<std::int64_t>(item.inspections);
        if (item.directory) {
            sample.basic.change_time += static_cast<std::int64_t>(item.inspections);
            sample.basic.last_write_time += static_cast<std::int64_t>(item.inspections);
        }
    };
    STSYNC_CHECK(select_file(*source, status)); std::string output;
    STSYNC_CHECK(collect(*source, output, status)); STSYNC_CHECK(source->restart(status));
    STSYNC_CHECK(select_file(*source, status)); STSYNC_CHECK(collect(*source, output, status)); source.reset(); clean(s);
}

STSYNC_TEST(windows_flat_policy_invalid_root_utf16_and_names_fail_before_backend_access) {
    std::vector<std::u16string> invalid{u"", u"C:relative", u"/tmp/root", u"\\\\host\\share\\root", u"\\\\?\\C:\\root",
        u"\\\\.\\C:\\root", u"\\\\?\\UNC\\host\\root", u"C:/root", u"1:\\root", u"C:\\a\\", u"C:\\a\\\\b",
        u"C:\\.\\b", u"C:\\..\\b", u"C:\\a.\\b", u"C:\\a \\b", u"C:\\a:b", u"C:\\a/b", u"C:\\a*b",
        u"C:\\a?b", u"C:\\a\"b", u"C:\\a<b", u"C:\\a>b", u"C:\\a|b", u"C:\\a\nb", std::u16string(u"C:\\a\0b", 6),
        u"C:\\" + std::u16string(32765, u'x'), u"C:\\CON", u"C:\\nul.txt", u"C:\\COM1", u"C:\\LPT9.bin",
        u"C:\\" + std::u16string(256, u'x')};
    for (const auto code : {char16_t{0xd800}, char16_t{0xdc00}}) invalid.push_back(std::u16string(u"C:\\bad") + code);
    invalid.push_back(std::u16string(u"C:\\bad") + char16_t{0xd800} + u'a');
    for (const auto& root : invalid) {
        auto s = fixture(); WindowsFlatStatus status; STSYNC_CHECK(!open_source(s, status, root));
        STSYNC_CHECK(status.code == Error::InvalidArgument && s->operations.empty()); clean(s);
    }
    WindowsFlatStatus status;
    STSYNC_CHECK(!WindowsFlatSource::open_for_test(u"C:\\root", {}, status)); STSYNC_CHECK(status.code == Error::InvalidArgument);
}

STSYNC_TEST(windows_flat_policy_invalid_enumerated_names_and_attributes_fail_closed) {
    std::vector<std::u16string> invalid{u"", u".", u"..", u"a/b", u"a\\b", u"a:b", u"a*", u"a?", u"a\"", u"a<", u"a>",
        u"a|", u"a.", u"a ", u"a\nb", std::u16string(u"a\0b", 3), std::u16string(256, u'x'),
        std::u16string(1, char16_t{0xd800}), std::u16string(1, char16_t{0xdc00}), u"CON", u"nul.txt", u"COM1", u"LPT9.bin"};
    for (const auto& name : invalid) {
        auto s = fixture(); s->files[0].entry.name = name; WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        auto entry = sentinel_entry(); const auto old = entry;
        STSYNC_CHECK(!source->next(entry, status)); STSYNC_CHECK(status.code != Error::None);
        STSYNC_CHECK(same_entry(entry, old) && s->leaf_opens == 0); sticky(*source, s, status);
    }
    for (const auto attribute : {metadata::attribute_reparse_point, metadata::attribute_offline,
                                 metadata::unsupported_attribute_0x40000, metadata::attribute_recall_on_data_access}) {
        auto s = fixture(); s->files[0].entry.attributes = attribute;
        WindowsFlatStatus status; auto source = open_source(s, status); STSYNC_CHECK(source != nullptr); if (!source) continue;
        // Discovery is an observation, not a grant. Callers may skip these
        // entries; the policy rejects unsupported discovery before leaf open.
        WindowsFlatEntry entry; STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(entry.attributes == attribute);
        s->leaf_inspection_error = attribute == metadata::attribute_reparse_point
            ? InspectionError::ReparsePoint : InspectionError::UnsupportedAttribute;
        STSYNC_CHECK(!source->open_file(status));
        STSYNC_CHECK(status.code == Error::Unsupported && s->leaf_opens == 0); sticky(*source, s, status);
    }
}

STSYNC_TEST(windows_flat_policy_depth_64_and_single_leaf_ownership_are_bounded) {
    std::u16string root = u"C:"; for (unsigned i = 0; i < 64; ++i) root += u"\\x";
    auto s = fixture(); s->add(std::u16string(255, u'x'), "second"); WindowsFlatStatus status;
    auto source = open_source(s, status, root); STSYNC_CHECK(source != nullptr); if (!source) return;
    for (unsigned pass = 0; pass < 3; ++pass) {
        if (pass) STSYNC_CHECK(source->restart(status));
        WindowsFlatEntry entry;
        while (source->next(entry, status)) {
            STSYNC_CHECK(source->open_file(status)); std::string output;
            STSYNC_CHECK(collect(*source, output, status)); STSYNC_CHECK(s->live.size() <= 66);
        }
        STSYNC_CHECK(status.code == Error::None && s->peak == 66);
    }
    source.reset(); clean(s);
    auto deep = fixture(); STSYNC_CHECK(!open_source(deep, status, root + u"\\x"));
    STSYNC_CHECK(status.code == Error::InvalidArgument && deep->operations.empty()); clean(deep);
    for (const auto& valid : {std::u16string(u"c:\\雪\\\U0001f642"), std::u16string(u"C:\\")}) {
        auto accepted = fixture(); auto reader = open_source(accepted, status, valid);
        STSYNC_CHECK(reader != nullptr); reader.reset(); clean(accepted);
    }
}

STSYNC_TEST(windows_flat_policy_entry_limit_includes_skipped_files_and_resets_each_pass) {
    auto s = fixture(); s->add(u"skip-directory", {}, true); s->add(u"third", "third");
    WindowsFlatStatus status; auto source = open_source(s, status, u"C:\\source", 2);
    STSYNC_CHECK(source != nullptr); if (!source) return; WindowsFlatEntry entry;
    STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(source->next(entry, status));
    const auto original = entry; STSYNC_CHECK(!source->next(entry, status));
    STSYNC_CHECK(status.code == Error::Limit && same_entry(entry, original) && s->leaf_opens == 0); sticky(*source, s, status);
    auto exact = fixture(); exact->add(u"second", "second"); auto reader = open_source(exact, status, u"C:\\source", 2);
    STSYNC_CHECK(reader != nullptr); if (!reader) return;
    for (unsigned pass = 0; pass < 3; ++pass) {
        if (pass) STSYNC_CHECK(reader->restart(status));
        STSYNC_CHECK(reader->next(entry, status)); STSYNC_CHECK(reader->next(entry, status));
        STSYNC_CHECK(!reader->next(entry, status) && status.code == Error::None);
    }
    reader.reset(); clean(exact);
}

STSYNC_TEST(windows_flat_policy_entry_limit_arguments_are_bounded_before_backend_access) {
    for (const auto maximum : {std::uint64_t{0}, std::uint64_t{1000001}, std::numeric_limits<std::uint64_t>::max()}) {
        auto s = fixture(); WindowsFlatStatus status;
        STSYNC_CHECK(!open_source(s, status, u"C:\\source", maximum));
        STSYNC_CHECK(status.code == Error::InvalidArgument && s->operations.empty()); clean(s);
    }
    for (const auto maximum : {std::uint64_t{1}, std::uint64_t{1000000}}) {
        auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status, u"C:\\source", maximum);
        STSYNC_CHECK(source != nullptr); if (!source) continue;
        WindowsFlatEntry entry; STSYNC_CHECK(source->next(entry, status));
        STSYNC_CHECK(!source->next(entry, status) && status.code == Error::None); source.reset(); clean(s);
    }
}

STSYNC_TEST(windows_flat_policy_inspection_rejections_and_missing_observation_fail_closed) {
    for (const auto error : {InspectionError::Unsupported, InspectionError::InvalidHandle, InspectionError::Cancelled,
        InspectionError::QueryFailed, InspectionError::NotDisk, InspectionError::InconsistentMetadata, InspectionError::InvalidSize,
        InspectionError::DeletePending, InspectionError::HardLink, InspectionError::VolumeMismatch, InspectionError::ReparsePoint,
        InspectionError::UnsupportedAttribute, InspectionError::Changed}) {
        auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue; s->inspection_error = error;
        STSYNC_CHECK(!operation(*source, 0, status)); STSYNC_CHECK(status.code != Error::None); sticky(*source, s, status);
    }
    auto s = fixture(); WindowsFlatStatus status; auto source = open_source(s, status);
    STSYNC_CHECK(source != nullptr); if (!source) return; s->omit_observation = true;
    STSYNC_CHECK(!operation(*source, 0, status)); sticky(*source, s, status);
}

STSYNC_TEST(windows_flat_policy_precancellation_and_cancel_between_every_public_operation) {
    auto s = fixture(); s->cancelled->store(true); WindowsFlatStatus status;
    STSYNC_CHECK(!open_source(s, status)); STSYNC_CHECK(status.code == Error::Cancelled && s->operations.empty()); clean(s);
    for (unsigned which = 0; which < 5; ++which) {
        auto state = fixture(); auto source = open_source(state, status);
        STSYNC_CHECK(source != nullptr); if (!source) continue; STSYNC_CHECK(prepare(*source, which, status));
        state->cancelled->store(true); STSYNC_CHECK(!operation(*source, which, status));
        STSYNC_CHECK(status.code == Error::Cancelled); sticky(*source, state, status);
    }
}

STSYNC_TEST(windows_flat_policy_every_backend_failure_cancellation_and_exception_is_sticky) {
    const auto run = [](WindowsFlatSource& source, WindowsFlatStatus& status) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            if (pass && !source.restart(status)) return false;
            auto entry = sentinel_entry(); const auto old = entry;
            if (!source.next(entry, status)) { STSYNC_CHECK(same_entry(entry, old)); return false; }
            if (!source.open_file(status)) return false;
            std::string output = "unchanged";
            if (!collect(source, output, status)) { STSYNC_CHECK(output == "unchanged"); return false; }
            entry = old;
            if (source.next(entry, status)) return false;
            STSYNC_CHECK(same_entry(entry, old));
            if (status.code != Error::None) return false;
        }
        return true;
    };
    auto baseline = fixture(); WindowsFlatStatus status; auto source = open_source(baseline, status);
    STSYNC_CHECK(source != nullptr); if (!source) return;
    const auto setup_calls = baseline->operations.size(); STSYNC_CHECK(run(*source, status));
    const auto operations = baseline->operations; source.reset(); clean(baseline);
    using Fault = FakeState::Fault;
    for (const auto fault : {Fault::Fail, Fault::Cancel, Fault::Throw, Fault::OutOfMemory, Fault::NullHandle, Fault::InvalidHandle}) {
        for (std::size_t at = 1; at <= operations.size(); ++at) {
            if ((fault == Fault::NullHandle || fault == Fault::InvalidHandle) && operations[at - 1] != "drive" &&
                operations[at - 1] != "directory" && operations[at - 1] != "leaf") continue;
            auto s = fixture(); s->fault = fault; s->fault_at = at; auto reader = open_source(s, status);
            if (at <= setup_calls) STSYNC_CHECK(!reader);
            else { STSYNC_CHECK(reader != nullptr); if (!reader) continue; STSYNC_CHECK(!run(*reader, status)); }
            STSYNC_CHECK(status.code != Error::None);
            if (fault == Fault::Cancel) STSYNC_CHECK(status.code == Error::Cancelled);
            if (fault == Fault::Throw || fault == Fault::OutOfMemory) STSYNC_CHECK(status.code == Error::Exception);
            if (reader) sticky(*reader, s, status);
            clean(s); reader.reset(); clean(s); STSYNC_CHECK(s->destroyed == 1);
        }
    }
}

#if !defined(_WIN32)
STSYNC_TEST(windows_flat_policy_native_entry_is_unsupported_off_windows) {
    WindowsFlatStatus status; STSYNC_CHECK(!WindowsFlatSource::open(u"C:\\source", status));
    STSYNC_CHECK(status.code == Error::Unsupported);
}
#endif

#if defined(_WIN32) && defined(STSYNC_WINDOWS_FLAT_NATIVE_PROBE)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>

namespace {
// Every fixture is self-created. Missing NTFS/native prerequisites fail this
// explicitly enabled probe; they are never converted into passing skips.
// Privileged junction/reparse and mapping-writer probes remain separate pending
// acceptance requirements; these tests make no freeze or whole-tree claim.
struct NativeFlatFixture {
    std::filesystem::path base, root;
    NativeFlatFixture() {
        const auto temp = std::filesystem::temp_directory_path();
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            const auto candidate = temp / ("stsync-flat-native-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(GetTickCount64()) + "-" + std::to_string(attempt));
            if (std::filesystem::create_directory(candidate)) { base = candidate; break; }
        }
        if (base.empty()) throw std::runtime_error("Cannot create dedicated native flat fixture");
        root = base / "source"; std::filesystem::create_directory(root);
    }
    ~NativeFlatFixture() { std::error_code ignored; std::filesystem::remove_all(base, ignored); }
    void cleanup() {
        // The passing path must establish release of all native pins. The
        // destructor remains best-effort only for exception unwinding.
        std::error_code error;
        std::filesystem::remove_all(base, error); STSYNC_CHECK(!error);
        error.clear();
        const bool remains = std::filesystem::exists(base, error);
        STSYNC_CHECK(!error && !remains);
    }
    std::filesystem::path leaf(std::u16string_view name = u"file.bin") const { return root / std::filesystem::path(name); }
    void write(std::string_view bytes, std::u16string_view name = u"file.bin") {
        std::ofstream stream(leaf(name), std::ios::binary | std::ios::trunc);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); stream.close();
        if (!stream) throw std::runtime_error("Native flat fixture write failed");
    }
    std::unique_ptr<WindowsFlatSource> open(WindowsFlatStatus& status) const {
        auto source = WindowsFlatSource::open(root.u16string(), status);
        if (!source) throw std::runtime_error("Native prerequisite unavailable; acceptance NOT established: " + status.detail);
        return source;
    }
};
struct NativeHandle {
    HANDLE value{INVALID_HANDLE_VALUE};
    bool reset() noexcept {
        const auto old = std::exchange(value, INVALID_HANDLE_VALUE);
        return old == INVALID_HANDLE_VALUE || old == nullptr || CloseHandle(old) != FALSE;
    }
    ~NativeHandle() { reset(); }
};
}

STSYNC_TEST(windows_flat_native_zero_binary_unicode_and_fresh_second_pass) {
    NativeFlatFixture f; const std::string binary("a\0b\xff\r\n", 6);
    f.write({}, u"empty"); f.write(binary, u"雪-\U0001f642.bin"); WindowsFlatStatus status;
    auto source = f.open(status); std::map<std::u16string, std::string> received; WindowsFlatEntry entry;
    while (source->next(entry, status)) {
        STSYNC_CHECK(!entry.directory); STSYNC_CHECK(source->open_file(status)); std::string output;
        STSYNC_CHECK(collect(*source, output, status)); received.emplace(entry.name, output);
    }
    STSYNC_CHECK(status.code == Error::None && received.size() == 2);
    STSYNC_CHECK(received[u"empty"].empty() && received[u"雪-\U0001f642.bin"] == binary);
    f.write("second pass", u"雪-\U0001f642.bin"); STSYNC_CHECK(source->restart(status)); received.clear();
    while (source->next(entry, status)) {
        STSYNC_CHECK(source->open_file(status)); std::string output;
        STSYNC_CHECK(collect(*source, output, status)); received.emplace(entry.name, output);
    }
    STSYNC_CHECK(status.code == Error::None && received.size() == 2);
    STSYNC_CHECK(received[u"雪-\U0001f642.bin"] == "second pass");
    source.reset(); f.cleanup();
}

STSYNC_TEST(windows_flat_native_replacement_between_enumeration_and_open_is_rejected) {
    NativeFlatFixture f; f.write("original"); WindowsFlatStatus status; auto source = f.open(status); WindowsFlatEntry entry;
    STSYNC_CHECK(source->next(entry, status) && entry.name == u"file.bin");
    std::filesystem::rename(f.leaf(), f.base / "original"); f.write("replaced");
    STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None);
    source.reset(); f.cleanup();
}

STSYNC_TEST(windows_flat_native_ordinary_held_writer_is_rejected) {
    NativeFlatFixture f; f.write("original");
    NativeHandle writer{CreateFileW(f.leaf().c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (writer.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Held-writer fixture unavailable: " + std::to_string(GetLastError()));
    WindowsFlatStatus status; auto source = f.open(status); WindowsFlatEntry entry;
    STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None);
    source.reset(); STSYNC_CHECK(writer.reset()); f.cleanup();
}

STSYNC_TEST(windows_flat_native_root_rename_is_pinned_until_source_destruction) {
    NativeFlatFixture f; f.write("ordinary"); WindowsFlatStatus status; auto source = f.open(status);
    const auto moved = f.base / "moved-source"; std::error_code error;
    std::filesystem::rename(f.root, moved, error); STSYNC_CHECK(static_cast<bool>(error));
    source.reset(); error.clear(); std::filesystem::rename(f.root, moved, error); STSYNC_CHECK(!error);
    f.cleanup();
}

STSYNC_TEST(windows_flat_native_hardlinked_file_is_rejected) {
    NativeFlatFixture f; f.write("ordinary"); std::error_code error;
    std::filesystem::create_hard_link(f.leaf(), f.base / "alias", error);
    if (error) throw std::runtime_error("Hardlink fixture unavailable; acceptance NOT established: " + error.message());
    WindowsFlatStatus status; auto source = f.open(status); WindowsFlatEntry entry;
    STSYNC_CHECK(source->next(entry, status)); STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None);
    source.reset(); f.cleanup();
}

STSYNC_TEST(windows_flat_native_directory_entry_is_rejected_without_recursion) {
    NativeFlatFixture f; std::filesystem::create_directory(f.leaf(u"nested")); WindowsFlatStatus status;
    auto source = f.open(status); WindowsFlatEntry entry;
    STSYNC_CHECK(source->next(entry, status) && entry.directory);
    STSYNC_CHECK(!source->open_file(status)); STSYNC_CHECK(status.code != Error::None);
    source.reset(); f.cleanup();
}
#endif
