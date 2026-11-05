#include "windows_source_inspection.hpp"
#include <test_support.hpp>

#include <array>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <vector>

namespace {
using namespace stsync::desktop::test;
using namespace stsync::desktop::test::windows_source_metadata;
using Error = WindowsSourceInspectionError;
using Query = WindowsSourceQuery;
constexpr std::uintptr_t fake_handle = 0x10203040;
constexpr std::uint64_t fake_volume = 0x123456789abcdef0ULL;
constexpr std::array query_order{Query::FileType, Query::FileIdInfo, Query::FileBasicInfo,
                                 Query::FileStandardInfo, Query::FileAttributeTagInfo};

// These are fake-backend policy tests, even when compiled on Windows. No fixture
// opens files or exercises native handles, filesystem behavior, or kernel races.
static_assert(std::is_copy_constructible_v<WindowsSourceObservation>);
static_assert(std::is_copy_assignable_v<WindowsSourceInspectionResult>);
static_assert(sizeof(WindowsSourceFileIdInfo{}.file_id) == 16);

WindowsSourceMetadataSample ordinary_sample() {
    WindowsSourceMetadataSample sample;
    sample.file_type = file_type_disk;
    sample.id.volume_serial_number = fake_volume;
    for (std::size_t i = 0; i < sample.id.file_id.size(); ++i) {
        sample.id.file_id[i] = static_cast<std::uint8_t>(0x80 + i);
    }
    sample.basic = {100, 200, 300, 400, 0x20}; // ARCHIVE
    sample.standard = {4096, 31, 1, false, false};
    sample.attribute_tag = {sample.basic.attributes, 0};
    return sample;
}

void set_attributes(WindowsSourceMetadataSample& sample, std::uint32_t attributes) {
    sample.basic.attributes = attributes;
    sample.attribute_tag.attributes = attributes;
}

struct ScriptedBackend final : WindowsSourceQueryBackendForTest {
    struct Call { Query query; std::uintptr_t handle; };
    std::array<WindowsSourceMetadataSample, 2> samples{ordinary_sample(), ordinary_sample()};
    std::vector<Call> calls;
    std::optional<std::size_t> fail_at, cancel_at;
    std::uint32_t error = 5; // Diagnostic only, not an OS execution result.
    std::atomic_bool* cancellation{};

    template <typename T>
    WindowsSourceQueryResult perform(Query query, std::uintptr_t handle, T& output,
                                     T WindowsSourceMetadataSample::*member) {
        const auto index = calls.size();
        calls.push_back({query, handle});
        // Even failed calls fill their output, to detect accidental partial data
        // escaping the orchestration. Neither this data nor the handle is real.
        output = samples.at(index / query_order.size()).*member;
        if (cancel_at == index && cancellation) cancellation->store(true);
        return {fail_at != index, fail_at == index ? error : 0};
    }
    WindowsSourceQueryResult file_type(std::uintptr_t handle, std::uint32_t& value) override {
        return perform(Query::FileType, handle, value, &WindowsSourceMetadataSample::file_type);
    }
    WindowsSourceQueryResult file_id_info(std::uintptr_t handle, WindowsSourceFileIdInfo& value) override {
        return perform(Query::FileIdInfo, handle, value, &WindowsSourceMetadataSample::id);
    }
    WindowsSourceQueryResult basic_info(std::uintptr_t handle, WindowsSourceBasicInfo& value) override {
        return perform(Query::FileBasicInfo, handle, value, &WindowsSourceMetadataSample::basic);
    }
    WindowsSourceQueryResult standard_info(std::uintptr_t handle, WindowsSourceStandardInfo& value) override {
        return perform(Query::FileStandardInfo, handle, value, &WindowsSourceMetadataSample::standard);
    }
    WindowsSourceQueryResult attribute_tag_info(std::uintptr_t handle, WindowsSourceAttributeTagInfo& value) override {
        return perform(Query::FileAttributeTagInfo, handle, value, &WindowsSourceMetadataSample::attribute_tag);
    }
};

WindowsSourceInspectionResult inspect(ScriptedBackend& backend,
                                      std::optional<std::uint64_t> expected_volume = {}) {
    return inspect_windows_source_handle_for_test(fake_handle, backend, expected_volume, backend.cancellation);
}

void check_failure(const WindowsSourceInspectionResult& result, Error error) {
    STSYNC_CHECK_EQ(result.status.code, error);
    STSYNC_CHECK(!result.status.detail.empty());
    STSYNC_CHECK(!result.observation.has_value());
}

STSYNC_TEST(windows_source_policy_queries_two_rounds_in_order_preserves_full_metadata) {
    ScriptedBackend backend;
    const auto result = inspect(backend, fake_volume);
    STSYNC_CHECK_EQ(result.status.code, Error::None);
    STSYNC_CHECK(result.observation.has_value());
    STSYNC_CHECK_EQ(backend.calls.size(), std::size_t{10});
    for (std::size_t i = 0; i < backend.calls.size(); ++i) {
        STSYNC_CHECK_EQ(backend.calls[i].query, query_order[i % query_order.size()]);
        STSYNC_CHECK_EQ(backend.calls[i].handle, fake_handle);
    }
    if (!result.observation) return;
    for (const auto* sample : {&result.observation->first, &result.observation->second}) {
        STSYNC_CHECK_EQ(sample->file_type, file_type_disk);
        STSYNC_CHECK(sample->id == backend.samples[0].id);
        STSYNC_CHECK_EQ(sample->basic.creation_time, std::int64_t{100});
        STSYNC_CHECK_EQ(sample->basic.last_access_time, std::int64_t{200});
        STSYNC_CHECK_EQ(sample->basic.last_write_time, std::int64_t{300});
        STSYNC_CHECK_EQ(sample->basic.change_time, std::int64_t{400});
        STSYNC_CHECK_EQ(sample->basic.attributes, std::uint32_t{0x20});
        STSYNC_CHECK(sample->standard == backend.samples[0].standard);
        STSYNC_CHECK(sample->attribute_tag == backend.samples[0].attribute_tag);
    }
    const auto copy = *result.observation;
    STSYNC_CHECK(copy.first.id == result.observation->first.id);
}

STSYNC_TEST(windows_source_policy_rejects_null_and_invalid_handle_without_query) {
    for (const auto handle : {std::uintptr_t{0}, std::numeric_limits<std::uintptr_t>::max()}) {
        ScriptedBackend backend;
        check_failure(inspect_windows_source_handle_for_test(handle, backend), Error::InvalidHandle);
        STSYNC_CHECK(backend.calls.empty());
    }
}

STSYNC_TEST(windows_source_policy_every_query_failure_discards_partial_observations) {
    for (std::size_t i = 0; i < 10; ++i) {
        ScriptedBackend backend;
        backend.fail_at = i;
        const auto result = inspect(backend);
        check_failure(result, Error::QueryFailed);
        STSYNC_CHECK_EQ(result.status.query, query_order[i % query_order.size()]);
        STSYNC_CHECK_EQ(result.status.sample_number, static_cast<unsigned>(i / 5 + 1));
        STSYNC_CHECK_EQ(result.status.native_error, backend.error);
        STSYNC_CHECK_EQ(backend.calls.size(), i + 1);
    }
}

STSYNC_TEST(windows_source_policy_failed_query_with_zero_error_still_fails) {
    ScriptedBackend backend;
    backend.fail_at = 1;
    backend.error = 0;
    const auto result = inspect(backend);
    check_failure(result, Error::QueryFailed);
    STSYNC_CHECK_EQ(result.status.native_error, std::uint32_t{0});
    STSYNC_CHECK_EQ(backend.calls.size(), std::size_t{2}); // No legacy ID fallback.
}

STSYNC_TEST(windows_source_policy_cancellation_before_first_query) {
    std::atomic_bool cancelled{true};
    ScriptedBackend backend;
    backend.cancellation = &cancelled;
    check_failure(inspect(backend), Error::Cancelled);
    STSYNC_CHECK(backend.calls.empty());
}

STSYNC_TEST(windows_source_policy_cancellation_after_every_query_discards_all_data) {
    for (std::size_t i = 0; i < 10; ++i) {
        std::atomic_bool cancelled{false};
        ScriptedBackend backend;
        backend.cancellation = &cancelled;
        backend.cancel_at = i;
        const auto result = inspect(backend);
        check_failure(result, Error::Cancelled);
        STSYNC_CHECK_EQ(result.status.query, query_order[i % query_order.size()]);
        STSYNC_CHECK_EQ(result.status.sample_number, static_cast<unsigned>(i / 5 + 1));
        STSYNC_CHECK_EQ(backend.calls.size(), i + 1);
    }
}

STSYNC_TEST(windows_source_policy_cancellation_after_failed_query_wins_without_data) {
    std::atomic_bool cancelled{false};
    ScriptedBackend backend;
    backend.cancellation = &cancelled;
    backend.cancel_at = 9;
    backend.fail_at = 9;
    check_failure(inspect(backend), Error::Cancelled);
    STSYNC_CHECK_EQ(backend.calls.size(), std::size_t{10});
}

STSYNC_TEST(windows_source_policy_only_exact_disk_type_reaches_metadata_queries) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const std::uint32_t type : {0U, 2U, 3U, 0x8001U, 0xffffffffU}) {
            ScriptedBackend backend;
            backend.samples[round].file_type = type;
            const auto result = inspect(backend);
            check_failure(result, Error::NotDisk);
            STSYNC_CHECK_EQ(result.status.query, Query::FileType);
            STSYNC_CHECK_EQ(backend.calls.size(), round * 5 + 1);
        }
    }
}

STSYNC_TEST(windows_source_policy_attribute_queries_must_agree) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const std::uint32_t attribute : {1U, attribute_reparse_point, attribute_directory, attribute_offline}) {
            ScriptedBackend backend;
            backend.samples[round].attribute_tag.attributes ^= attribute;
            check_failure(inspect(backend), Error::InconsistentMetadata);
            STSYNC_CHECK_EQ(backend.calls.size(), (round + 1) * 5);
        }
    }
}

STSYNC_TEST(windows_source_policy_directory_boolean_and_attribute_must_agree) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const bool directory_bit : {false, true}) {
            ScriptedBackend backend;
            auto& sample = backend.samples[round];
            set_attributes(sample, directory_bit ? attribute_directory : 0);
            sample.standard.directory = !directory_bit;
            check_failure(inspect(backend), Error::InconsistentMetadata);
        }
    }
}

STSYNC_TEST(windows_source_policy_reparse_bit_rejects_zero_known_and_unknown_tags) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const std::uint32_t tag : {0U, 0xa000000cU, 0xa0000003U, 0xffffffffU}) {
            ScriptedBackend backend;
            auto& sample = backend.samples[round];
            set_attributes(sample, sample.basic.attributes | attribute_reparse_point);
            sample.attribute_tag.reparse_tag = tag;
            check_failure(inspect(backend), Error::ReparsePoint);
        }
    }
}

STSYNC_TEST(windows_source_policy_undefined_tag_without_reparse_bit_is_normalized) {
    ScriptedBackend backend;
    backend.samples[0].attribute_tag.reparse_tag = 0xa000000c;
    backend.samples[1].attribute_tag.reparse_tag = 0xffffffff;
    const auto result = inspect(backend);
    STSYNC_CHECK_EQ(result.status.code, Error::None);
    STSYNC_CHECK(result.observation.has_value());
    if (!result.observation) return;
    STSYNC_CHECK_EQ(result.observation->first.attribute_tag.reparse_tag, std::uint32_t{0});
    STSYNC_CHECK_EQ(result.observation->second.attribute_tag.reparse_tag, std::uint32_t{0});
}

STSYNC_TEST(windows_source_policy_rejects_offline_recall_data_and_ambiguous_0x40000) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const std::uint32_t attribute : {attribute_offline, attribute_recall_on_data_access,
                                               unsupported_attribute_0x40000}) {
            ScriptedBackend backend;
            auto& sample = backend.samples[round];
            set_attributes(sample, sample.basic.attributes | attribute);
            const auto result = inspect(backend);
            check_failure(result, Error::UnsupportedAttribute);
            if (attribute == unsupported_attribute_0x40000) {
                STSYNC_CHECK_EQ(result.status.detail, std::string("unsupported_attribute_0x40000"));
            }
        }
    }
}

STSYNC_TEST(windows_source_policy_rejects_delete_pending_in_either_round) {
    for (std::size_t round = 0; round < 2; ++round) {
        ScriptedBackend backend;
        backend.samples[round].standard.delete_pending = true;
        check_failure(inspect(backend), Error::DeletePending);
    }
}

STSYNC_TEST(windows_source_policy_rejects_negative_eof_and_allocation) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const bool allocation : {false, true}) {
            ScriptedBackend backend;
            auto& standard = backend.samples[round].standard;
            (allocation ? standard.allocation_size : standard.end_of_file) = -1;
            check_failure(inspect(backend), Error::InvalidSize);
        }
    }
}

STSYNC_TEST(windows_source_policy_regular_file_requires_exactly_one_link) {
    for (std::size_t round = 0; round < 2; ++round) {
        for (const std::uint32_t links : {0U, 2U, 0xffffffffU}) {
            ScriptedBackend backend;
            backend.samples[round].standard.number_of_links = links;
            check_failure(inspect(backend), Error::HardLink);
        }
    }
}

STSYNC_TEST(windows_source_policy_directory_link_count_is_not_file_link_policy) {
    for (const std::uint32_t links : {0U, 1U, 2U, 0xffffffffU}) {
        ScriptedBackend backend;
        for (auto& sample : backend.samples) {
            set_attributes(sample, attribute_directory);
            sample.standard.directory = true;
            sample.standard.number_of_links = links;
        }
        const auto result = inspect(backend);
        STSYNC_CHECK_EQ(result.status.code, Error::None);
        STSYNC_CHECK(result.observation.has_value());
    }
}

STSYNC_TEST(windows_source_policy_expected_volume_compares_all_64_bits) {
    for (std::size_t round = 0; round < 2; ++round) {
        ScriptedBackend backend;
        backend.samples[round].id.volume_serial_number ^= std::uint64_t{1} << 48;
        check_failure(inspect(backend, fake_volume), Error::VolumeMismatch);
    }
}

STSYNC_TEST(windows_source_policy_zero_ids_and_volume_are_not_api_failure) {
    for (const bool expected : {false, true}) {
        ScriptedBackend backend;
        for (auto& sample : backend.samples) sample.id = {};
        const auto result = inspect(backend, expected ? std::optional<std::uint64_t>{0} : std::nullopt);
        STSYNC_CHECK_EQ(result.status.code, Error::None);
        STSYNC_CHECK(result.observation.has_value());
        if (!result.observation) continue;
        STSYNC_CHECK(result.observation->first.id == WindowsSourceFileIdInfo{});
        STSYNC_CHECK(result.observation->second.id == WindowsSourceFileIdInfo{});
    }
}

STSYNC_TEST(windows_source_policy_maximum_id_and_volume_bits_are_preserved) {
    ScriptedBackend backend;
    for (auto& sample : backend.samples) {
        sample.id.volume_serial_number = std::numeric_limits<std::uint64_t>::max();
        sample.id.file_id.fill(0xff);
    }
    const auto result = inspect(backend);
    STSYNC_CHECK_EQ(result.status.code, Error::None);
    STSYNC_CHECK(result.observation.has_value());
    if (!result.observation) return;
    STSYNC_CHECK(result.observation->second.id == backend.samples[0].id);
}

STSYNC_TEST(windows_source_policy_different_complete_metadata_samples_are_rejected) {
    const std::array<std::function<void(WindowsSourceMetadataSample&)>, 9> mutations{
        [](auto& s) { s.id.file_id[0] ^= 1; },
        [](auto& s) { s.id.file_id[15] ^= 1; },
        [](auto& s) { s.id.volume_serial_number ^= std::uint64_t{1} << 48; },
        [](auto& s) { ++s.basic.creation_time; },
        [](auto& s) { ++s.basic.last_write_time; },
        [](auto& s) { ++s.basic.change_time; },
        [](auto& s) { ++s.standard.end_of_file; },
        [](auto& s) { ++s.standard.allocation_size; },
        [](auto& s) { set_attributes(s, s.basic.attributes ^ 1U); }
    };
    for (const auto& mutate : mutations) {
        ScriptedBackend backend;
        mutate(backend.samples[1]);
        check_failure(inspect(backend), Error::Changed);
        STSYNC_CHECK_EQ(backend.calls.size(), std::size_t{10});
    }
}

STSYNC_TEST(windows_source_policy_kind_and_directory_link_changes_are_rejected) {
    ScriptedBackend kind_backend;
    auto& directory = kind_backend.samples[1];
    set_attributes(directory, directory.basic.attributes | attribute_directory);
    directory.standard.directory = true;
    check_failure(inspect(kind_backend), Error::Changed);

    ScriptedBackend link_backend;
    for (auto& sample : link_backend.samples) {
        set_attributes(sample, attribute_directory);
        sample.standard.directory = true;
    }
    link_backend.samples[1].standard.number_of_links = 2;
    check_failure(inspect(link_backend), Error::Changed);
}

STSYNC_TEST(windows_source_policy_last_access_time_does_not_reject_observation) {
    ScriptedBackend backend;
    backend.samples[1].basic.last_access_time = 999;
    const auto result = inspect(backend);
    STSYNC_CHECK_EQ(result.status.code, Error::None);
    STSYNC_CHECK(result.observation.has_value());
    if (!result.observation) return;
    STSYNC_CHECK_EQ(result.observation->first.basic.last_access_time, std::int64_t{200});
    STSYNC_CHECK_EQ(result.observation->second.basic.last_access_time, std::int64_t{999});
}

STSYNC_TEST(windows_source_policy_zero_and_sparse_sizes_do_not_imply_invalid_allocation) {
    for (const std::int64_t eof : {std::int64_t{0}, std::int64_t{4097}, std::numeric_limits<std::int64_t>::max()}) {
        ScriptedBackend backend;
        for (auto& sample : backend.samples) {
            sample.standard.allocation_size = 0;
            sample.standard.end_of_file = eof;
        }
        const auto result = inspect(backend);
        STSYNC_CHECK_EQ(result.status.code, Error::None);
        STSYNC_CHECK(result.observation.has_value());
    }
}

STSYNC_TEST(windows_source_policy_failure_result_replaces_previous_complete_observation) {
    ScriptedBackend good;
    auto result = inspect(good);
    STSYNC_CHECK(result.observation.has_value());
    ScriptedBackend bad;
    bad.fail_at = 9;
    result = inspect(bad);
    check_failure(result, Error::QueryFailed);
}

#if !defined(_WIN32)
STSYNC_TEST(windows_source_nonwindows_native_entry_is_unsupported_without_fallback) {
    std::atomic_bool cancelled{true};
    for (const auto handle : {std::uintptr_t{0}, fake_handle, std::numeric_limits<std::uintptr_t>::max()}) {
        check_failure(inspect_windows_source_handle(handle), Error::Unsupported);
        check_failure(inspect_windows_source_handle(handle, fake_volume, &cancelled), Error::Unsupported);
    }
}
#endif
} // namespace
