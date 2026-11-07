#include "bootstrap_source_session.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <mutex>
#include <utility>

namespace stsync::desktop::test {
namespace {
constexpr std::size_t maximum_commit_bytes = 64 * 1024;
struct BindingKey {
    std::string device, prepare;
    std::uint64_t generation{}, granted_at{};
    bool operator==(const BindingKey&) const = default;
};
std::optional<BindingKey> key(const SourceFixtureBinding& binding) {
    const auto& p = binding.prepare;
    if (binding.device_id.empty() || binding.device_id.size() > 128 ||
        std::any_of(binding.device_id.begin(), binding.device_id.end(),
                    [](unsigned char c) { return c < 32 || c == 127; }) ||
        binding.grant_generation == 0 || p.envelope.instance_id.size() > 128 ||
        std::any_of(p.envelope.instance_id.begin(), p.envelope.instance_id.end(),
                    [](unsigned char c) { return c < 32 || c == 127; }) || p.op != "prepare" ||
        !p.source_relative.empty() || !protocol::validate_bootstrap(p)) return {};
    protocol::BootstrapMessage normalized;
    normalized.envelope = p.envelope;
    normalized.op = p.op; normalized.job_id = p.job_id;
    normalized.mapping_id = p.mapping_id; normalized.root_id = p.root_id;
    normalized.categories = p.categories;
    normalized.max_bytes = p.max_bytes; normalized.max_file_bytes = p.max_file_bytes;
    std::sort(normalized.categories.begin(), normalized.categories.end());
    return BindingKey{binding.device_id,
        protocol::write_canonical(protocol::bootstrap_to_json(normalized)),
        binding.grant_generation, binding.granted_at_ms};
}
struct SessionState {
    mutable std::mutex mutex;
    const BindingKey binding;
    const std::uint64_t max_bytes, max_file_bytes;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    SourceReadStatus failure;
    std::uint64_t bytes{};
    bool active{};
    SourceSessionHooksForTest hooks;
    SessionState(BindingKey value, const protocol::BootstrapMessage& prepare)
        : binding(std::move(value)), max_bytes(prepare.max_bytes), max_file_bytes(prepare.max_file_bytes) {}
    // Caller holds mutex; these functions never call I/O or external code.
    bool fail(SourceReadStatus& status, SourceReadError code, const std::string& detail) {
        if (failure.code == SourceReadError::None) failure = {code, detail};
        cancelled->store(true, std::memory_order_release);
        status = failure;
        return false;
    }
    bool check(const std::optional<BindingKey>& current, SourceReadStatus& status) {
        if (failure.code != SourceReadError::None) { status = failure; return false; }
        if (!current || *current != binding)
            return fail(status, SourceReadError::Changed, "Fixture source binding changed");
        status = {};
        return true;
    }
    void poison(SourceReadStatus& status) {
        const auto observed = status;
        std::lock_guard lock(mutex);
        fail(status, observed.code, observed.detail);
    }
};
// Covers allocation failures in post-I/O key/result construction as well as
// exceptions escaping test seams. Never formats diagnostics while unwinding.
struct PoisonOnException {
    SessionState& state;
    int count{std::uncaught_exceptions()};
    ~PoisonOnException() {
        if (std::uncaught_exceptions() <= count) return;
        std::lock_guard lock(state.mutex);
        if (state.failure.code == SourceReadError::None) state.failure.code = SourceReadError::Io;
        state.cancelled->store(true, std::memory_order_release);
    }
};
} // namespace
struct BootstrapSourceSessionForTest::Impl {
    std::shared_ptr<SessionState> state;
    std::unique_ptr<BootstrapSourceReader> reader;
};
struct BootstrapSourceStreamForTest::Impl {
    std::shared_ptr<SessionState> state;
    std::unique_ptr<BootstrapSourceReadHandle> handle;
    SourceNativeIdentity identity;
    std::string path;
    core::Sha256 hash;
    std::uint64_t bytes{};
    bool eof{}, finished{};
    ~Impl() {
        // Close before making the slot reusable. Never retain an abandoned
        // source handle in a completed stream object.
        handle.reset();
        std::lock_guard lock(state->mutex);
        state->active = false;
    }
};

BootstrapSourceSessionForTest::BootstrapSourceSessionForTest(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}
BootstrapSourceSessionForTest::~BootstrapSourceSessionForTest() { revoke(); }
std::unique_ptr<BootstrapSourceSessionForTest> BootstrapSourceSessionForTest::open(
    const std::filesystem::path& fixture_root, const SourceFixtureBinding& binding,
    SourceReadStatus& status, SourceReaderLimits limits, SourceReaderTestHooks hooks,
    SourceSessionHooksForTest session_hooks) {
    status = {};
    auto normalized = key(binding);
    if (!normalized) {
        status = {SourceReadError::InvalidArgument, "Invalid fixture context, prepare or nonempty source_relative"};
        return {};
    }
    auto impl = std::make_unique<Impl>();
    impl->state = std::make_shared<SessionState>(std::move(*normalized), binding.prepare);
    impl->state->hooks = std::move(session_hooks);
    // The underlying reader also enforces its own lower configured limit.
    limits.maximum_chunk_bytes = std::min(limits.maximum_chunk_bytes, maximum_commit_bytes);
    try {
        impl->reader = BootstrapSourceReader::open(fixture_root, status, impl->state->cancelled,
                                                   limits, std::move(hooks));
    } catch (...) {
        status = {SourceReadError::Io, "Fixture source open threw"};
        return {};
    }
    if (!impl->reader) return {};
    return std::unique_ptr<BootstrapSourceSessionForTest>(new BootstrapSourceSessionForTest(std::move(impl)));
}
void BootstrapSourceSessionForTest::revoke() {
    std::lock_guard lock(m_impl->state->mutex);
    // No allocation or status-string copy, including owner destruction.
    auto& state = *m_impl->state;
    if (state.failure.code == SourceReadError::None) state.failure.code = SourceReadError::Cancelled;
    state.cancelled->store(true, std::memory_order_release);
}
std::uint64_t BootstrapSourceSessionForTest::committed_bytes() const {
    std::lock_guard lock(m_impl->state->mutex);
    return m_impl->state->bytes;
}
bool BootstrapSourceSessionForTest::next(const SourceFixtureBinding& current,
    BootstrapSourceEntry& output, SourceReadStatus& status) {
    auto& state = *m_impl->state;
    PoisonOnException unwind{state};
    const auto before = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(before, status)) return false;
        if (state.active)
            return state.fail(status, SourceReadError::InvalidArgument, "An active fixture stream must be closed first");
    }
    BootstrapSourceEntry candidate;
    bool found = false;
    try { found = m_impl->reader->next(candidate, status); }
    catch (...) { status = {SourceReadError::Io, "Fixture source enumeration threw"}; }
    if (status.code != SourceReadError::None) { state.poison(status); return false; }
    const auto after = key(current);
    BootstrapSourceEntry retired;
    std::lock_guard lock(state.mutex);
    if (!state.check(after, status)) return false;
    if (found) {
        retired = std::move(output);
        output = std::move(candidate);
    }
    // retired was declared before lock: its retained descriptors close after unlock.
    return found;
}
std::unique_ptr<BootstrapSourceStreamForTest> BootstrapSourceSessionForTest::open_file(
    const SourceFixtureBinding& current, const BootstrapSourceEntry& entry, SourceReadStatus& status) {
    auto& state = *m_impl->state;
    PoisonOnException unwind{state};
    const auto before = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(before, status)) return {};
        if (state.active) {
            state.fail(status, SourceReadError::InvalidArgument, "Only one fixture source stream is allowed"); return {};
        }
        if (entry.identity().size > state.max_file_bytes || entry.identity().size > state.max_bytes - state.bytes) {
            state.fail(status, SourceReadError::LimitExceeded, "Fixture source read budget exhausted"); return {};
        }
    }
    std::unique_ptr<BootstrapSourceReadHandle> handle;
    try { handle = m_impl->reader->open_file(entry, status); }
    catch (...) { status = {SourceReadError::Io, "Fixture source file open threw"}; }
    if (!handle) { state.poison(status); return {}; }
    auto stream = std::make_unique<BootstrapSourceStreamForTest::Impl>();
    stream->state = m_impl->state;
    stream->identity = handle->measured_identity();
    stream->path = std::string(entry.relative_path());
    stream->handle = std::move(handle);
    const auto after = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(after, status)) return {};
        state.active = true;
    }
    return std::unique_ptr<BootstrapSourceStreamForTest>(new BootstrapSourceStreamForTest(std::move(stream)));
}
BootstrapSourceStreamForTest::BootstrapSourceStreamForTest(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}
BootstrapSourceStreamForTest::~BootstrapSourceStreamForTest() = default;
std::size_t BootstrapSourceStreamForTest::read(const SourceFixtureBinding& current,
    std::span<std::byte> output, SourceReadStatus& status) {
    auto& file = *m_impl;
    auto& state = *file.state;
    PoisonOnException unwind{state};
    const auto before = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(before, status)) return 0;
        if (file.finished || output.empty()) {
            state.fail(status, SourceReadError::InvalidArgument, "Closed fixture stream or empty read buffer"); return 0;
        }
    }
    std::array<std::byte, maximum_commit_bytes> scratch;
    std::size_t count = 0;
    try {
        count = file.handle->read(std::span(scratch).first(std::min(output.size(), scratch.size())), status);
        if (status.code == SourceReadError::None && state.hooks.before_read_commit)
            state.hooks.before_read_commit();
    } catch (...) { status = {SourceReadError::Io, "Fixture source read or commit hook threw"}; }
    if (status.code != SourceReadError::None) { state.poison(status); file.handle.reset(); return 0; }
    const auto after = key(current);
    std::lock_guard lock(state.mutex);
    if (!state.check(after, status)) return 0;
    if (count > state.max_bytes - state.bytes || count > file.identity.size - file.bytes) {
        state.fail(status, SourceReadError::LimitExceeded, "Fixture source read exceeds bound length or budget");
        return 0;
    }
    // Linearization point shared with revoke. No callback or source read here.
    file.hash.update(scratch.data(), count);
    file.bytes += count;
    state.bytes += count;
    file.eof = count == 0;
    std::copy_n(scratch.begin(), count, output.begin());
    return count;
}
std::optional<SourceFixtureFileObservation> BootstrapSourceStreamForTest::finish(
    const SourceFixtureBinding& current, SourceReadStatus& status) {
    auto& file = *m_impl;
    auto& state = *file.state;
    PoisonOnException unwind{state};
    const auto before = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(before, status)) return {};
        if (file.finished || !file.eof || file.bytes != file.identity.size) {
            state.fail(status, SourceReadError::InvalidArgument, "Fixture stream has not reached complete EOF"); return {};
        }
    }
    bool verified = false;
    try { verified = file.handle->verify(status); }
    catch (...) { status = {SourceReadError::Io, "Fixture source final verification threw"}; }
    if (!verified) { state.poison(status); file.handle.reset(); return {}; }
    auto hash = file.hash;
    SourceFixtureFileObservation observation{file.path, "sha256:" + core::to_lower_hex(hash.finish()), file.bytes, file.identity};
    const auto after = key(current);
    {
        std::lock_guard lock(state.mutex);
        if (!state.check(after, status)) return {};
        file.finished = true;
    }
    file.handle.reset();
    // Keep the slot occupied until stream destruction, so an old finished
    // object's destructor can never release the slot of a newer stream.
    return observation;
}
} // namespace stsync::desktop::test
