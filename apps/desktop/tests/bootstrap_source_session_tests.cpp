#include "bootstrap_source_session.hpp"
#include <test_support.hpp>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>

#if defined(__linux__)
#include <cstdlib>
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace stsync::desktop::test;
namespace protocol = stsync::protocol;
using Error = SourceReadError;
static_assert(!std::is_copy_constructible_v<BootstrapSourceSessionForTest>);
static_assert(!std::is_copy_constructible_v<BootstrapSourceStreamForTest>);
static_assert(!std::is_constructible_v<BootstrapSourceStreamForTest, fs::path>);
static_assert(!std::is_convertible_v<SourceFixtureFileObservation, protocol::BootstrapMessage>);
SourceFixtureBinding binding() {
    SourceFixtureBinding b;
    b.device_id = "fixture-device"; b.grant_generation = 4; b.granted_at_ms = 100;
    auto& p = b.prepare;
    p.op = "prepare"; p.job_id = "job"; p.mapping_id = "mapping"; p.root_id = "root";
    p.envelope.request_id = "request"; p.envelope.session_id = "session";
    p.envelope.task_id = p.job_id; p.envelope.instance_id = "instance";
    p.categories = {"source", "user_data", "plugins", "other"};
    p.max_bytes = 1'000'000; p.max_file_bytes = 500'000;
    return b;
}
#if defined(__linux__)
void require(bool value, const std::string& detail = "fixture prerequisite failed") {
    if (!value) throw std::runtime_error(detail);
}
struct Fixture {
    fs::path base, root;
    Fixture() {
        auto pattern = (fs::canonical(fs::temp_directory_path()) / "stsync-session-XXXXXX").string();
        const auto result = ::mkdtemp(pattern.data());
        require(result != nullptr); base = result; root = base / "source"; fs::create_directory(root);
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(base, ignored); }
    void write(const std::string& relative, const std::string& bytes) const {
        const auto path = root / relative; fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); require(out.good());
    }
};
std::unique_ptr<BootstrapSourceSessionForTest> session(const Fixture& f, const SourceFixtureBinding& b,
    SourceReaderTestHooks hooks = {}, SourceSessionHooksForTest session_hooks = {}, SourceReaderLimits limits = {}) {
    SourceReadStatus status;
    auto result = BootstrapSourceSessionForTest::open(f.root, b, status, limits, std::move(hooks), std::move(session_hooks));
    require(result != nullptr, status.detail); return result;
}
BootstrapSourceEntry first_file(BootstrapSourceSessionForTest& s, const SourceFixtureBinding& b) {
    BootstrapSourceEntry entry; SourceReadStatus status;
    while (s.next(b, entry, status)) if (entry.kind() == SourceEntryKind::File) return entry;
    throw std::runtime_error("No fixture file: " + status.detail);
}
std::unique_ptr<BootstrapSourceStreamForTest> stream(BootstrapSourceSessionForTest& s,
    const SourceFixtureBinding& b, const BootstrapSourceEntry& entry) {
    SourceReadStatus status; auto result = s.open_file(b, entry, status);
    require(result != nullptr, status.detail); return result;
}
std::pair<std::string, SourceFixtureFileObservation> consume(BootstrapSourceStreamForTest& file,
    const SourceFixtureBinding& b, std::size_t maximum = 64 * 1024) {
    std::array<std::byte, 100000> out;
    std::string data; SourceReadStatus status;
    for (;;) {
        const auto count = file.read(b, out, status);
        require(status.code == Error::None, status.detail); STSYNC_CHECK(count <= maximum);
        if (count == 0) break;
        data.append(reinterpret_cast<const char*>(out.data()), count);
    }
    auto result = file.finish(b, status); require(result.has_value(), status.detail);
    return {std::move(data), std::move(*result)};
}
void rejected_read(BootstrapSourceStreamForTest& file, const SourceFixtureBinding& b, Error expected) {
    std::array<std::byte, 100> out; out.fill(std::byte{0x55});
    SourceReadStatus status;
    STSYNC_CHECK_EQ(file.read(b, out, status), std::size_t{0}); STSYNC_CHECK_EQ(status.code, expected);
    STSYNC_CHECK(std::all_of(out.begin(), out.end(), [](auto x) { return x == std::byte{0x55}; }));
    STSYNC_CHECK(!file.finish(b, status)); STSYNC_CHECK_EQ(status.code, expected);
}

STSYNC_TEST(source_session_streams_native_bytes_and_hash_with_bounded_commits) {
    Fixture f; auto b = binding();
    std::map<std::string, std::string> expected{{"zero", ""}, {"large", std::string(170123, 'q')},
        {"\xe8\xb5\x84\xe6\x96\x99/\xf0\x9f\x8c\x9f.json", "Unicode contents"}};
    for (const auto& [path, bytes] : expected) f.write(path, bytes);
    auto s = session(f, b, {}, {}, {128, 1000, 4093});
    std::map<std::string, std::string> actual;
    BootstrapSourceEntry entry; SourceReadStatus status; std::uint64_t bytes = 0;
    while (s->next(b, entry, status)) {
        if (entry.kind() != SourceEntryKind::File) continue;
        auto file = stream(*s, b, entry); auto [data, observation] = consume(*file, b, 4093);
        STSYNC_CHECK_EQ(observation.relative_path, std::string(entry.relative_path()));
        STSYNC_CHECK_EQ(observation.bytes, data.size());
        STSYNC_CHECK_EQ(observation.digest, "sha256:" + stsync::core::sha256_hex(data));
        STSYNC_CHECK(observation.identity == entry.identity());
        bytes += data.size(); actual.emplace(observation.relative_path, std::move(data));
    }
    STSYNC_CHECK_EQ(status.code, Error::None); STSYNC_CHECK(actual == expected);
    STSYNC_CHECK_EQ(s->committed_bytes(), bytes);
    // Original fixture bytes are retained unchanged. This is not an atime claim.
    for (const auto& [path, wanted] : expected) {
        std::ifstream input(f.root / path, std::ios::binary);
        const std::string found{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        STSYNC_CHECK_EQ(found, wanted);
    }
}

STSYNC_TEST(source_session_invalid_initial_binding_never_opens_root) {
    auto baseline = binding();
    const std::vector<std::function<void(SourceFixtureBinding&)>> invalid{
        [](auto& b) { b.device_id.clear(); }, [](auto& b) { b.device_id = "bad\npeer"; },
        [](auto& b) { b.grant_generation = 0; }, [](auto& b) { b.prepare.op = "resume"; b.prepare.snapshot_id = "old"; },
        [](auto& b) { b.prepare.source_relative = "nested"; }, [](auto& b) { b.prepare.categories = {"other"}; },
        [](auto& b) { b.prepare.max_bytes = 0; }, [](auto& b) { b.prepare.envelope.task_id = "wrong"; },
        [](auto& b) { b.prepare.envelope.instance_id = std::string(129, 'x'); }};
    for (const auto& change : invalid) {
        auto b = baseline; change(b); bool touched = false;
        SourceReaderTestHooks hook; hook.at_boundary = [&](auto, auto) { touched = true; };
        SourceReadStatus status;
        auto s = BootstrapSourceSessionForTest::open("/definitely-not-a-fixture", b, status, {}, hook);
        STSYNC_CHECK(!s); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument); STSYNC_CHECK(!touched);
    }
}

STSYNC_TEST(source_session_binding_mutations_poison_streams_without_revival) {
    const std::vector<std::function<void(SourceFixtureBinding&)>> changes{
        [](auto& b) { b.device_id += "new"; }, [](auto& b) { ++b.grant_generation; },
        [](auto& b) { ++b.granted_at_ms; }, [](auto& b) { b.prepare.envelope.session_id += "new"; },
        [](auto& b) { b.prepare.envelope.request_id += "new"; }, [](auto& b) { b.prepare.envelope.instance_id += "new"; },
        [](auto& b) { b.prepare.job_id += "new"; b.prepare.envelope.task_id = b.prepare.job_id; },
        [](auto& b) { b.prepare.mapping_id += "new"; }, [](auto& b) { b.prepare.root_id += "new"; },
        [](auto& b) { b.prepare.categories.pop_back(); }, [](auto& b) { ++b.prepare.max_bytes; },
        [](auto& b) { ++b.prepare.max_file_bytes; }, [](auto& b) { b.prepare.source_relative = "new"; }};
    for (const auto& change : changes) {
        Fixture f; f.write("file", "content"); auto b = binding(); auto s = session(f, b);
        auto entry = first_file(*s, b); auto file = stream(*s, b, entry); auto changed = b; change(changed);
        rejected_read(*file, changed, Error::Changed); rejected_read(*file, b, Error::Changed);
        SourceReadStatus status; STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Changed);
        STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
    }
}

STSYNC_TEST(source_session_categories_are_semantically_ordered) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); auto s = session(f, b);
    std::reverse(b.prepare.categories.begin(), b.prepare.categories.end());
    auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    STSYNC_CHECK_EQ(consume(*file, b).first, std::string("bytes"));
}

STSYNC_TEST(source_session_cross_session_entry_is_rejected_even_with_same_binding) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); auto a = session(f, b); auto c = session(f, b);
    auto foreign = first_file(*a, b); SourceReadStatus status;
    STSYNC_CHECK(!c->open_file(b, foreign, status)); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument);
    auto file = stream(*a, b, foreign); STSYNC_CHECK_EQ(consume(*file, b).first, std::string("bytes"));
}

STSYNC_TEST(source_session_revoke_before_read_and_owner_close_are_sticky) {
    for (bool destroy : {false, true}) {
        Fixture f; f.write("file", "bytes"); auto b = binding(); auto s = session(f, b);
        auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
        if (destroy) s.reset(); else s->revoke();
        rejected_read(*file, b, Error::Cancelled); rejected_read(*file, b, Error::Cancelled);
    }
}

STSYNC_TEST(source_session_revoke_during_native_read_preserves_caller_buffer) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); BootstrapSourceSessionForTest* owner = nullptr;
    SourceReaderTestHooks hooks;
    hooks.at_boundary = [&](auto point, auto) { if (point == SourceReaderHookPoint::AfterChunkRead) owner->revoke(); };
    auto s = session(f, b, hooks); owner = s.get(); auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    rejected_read(*file, b, Error::Cancelled); STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
}

STSYNC_TEST(source_session_revoke_after_native_verify_before_commit_discards_bytes) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); BootstrapSourceSessionForTest* owner = nullptr;
    SourceSessionHooksForTest hooks; hooks.before_read_commit = [&] { owner->revoke(); };
    auto s = session(f, b, {}, hooks); owner = s.get(); auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    rejected_read(*file, b, Error::Cancelled); STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
}

STSYNC_TEST(source_session_revoke_other_thread_does_not_wait_for_io_gate) {
    Fixture f; f.write("file", "bytes"); auto b = binding();
    std::mutex mutex; std::condition_variable cv; bool at_gate = false, revoked = false;
    SourceSessionHooksForTest hooks;
    hooks.before_read_commit = [&] {
        std::unique_lock lock(mutex); at_gate = true; cv.notify_all();
        require(cv.wait_for(lock, std::chrono::seconds(5), [&] { return revoked; }), "Revocation waited on the pre-commit callback");
    };
    auto s = session(f, b, {}, hooks); auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    std::thread revoker([&] {
        { std::unique_lock lock(mutex);
          if (!cv.wait_for(lock, std::chrono::seconds(5), [&] { return at_gate; })) return; }
        s->revoke();
        { std::lock_guard lock(mutex); revoked = true; } cv.notify_all();
    });
    rejected_read(*file, b, Error::Cancelled); revoker.join();
    STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
}

STSYNC_TEST(source_session_committed_earlier_block_cannot_be_revoked_retroactively) {
    Fixture f; f.write("file", "abcdef"); auto b = binding(); auto s = session(f, b);
    auto entry = first_file(*s, b); auto file = stream(*s, b, entry); SourceReadStatus status;
    std::array<std::byte, 3> out; STSYNC_CHECK_EQ(file->read(b, out, status), std::size_t{3});
    STSYNC_CHECK_EQ(status.code, Error::None); s->revoke();
    STSYNC_CHECK_EQ(std::string(reinterpret_cast<const char*>(out.data()), out.size()), std::string("abc"));
    STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{3}); rejected_read(*file, b, Error::Cancelled);
}

STSYNC_TEST(source_session_context_mutation_at_commit_is_rejected) {
    Fixture f; f.write("file", "bytes"); auto b = binding();
    SourceSessionHooksForTest hooks; hooks.before_read_commit = [&] { ++b.grant_generation; };
    auto s = session(f, b, {}, hooks); auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    rejected_read(*file, b, Error::Changed); STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
}

STSYNC_TEST(source_session_second_stream_poisoning_reaches_first_stream) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); auto s = session(f, b);
    auto entry = first_file(*s, b); auto file = stream(*s, b, entry); SourceReadStatus status;
    STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument);
    rejected_read(*file, b, Error::InvalidArgument);
}

STSYNC_TEST(source_session_enumeration_while_stream_active_poisoning_reaches_stream) {
    Fixture f; f.write("file", "bytes"); auto b = binding(); auto s = session(f, b, {}, {}, {128, 1, 65536});
    auto entry = first_file(*s, b);
    BootstrapSourceEntry ignored; SourceReadStatus status;
    auto file = stream(*s, b, entry);
    STSYNC_CHECK(!s->next(b, ignored, status)); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument);
    rejected_read(*file, b, Error::InvalidArgument);
}

STSYNC_TEST(source_session_actual_enumeration_error_blocks_old_entry) {
    Fixture f; f.write("a", "a"); f.write("b", "b"); auto b = binding();
    auto s = session(f, b, {}, {}, {128, 1, 65536}); auto old = first_file(*s, b);
    BootstrapSourceEntry next; SourceReadStatus status;
    STSYNC_CHECK(!s->next(b, next, status)); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
    STSYNC_CHECK(!s->open_file(b, old, status)); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
    s->revoke(); STSYNC_CHECK(!s->open_file(b, old, status)); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
}

STSYNC_TEST(source_session_file_change_poisoning_prevents_all_later_reads) {
    Fixture f; f.write("file", "before"); auto b = binding(); auto s = session(f, b);
    auto entry = first_file(*s, b); auto file = stream(*s, b, entry); f.write("file", "changed-longer");
    rejected_read(*file, b, Error::Changed); SourceReadStatus status;
    file.reset(); STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Changed);
}

STSYNC_TEST(source_session_limits_reject_before_content_read) {
    for (bool total : {false, true}) {
        Fixture f; f.write("file", "four"); auto b = binding();
        b.prepare.max_bytes = total ? 4 : 100; b.prepare.max_file_bytes = total ? 4 : 3;
        auto s = session(f, b); auto entry = first_file(*s, b); SourceReadStatus status;
        if (total) { auto file = stream(*s, b, entry); STSYNC_CHECK_EQ(consume(*file, b).first, std::string("four")); }
        STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
        STSYNC_CHECK_EQ(s->committed_bytes(), total ? std::uint64_t{4} : std::uint64_t{0});
    }
}

STSYNC_TEST(source_session_premature_finish_empty_buffer_and_double_finish_fail_closed) {
    for (int mode : {0, 1, 2}) {
        Fixture f; f.write("file", "bytes"); auto b = binding(); auto s = session(f, b);
        auto entry = first_file(*s, b); auto file = stream(*s, b, entry); SourceReadStatus status;
        if (mode == 0) STSYNC_CHECK(!file->finish(b, status));
        if (mode == 1) STSYNC_CHECK_EQ(file->read(b, {}, status), std::size_t{0});
        if (mode == 2) { (void)consume(*file, b); STSYNC_CHECK(!file->finish(b, status)); }
        STSYNC_CHECK_EQ(status.code, Error::InvalidArgument); rejected_read(*file, b, Error::InvalidArgument);
    }
}

STSYNC_TEST(source_session_abandoned_stream_releases_slot_but_keeps_io_budget) {
    Fixture f; f.write("file", "123456"); auto b = binding(); b.prepare.max_bytes = 9; b.prepare.max_file_bytes = 6;
    auto s = session(f, b); auto entry = first_file(*s, b); SourceReadStatus status;
    { auto file = stream(*s, b, entry); std::array<std::byte, 3> out; STSYNC_CHECK_EQ(file->read(b, out, status), std::size_t{3}); }
    { auto file = stream(*s, b, entry); STSYNC_CHECK_EQ(consume(*file, b).first, std::string("123456")); }
    STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{9});
    STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
}

STSYNC_TEST(source_session_root_rename_stays_pinned_and_does_not_issue_snapshot_proof) {
    Fixture f; f.write("file", "old bytes"); auto b = binding(); auto s = session(f, b);
    fs::rename(f.root, f.base / "old"); fs::create_directory(f.root); f.write("file", "replacement");
    auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
    STSYNC_CHECK_EQ(consume(*file, b).first, std::string("old bytes"));
    // Root pathname replacement and authorization-root replacement differ:
    // a changed grant is not accepted just because an old descriptor survives.
    ++b.grant_generation; rejected_read(*file, b, Error::Changed);
}
STSYNC_TEST(source_session_throwing_native_and_commit_hooks_poison_session) {
    for (int stage : {0, 1, 2, 3}) {
        Fixture f; f.write("file", "bytes"); auto b = binding(); bool enabled = false;
        SourceReaderTestHooks native;
        native.at_boundary = [&](auto point, auto) {
            if (enabled && ((stage == 0 && point == SourceReaderHookPoint::EntryDiscovered) ||
                (stage == 1 && point == SourceReaderHookPoint::AfterFileOpen) ||
                (stage == 2 && point == SourceReaderHookPoint::AfterChunkRead))) throw std::runtime_error("injected");
        };
        SourceSessionHooksForTest commit;
        commit.before_read_commit = [&] { if (stage == 3) throw std::runtime_error("injected"); };
        auto s = session(f, b, native, commit); SourceReadStatus status;
        if (stage == 0) {
            enabled = true; BootstrapSourceEntry entry;
            STSYNC_CHECK(!s->next(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Io);
            enabled = false; STSYNC_CHECK(!s->next(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Io);
        } else {
            auto entry = first_file(*s, b); enabled = true;
            if (stage == 1) {
                STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Io);
            } else {
                auto file = stream(*s, b, entry); rejected_read(*file, b, Error::Io);
            }
            enabled = false; STSYNC_CHECK(!s->open_file(b, entry, status)); STSYNC_CHECK_EQ(status.code, Error::Io);
        }
        STSYNC_CHECK_EQ(s->committed_bytes(), std::uint64_t{0});
    }
}

STSYNC_TEST(source_session_fixed_sha256_vectors_empty_and_abc) {
    const std::array vectors{
        std::pair{"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        std::pair{"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}};
    for (const auto& [data, digest] : vectors) {
        Fixture f; f.write("file", data); auto b = binding(); auto s = session(f, b);
        auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
        const auto result = consume(*file, b);
        STSYNC_CHECK_EQ(result.first, std::string(data));
        STSYNC_CHECK_EQ(result.second.digest, std::string("sha256:") + digest);
    }
}

std::size_t descriptor_count() {
    DIR* entries = ::opendir("/proc/self/fd"); require(entries != nullptr);
    std::size_t count = 0;
    while (const auto* entry = ::readdir(entries)) if (entry->d_name[0] != '.') ++count;
    ::closedir(entries); return count;
}
STSYNC_TEST(source_session_retained_entry_cost_is_explicit_and_descriptors_are_released) {
    Fixture f; auto b = binding();
    for (int i = 0; i < 24; ++i) f.write("dir" + std::to_string(i) + "/file", "content");
    const auto baseline = descriptor_count();
    {
        std::vector<BootstrapSourceEntry> retained;
        auto s = session(f, b); SourceReadStatus status; BootstrapSourceEntry entry;
        while (s->next(b, entry, status)) retained.push_back(std::move(entry));
        STSYNC_CHECK_EQ(status.code, Error::None); s.reset();
        STSYNC_CHECK(descriptor_count() > baseline); // Caller-retained directory chains.
    }
    STSYNC_CHECK_EQ(descriptor_count(), baseline);
    for (int repeat = 0; repeat < 50; ++repeat) {
        auto s = session(f, b); auto entry = first_file(*s, b); auto file = stream(*s, b, entry);
        s.reset(); rejected_read(*file, b, Error::Cancelled);
    }
    STSYNC_CHECK_EQ(descriptor_count(), baseline);
}

protocol::BootstrapMessage codec_roundtrip(const protocol::BootstrapMessage& message) {
    protocol::BootstrapMessage decoded; std::string error;
    require(protocol::bootstrap_from_json(protocol::bootstrap_to_json(message),
        protocol::bootstrap_frame_type(message.op), decoded, &error), error);
    return decoded;
}
STSYNC_TEST(source_session_native_observations_feed_synthetic_protocol_integrity_flow) {
    // The test harness fabricates snapshot IDs and source categories, not the
    // read-session component. This never enters a production publication queue.
    Fixture f; auto b = binding(); b.prepare.categories = {"source"};
    for (int i = 0; i < 41; ++i) {
        std::ostringstream path; path << "file" << std::setw(3) << std::setfill('0') << i;
        f.write(path.str(), i == 0 ? "" : (i == 40 ? std::string(130001, 'x') : "bytes-" + std::to_string(i)));
    }
    auto s = session(f, b); SourceReadStatus status; BootstrapSourceEntry entry;
    std::map<std::string, SourceFixtureFileObservation> observed;
    while (s->next(b, entry, status)) {
        auto file = stream(*s, b, entry); auto result = consume(*file, b);
        observed.emplace(result.second.relative_path, std::move(result.second));
    }
    STSYNC_CHECK_EQ(status.code, Error::None); STSYNC_CHECK_EQ(observed.size(), std::size_t{41});
    std::vector<protocol::BootstrapEntry> index;
    stsync::core::Sha256 hash; std::uint64_t total = 0;
    for (const auto& [path, value] : observed) {
        index.push_back({index.size(), path, "source", "fixture-source", value.digest, value.bytes});
        hash.update(protocol::bootstrap_index_line(index.back())); total += value.bytes;
    }
    auto ready = b.prepare; ready.op = "ready"; ready.snapshot_id = "SYNTHETIC-NOT-SOURCE-PROOF";
    ready.scope_digest = protocol::bootstrap_scope_digest(b.prepare); ready.total_files = index.size();
    ready.total_bytes = total; ready.index_digest = "sha256:" + stsync::core::to_lower_hex(hash.finish());
    ready = codec_roundtrip(ready);
    auto complete = ready; complete.op = "complete"; complete = codec_roundtrip(complete);
    protocol::BootstrapVerifier guard(codec_roundtrip(b.prepare), ready);
    protocol::BootstrapVerifier premature(codec_roundtrip(b.prepare), ready);
    STSYNC_CHECK(!premature.complete(complete));
    for (std::size_t start = 0, sequence = 0; start < index.size(); start += 32, ++sequence) {
        const auto end = std::min(index.size(), start + 32);
        auto page = ready; page.op = "page"; page.sequence = sequence; page.more = end < index.size();
        page.entries.assign(index.begin() + static_cast<std::ptrdiff_t>(start), index.begin() + static_cast<std::ptrdiff_t>(end));
        STSYNC_CHECK(guard.accept_page(codec_roundtrip(page)));
        for (std::size_t i = start; i < end; ++i) {
            auto verified = ready; verified.op = "file_verified"; verified.stream_id = 1;
            verified.entry = index[i]; verified.transferred_bytes = index[i].size_bytes;
            const auto& actual = observed.at(index[i].path);
            STSYNC_CHECK(guard.accept_verified(codec_roundtrip(verified), actual.bytes, actual.digest));
        }
    }
    STSYNC_CHECK(guard.complete(complete)); STSYNC_CHECK_EQ(guard.verified_files(), std::uint64_t{41});
    STSYNC_CHECK_EQ(total, s->committed_bytes());
    // Corrupt byte observations cannot be accepted by the public verifier.
    protocol::BootstrapVerifier corrupt(b.prepare, ready);
    auto page = ready; page.op = "page"; page.sequence = 0; page.more = true;
    page.entries.assign(index.begin(), index.begin() + 32); STSYNC_CHECK(corrupt.accept_page(codec_roundtrip(page)));
    auto verified = ready; verified.op = "file_verified"; verified.stream_id = 1;
    verified.entry = index.front(); verified.transferred_bytes = verified.entry.size_bytes;
    STSYNC_CHECK(!corrupt.accept_verified(codec_roundtrip(verified), verified.entry.size_bytes,
        "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

#else
STSYNC_TEST(source_session_non_linux_fails_closed_without_native_reader) {
    SourceReadStatus status;
    auto s = BootstrapSourceSessionForTest::open("/unused", binding(), status);
    STSYNC_CHECK(!s); STSYNC_CHECK_EQ(status.code, Error::Unsupported);
}
#endif
} // namespace
