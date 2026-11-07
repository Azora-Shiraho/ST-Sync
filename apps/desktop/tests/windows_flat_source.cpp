#include "windows_flat_source.hpp"
#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace stsync::desktop::test {
namespace {
using Error = WindowsFlatError;
bool fail(WindowsFlatStatus& status, Error code, const char* detail, std::uint32_t native = 0) noexcept {
    status.code = code; status.native_error = native;
    try { status.detail = detail; } catch (...) { status.detail.clear(); }
    return false;
}
void copy_status(WindowsFlatStatus& target, const WindowsFlatStatus& source) noexcept {
    target.code = source.code; target.native_error = source.native_error;
    try { target.detail = source.detail; } catch (...) { target.detail.clear(); }
}
bool valid_handle(std::uintptr_t value) {
    return value != 0 && value != std::numeric_limits<std::uintptr_t>::max();
}
bool component(std::u16string_view name) {
    if (name.empty() || name.size() > 255 || name == u"." || name == u".." ||
        name.back() == u'.' || name.back() == u' ') return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = name[i];
        if (c < 32 || std::u16string_view(u"<>:\"/\\|?*").find(c) != std::u16string_view::npos) return false;
        if (c >= 0xd800 && c <= 0xdbff) {
            if (++i == name.size() || name[i] < 0xdc00 || name[i] > 0xdfff) return false;
        } else if (c >= 0xdc00 && c <= 0xdfff) return false;
    }
    auto base = name.substr(0, name.find(u'.'));
    std::u16string upper(base);
    for (auto& c : upper) if (c >= u'a' && c <= u'z') c -= u'a' - u'A';
    if (upper == u"CON" || upper == u"PRN" || upper == u"AUX" || upper == u"NUL") return false;
    return !(upper.size() == 4 && (upper.starts_with(u"COM") || upper.starts_with(u"LPT")) &&
        upper[3] >= u'1' && upper[3] <= u'9');
}
bool same_file(const WindowsSourceMetadataSample& a, const WindowsSourceMetadataSample& b) {
    return a.file_type == b.file_type && a.id == b.id && a.standard == b.standard &&
        a.attribute_tag == b.attribute_tag && a.basic.creation_time == b.basic.creation_time &&
        a.basic.last_write_time == b.basic.last_write_time && a.basic.change_time == b.basic.change_time &&
        a.basic.attributes == b.basic.attributes;
}
struct Handle {
    WindowsFlatBackendForTest* backend{};
    std::uintptr_t value{};
    Handle() = default;
    Handle(WindowsFlatBackendForTest* b, std::uintptr_t v) : backend(b), value(v) {}
    ~Handle() { if (backend && valid_handle(value)) backend->close(value); }
    Handle(Handle&& other) noexcept : backend(other.backend), value(std::exchange(other.value, 0)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (backend && valid_handle(value)) backend->close(value);
            backend = other.backend; value = std::exchange(other.value, 0);
        }
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
struct Directory { Handle handle; WindowsSourceFileIdInfo identity; };
} // namespace

struct WindowsFlatSource::Impl {
    // Declared first so all handles are destroyed before their backend.
    std::unique_ptr<WindowsFlatBackendForTest> backend;
    std::shared_ptr<std::atomic_bool> cancelled;
    std::vector<Directory> ancestors;
    Handle file;
    std::optional<WindowsFlatEntry> current;
    std::optional<WindowsSourceMetadataSample> measured;
    std::optional<std::uint64_t> volume;
    WindowsFlatStatus failure;
    std::array<char, 256 * 1024> scratch{};
    std::uint64_t maximum_entries{}, entries{}, offset{};
    bool restart_next{true}, ended{}, eof{};
    bool cancellation(WindowsFlatStatus& status) const {
        return cancelled->load(std::memory_order_relaxed)
            ? fail(status, Error::Cancelled, "Flat source cancelled") : true;
    }
    void close_file() noexcept { file = {}; measured.reset(); offset = 0; eof = false; }
    void close_all() noexcept { close_file(); current.reset(); ancestors.clear(); }
    bool stop(WindowsFlatStatus& status) noexcept {
        failure.code = status.code == Error::None ? Error::Exception : status.code;
        failure.native_error = status.native_error;
        close_all();
        try { failure.detail = status.detail; } catch (...) { failure.detail.clear(); }
        copy_status(status, failure); return false;
    }
    bool ready(WindowsFlatStatus& status) {
        status = {};
        if (failure.code != Error::None) { copy_status(status, failure); return false; }
        if (!cancellation(status)) return stop(status);
        return true;
    }
    bool inspect(std::uintptr_t handle, bool directory, WindowsSourceMetadataSample& result, WindowsFlatStatus& status) {
        if (!cancellation(status)) return false;
        const auto observation = backend->inspect(handle, volume, cancelled.get());
        if (!cancellation(status)) return false;
        if (observation.status.code != WindowsSourceInspectionError::None || !observation.observation)
            return fail(status, Error::Inspection, "Flat source handle inspection failed", observation.status.native_error);
        result = observation.observation->second;
        if (volume && result.id.volume_serial_number != *volume)
            return fail(status, Error::Changed, "Flat source volume changed");
        if (result.standard.directory != directory)
            return fail(status, Error::Changed, "Flat source entry type changed");
        return true;
    }
    bool check_ancestors(WindowsFlatStatus& status) {
        for (const auto& ancestor : ancestors) {
            WindowsSourceMetadataSample fresh;
            if (!inspect(ancestor.handle.value, true, fresh, status)) return false;
            if (fresh.id != ancestor.identity) return fail(status, Error::Changed, "Flat source ancestor identity changed");
        }
        return cancellation(status);
    }
    bool retain(Handle handle, WindowsFlatStatus& status) {
        if (status.code != Error::None || !valid_handle(handle.value)) {
            if (status.code == Error::None) fail(status, Error::Open, "Flat source open returned no handle");
            return false;
        }
        WindowsSourceMetadataSample sample;
        if (!inspect(handle.value, true, sample, status)) return false;
        if (!volume) volume = sample.id.volume_serial_number;
        ancestors.push_back({std::move(handle), sample.id});
        return check_ancestors(status);
    }
    bool check_file(WindowsFlatStatus& status) {
        if (!measured || !valid_handle(file.value)) return fail(status, Error::InvalidArgument, "No current flat source file");
        if (!check_ancestors(status)) return false;
        WindowsSourceMetadataSample fresh;
        if (!inspect(file.value, false, fresh, status)) return false;
        if (!same_file(fresh, *measured)) return fail(status, Error::Changed, "Flat source file metadata changed");
        return check_ancestors(status);
    }
};

WindowsFlatSource::WindowsFlatSource(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
WindowsFlatSource::~WindowsFlatSource() = default;
std::unique_ptr<WindowsFlatSource> WindowsFlatSource::open(std::u16string_view root,
    WindowsFlatStatus& status, std::shared_ptr<std::atomic_bool> cancelled, std::uint64_t maximum_entries) {
    status = {};
    try {
        auto backend = make_windows_flat_native_backend(status);
        if (!backend || status.code != Error::None) return {};
        return open_for_test(root, std::move(backend), status, std::move(cancelled), maximum_entries);
    } catch (...) { fail(status, Error::Exception, "Flat source native setup exception"); return {}; }
}
std::unique_ptr<WindowsFlatSource> WindowsFlatSource::open_for_test(std::u16string_view root,
    std::unique_ptr<WindowsFlatBackendForTest> backend, WindowsFlatStatus& status,
    std::shared_ptr<std::atomic_bool> cancelled, std::uint64_t maximum_entries) {
    status = {};
    try {
        if (!backend || maximum_entries == 0 || maximum_entries > 1000000 || root.size() < 3 || root.size() > 32767 ||
            !((root[0] >= u'A' && root[0] <= u'Z') || (root[0] >= u'a' && root[0] <= u'z')) ||
            root[1] != u':' || root[2] != u'\\') {
            fail(status, Error::InvalidArgument, "Expected bounded drive-absolute flat source root"); return {};
        }
        std::vector<std::u16string_view> components;
        for (std::size_t begin = 3; begin < root.size();) {
            auto end = root.find(u'\\', begin);
            if (end == root.npos) end = root.size();
            const auto name = root.substr(begin, end - begin);
            if (!component(name) || components.size() == 64 || (end != root.size() && end + 1 == root.size())) {
                fail(status, Error::InvalidArgument, "Invalid flat source root component or depth"); return {};
            }
            components.push_back(name); begin = end + 1;
        }
        auto impl = std::make_unique<Impl>();
        impl->backend = std::move(backend);
        impl->cancelled = cancelled ? std::move(cancelled) : std::make_shared<std::atomic_bool>(false);
        impl->maximum_entries = maximum_entries;
        if (!impl->cancellation(status)) return {};
        Handle drive(impl->backend.get(), impl->backend->open_drive(root[0], status));
        if (status.code != Error::None || !valid_handle(drive.value)) {
            if (status.code == Error::None) fail(status, Error::Open, "Flat source drive open failed");
            return {};
        }
        if (!impl->backend->local_ntfs(drive.value, status)) {
            if (status.code == Error::None) fail(status, Error::Unsupported, "Flat source requires local NTFS");
            return {};
        }
        if (!impl->retain(std::move(drive), status)) return {};
        for (const auto name : components) {
            if (!impl->check_ancestors(status)) return {};
            Handle child(impl->backend.get(), impl->backend->open_child(impl->ancestors.back().handle.value, name, true, status));
            if (!impl->retain(std::move(child), status)) return {};
        }
        return std::unique_ptr<WindowsFlatSource>(new WindowsFlatSource(std::move(impl)));
    } catch (...) { fail(status, Error::Exception, "Flat source root setup exception"); return {}; }
}

bool WindowsFlatSource::next(WindowsFlatEntry& output, WindowsFlatStatus& status) {
    auto& impl = *m_impl;
    try {
        if (!impl.ready(status)) return false;
        impl.close_file(); impl.current.reset();
        if (!impl.check_ancestors(status)) return impl.stop(status);
        if (impl.ended) return false;
        WindowsFlatEntry entry; bool ended = false;
        if (!impl.backend->next(impl.ancestors.back().handle.value, impl.restart_next, entry, ended, status) || status.code != Error::None) {
            if (status.code == Error::None) fail(status, Error::Enumeration, "Flat source enumeration failed");
            return impl.stop(status);
        }
        impl.restart_next = false;
        if (!impl.check_ancestors(status)) return impl.stop(status);
        if (ended) { impl.ended = true; return false; }
        if (++impl.entries > impl.maximum_entries) { fail(status, Error::Limit, "Flat source entry limit exceeded"); return impl.stop(status); }
        const bool directory = (entry.attributes & windows_source_metadata::attribute_directory) != 0;
        if (!component(entry.name) || entry.directory != directory || entry.size < 0) {
            fail(status, Error::Enumeration, "Invalid flat source directory entry"); return impl.stop(status);
        }
        impl.current = entry;
        output = std::move(entry); return true;
    } catch (...) { fail(status, Error::Exception, "Flat source enumeration exception"); return impl.stop(status); }
}
bool WindowsFlatSource::open_file(WindowsFlatStatus& status) {
    auto& impl = *m_impl;
    try {
        if (!impl.ready(status)) return false;
        if (!impl.current || impl.measured) { fail(status, Error::InvalidArgument, "Flat source entry not available for open"); return impl.stop(status); }
        if (impl.current->directory) { fail(status, Error::Unsupported, "Flat source does not traverse directories"); return impl.stop(status); }
        constexpr auto unsupported = windows_source_metadata::attribute_reparse_point |
            windows_source_metadata::attribute_offline | windows_source_metadata::unsupported_attribute_0x40000 |
            windows_source_metadata::attribute_recall_on_data_access;
        if ((impl.current->attributes & unsupported) != 0 || impl.current->reparse_tag != 0) {
            fail(status, Error::Unsupported, "Flat source discovered unsupported attributes"); return impl.stop(status);
        }
        if (!impl.check_ancestors(status)) return impl.stop(status);
        impl.file = Handle(impl.backend.get(), impl.backend->open_child(impl.ancestors.back().handle.value, impl.current->name, false, status));
        if (status.code != Error::None || !valid_handle(impl.file.value)) {
            if (status.code == Error::None) fail(status, Error::Open, "Flat source leaf open failed");
            return impl.stop(status);
        }
        WindowsSourceMetadataSample sample;
        if (!impl.inspect(impl.file.value, false, sample, status)) return impl.stop(status);
        const auto& found = *impl.current;
        if (sample.id.file_id != found.file_id || sample.standard.end_of_file != found.size ||
            sample.basic.last_write_time != found.last_write_time || sample.basic.change_time != found.change_time ||
            sample.basic.attributes != found.attributes || sample.attribute_tag.reparse_tag != found.reparse_tag) {
            fail(status, Error::Changed, "Flat source discovery binding changed before open"); return impl.stop(status);
        }
        impl.measured = sample;
        if (!impl.check_file(status)) return impl.stop(status);
        return true;
    } catch (...) { fail(status, Error::Exception, "Flat source file open exception"); return impl.stop(status); }
}
std::size_t WindowsFlatSource::read(std::span<char> output, WindowsFlatStatus& status) {
    auto& impl = *m_impl;
    try {
        if (!impl.ready(status)) return 0;
        if (output.empty() || !impl.measured) { fail(status, Error::InvalidArgument, "Flat source read requires file and buffer"); impl.stop(status); return 0; }
        if (!impl.check_file(status)) { impl.stop(status); return 0; }
        const auto size = static_cast<std::uint64_t>(impl.measured->standard.end_of_file);
        const auto remaining = size - impl.offset;
        // An actual one-byte read at the measured end establishes EOF. It must
        // return zero; never deliver bytes beyond the original measured size.
        const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(remaining ? remaining : 1,
            std::min(output.size(), impl.scratch.size())));
        std::size_t count = 0;
        if (!impl.backend->read(impl.file.value, std::span<char>(impl.scratch.data(), amount), count, status) || status.code != Error::None) {
            if (status.code == Error::None) fail(status, Error::Read, "Flat source read failed");
            impl.stop(status); return 0;
        }
        if (count > amount || count > remaining || (count == 0 && remaining != 0)) {
            fail(status, Error::Read, "Flat source read length changed"); impl.stop(status); return 0;
        }
        if (!impl.check_file(status)) { impl.stop(status); return 0; }
        if (count == 0) impl.eof = true;
        std::copy_n(impl.scratch.begin(), count, output.begin()); impl.offset += count;
        return count;
    } catch (...) { fail(status, Error::Exception, "Flat source read exception"); impl.stop(status); return 0; }
}
bool WindowsFlatSource::finish(WindowsFlatStatus& status) {
    auto& impl = *m_impl;
    try {
        if (!impl.ready(status)) return false;
        if (!impl.measured || !impl.eof || impl.offset != static_cast<std::uint64_t>(impl.measured->standard.end_of_file)) {
            fail(status, Error::InvalidArgument, "Flat source finish requires exact length and EOF"); return impl.stop(status);
        }
        if (!impl.check_file(status)) return impl.stop(status);
        return true;
    } catch (...) { fail(status, Error::Exception, "Flat source finish exception"); return impl.stop(status); }
}
bool WindowsFlatSource::restart(WindowsFlatStatus& status) {
    auto& impl = *m_impl;
    try {
        if (!impl.ready(status)) return false;
        impl.close_file(); impl.current.reset();
        if (!impl.check_ancestors(status)) return impl.stop(status);
        impl.entries = 0; impl.ended = false; impl.restart_next = true;
        return true;
    } catch (...) { fail(status, Error::Exception, "Flat source restart exception"); return impl.stop(status); }
}
const WindowsSourceMetadataSample* WindowsFlatSource::opened_metadata() const noexcept {
    return m_impl->measured ? &*m_impl->measured : nullptr;
}
} // namespace stsync::desktop::test
