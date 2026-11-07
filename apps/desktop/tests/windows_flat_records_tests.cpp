#include "windows_flat_source.hpp"
#include <test_support.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace stsync::desktop::test;
using Bytes = std::vector<std::byte>;
using Error = WindowsFlatError;

// Independent wire encoding uses the documented byte offsets, never the
// implementation's struct/offsetof or a copied parser. These are parser
// regressions, not evidence that any Windows API or NTFS behavior passed.
constexpr std::size_t prefix_bytes = 88;
constexpr std::size_t next_offset = 0;
constexpr std::size_t eof_offset = 40;
constexpr std::size_t allocation_offset = 48;
constexpr std::size_t name_length_offset = 60;

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.at(offset + i) = static_cast<std::byte>((value >> (i * 8)) & 0xff);
}
void put_u64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        bytes.at(offset + i) = static_cast<std::byte>((value >> (i * 8)) & 0xff);
}
Bytes record(std::u16string_view name, std::uint32_t next = 0) {
    Bytes bytes(prefix_bytes + name.size() * 2);
    put_u32(bytes, next_offset, next);
    put_u32(bytes, name_length_offset, static_cast<std::uint32_t>(name.size() * 2));
    put_u64(bytes, eof_offset, 12);
    put_u64(bytes, allocation_offset, 4096);
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto unit = static_cast<std::uint16_t>(name[i]);
        bytes.at(prefix_bytes + i * 2) = static_cast<std::byte>(unit & 0xff);
        bytes.at(prefix_bytes + i * 2 + 1) = static_cast<std::byte>(unit >> 8);
    }
    return bytes;
}
Bytes two_records() {
    auto bytes = record(u"a", 96);
    bytes.resize(96);
    const auto last = record(u"b");
    bytes.insert(bytes.end(), last.begin(), last.end());
    return bytes;
}

void check_status(bool accepted, const WindowsFlatStatus& status) {
    STSYNC_CHECK_EQ(status.code, accepted ? Error::None : Error::Enumeration);
    STSYNC_CHECK_EQ(status.native_error, 0u);
    STSYNC_CHECK_EQ(status.detail.empty(), accepted);
}
} // namespace

STSYNC_TEST(windows_flat_directory_records_validate_124_structural_inputs) {
    std::size_t count = 0;
    const auto check = [&](const Bytes& bytes, bool expected) {
        // A previous failure must not survive the parser seam's reset.
        WindowsFlatStatus status{Error::Exception, 123, "previous failure"};
        const auto accepted = validate_windows_flat_directory_records_for_test(bytes, status);
        STSYNC_CHECK_EQ(accepted, expected);
        check_status(accepted, status);
        ++count;
    };
    check(record(u"one.txt"), true);
    check(record(u"."), true);
    check(record(u".."), true);
    check(record(u"目录𠜎.txt"), true);
    check(record(std::u16string(255, u'a')), true);
    check(record(std::u16string(256, u'a')), false);
    check(record(u""), false);
    check(Bytes{}, false);
    check(Bytes(65537), false);
    for (auto name : {u"a\\b", u"a/b", u"a:b"}) check(record(name), false);
    check(record(std::u16string_view(u"a\0b", 3)), false);
    const auto good = record(u"a");
    for (std::size_t size = 0; size < good.size(); ++size) {
        auto truncated = good;
        truncated.resize(size);
        check(truncated, false);
    }
    for (std::uint32_t bad : {0u, 1u, 3u, 512u, 0xffffffffu}) {
        auto malformed = good;
        put_u32(malformed, name_length_offset, bad);
        check(malformed, false);
    }
    for (std::uint32_t bad : {1u, 8u, 80u, 88u, 90u, 96u, 65536u, 0xffffffffu}) {
        auto malformed = good;
        put_u32(malformed, next_offset, bad);
        check(malformed, false);
    }
    const auto multi = two_records();
    check(multi, true);
    auto missing_tail = multi;
    missing_tail.resize(96);
    check(missing_tail, false);
    auto bad_tail = multi;
    put_u32(bad_tail, 96 + name_length_offset, 512);
    check(bad_tail, false);
    auto unlinked = multi;
    put_u32(unlinked, next_offset, 0);
    check(unlinked, false);
    auto final_padding = good;
    final_padding.resize(96);
    check(final_padding, true);
    final_padding.resize(97);
    check(final_padding, false);
    for (auto offset : {eof_offset, allocation_offset}) {
        auto negative = good;
        put_u64(negative, offset, std::numeric_limits<std::uint64_t>::max());
        check(negative, false);
    }
    STSYNC_CHECK_EQ(count, std::size_t{124});
}

STSYNC_TEST(windows_flat_directory_records_survive_20000_deterministic_mutations) {
    const auto original = two_records();
    std::uint32_t random = 0x12345678;
    std::size_t accepted_count = 0;
    std::size_t rejected_count = 0;
    for (unsigned i = 0; i < 20000; ++i) {
        auto mutated = original;
        random = random * 1664525u + 1013904223u;
        const std::size_t at = random % mutated.size();
        random = random * 1664525u + 1013904223u;
        mutated[at] = static_cast<std::byte>(random & 0xff);
        WindowsFlatStatus status{Error::Exception, 123, "previous failure"};
        const auto accepted = validate_windows_flat_directory_records_for_test(mutated, status);
        check_status(accepted, status);
        if (accepted) ++accepted_count;
        else ++rejected_count;
    }
    // Valid metadata/name mutations may succeed. Requiring both outcomes
    // prevents a vacuous always-accept or always-reject implementation.
    STSYNC_CHECK(accepted_count > 0);
    STSYNC_CHECK(rejected_count > 0);
    STSYNC_CHECK_EQ(accepted_count + rejected_count, std::size_t{20000});
}
