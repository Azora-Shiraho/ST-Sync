#include "runtime/bootstrap_sort_record.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/protocol/json.hpp"
#include <test_support.hpp>

#include <algorithm>
#include <chrono>
#include <random>
#include <stdexcept>
#include <type_traits>

namespace {
using Record = stsync::desktop::detail::BootstrapSortRecord<std::string, std::string>;
using stsync::desktop::detail::bootstrap_merge_take_left;
using stsync::desktop::detail::bootstrap_sort_record_less;

std::string row_key(const std::string& row) {
    const auto parsed = stsync::protocol::parse_json(row);
    const auto* path = parsed ? parsed->find("path") : nullptr;
    return stsync::core::fold_for_comparison(path ? path->as_string() : "",
                                           stsync::core::PathRules::windows());
}

std::string row_for(const std::string& path, std::size_t number) {
    using stsync::protocol::JsonValue;
    return stsync::protocol::write_canonical(JsonValue::object({
        {"path", JsonValue::string(path)},
        {"size_bytes", JsonValue::string(std::to_string(number))},
        {"digest", JsonValue::string("sha256:" + stsync::core::sha256_hex(path))}})) + '\n';
}

std::vector<std::string> rows_for(std::size_t count) {
    std::vector<std::string> rows;
    for (std::size_t i = 0; i < count; ++i)
        rows.push_back(row_for("data/角色/Folder" + std::to_string(i % 37) + "/card-" +
                               std::to_string(i) + "-😀.json", i));
    std::mt19937 generator(0x5A17);
    std::shuffle(rows.begin(), rows.end(), generator);
    return rows;
}

std::vector<std::string> sort_run(const std::vector<std::string>& input, bool cached,
                                 std::size_t& key_calls, std::size_t& peak_records) {
    const auto key = [&](const std::string& row) { ++key_calls; return row_key(row); };
    if (!cached) {
        auto result = input;
        std::sort(result.begin(), result.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
        return result;
    }
    std::vector<Record> records;
    for (const auto& row : input) records.emplace_back(row, key);
    peak_records = std::max(peak_records, records.size());
    std::sort(records.begin(), records.end(), bootstrap_sort_record_less<Record>);
    std::vector<std::string> result;
    for (const auto& record : records) result.push_back(record.row());
    return result;
}

std::vector<std::string> merge_runs(const std::vector<std::string>& left,
                                   const std::vector<std::string>& right,
                                   bool cached, std::size_t& key_calls) {
    const auto key = [&](const std::string& row) { ++key_calls; return row_key(row); };
    std::size_t i = 0, j = 0;
    const auto next = [](const auto& rows, std::size_t n) { return n < rows.size() ? rows[n] : std::string{}; };
    std::vector<std::string> result;
    if (cached) {
        Record a(next(left, i), key), b(next(right, j), key);
        while (i < left.size() || j < right.size()) {
            const bool take_left = bootstrap_merge_take_left(i < left.size(), a, j < right.size(), b);
            result.push_back((take_left ? a : b).row());
            if (take_left) a = Record(next(left, ++i), key);
            else b = Record(next(right, ++j), key);
        }
    } else {
        while (i < left.size() || j < right.size()) {
            const bool take_left = j == right.size() ||
                                  (i < left.size() && key(left[i]) < key(right[j]));
            result.push_back(take_left ? left[i++] : right[j++]);
        }
    }
    return result;
}

std::vector<std::string> external_sort(const std::vector<std::string>& rows, bool cached,
                                      std::size_t& key_calls, std::size_t& peak_records) {
    std::vector<std::vector<std::string>> runs;
    constexpr std::size_t run_size = 1024;
    for (std::size_t i = 0; i < rows.size(); i += run_size) {
        const auto count = std::min(run_size, rows.size() - i);
        runs.push_back(sort_run({rows.begin() + static_cast<std::ptrdiff_t>(i),
                                 rows.begin() + static_cast<std::ptrdiff_t>(i + count)},
                                cached, key_calls, peak_records));
    }
    while (runs.size() > 1) {
        std::vector<std::vector<std::string>> next;
        for (std::size_t i = 0; i < runs.size(); i += 2)
            next.push_back(merge_runs(runs[i], i + 1 < runs.size() ? runs[i + 1] : std::vector<std::string>{},
                                      cached, key_calls));
        runs = std::move(next);
    }
    return runs.empty() ? std::vector<std::string>{} : std::move(runs.front());
}

std::string canonical_index_digest(const std::vector<std::string>& rows) {
    stsync::core::Sha256 digest;
    std::size_t index = 0;
    for (const auto& row : rows) {
        auto object = stsync::protocol::parse_json(row)->as_object();
        object.emplace_back("entry_id", stsync::protocol::JsonValue::string(std::to_string(index++)));
        const auto line = stsync::protocol::write_canonical(stsync::protocol::JsonValue::object(std::move(object))) + '\n';
        digest.update(line.data(), line.size());
    }
    return stsync::core::to_lower_hex(digest.finish());
}
}

STSYNC_TEST(bootstrap_sort_record_owns_bytes_and_key_through_moves) {
    std::string input = row_for("DATA/角色/A.json", 1);
    const auto original = input;
    std::size_t calls = 0;
    auto key = [&](const std::string& row) { ++calls; return row_key(row); };
    Record a(input, key);
    input.assign("changed caller buffer");
    Record b(std::move(a));
    Record c("{}\n", key);
    c = std::move(b);
    STSYNC_CHECK_EQ(c.row(), original);
    STSYNC_CHECK_EQ(c.key(), row_key(original));
    STSYNC_CHECK_EQ(calls, std::size_t{2});
    static_assert(std::is_same_v<decltype(c.row()), const std::string&>);
    static_assert(std::is_same_v<decltype(c.key()), const std::string&>);
}

STSYNC_TEST(bootstrap_sort_record_computes_one_key_per_run_row) {
    const auto rows = rows_for(1024);
    std::size_t old_calls = 0, new_calls = 0, peak = 0;
    const auto before = sort_run(rows, false, old_calls, peak);
    const auto after = sort_run(rows, true, new_calls, peak);
    STSYNC_CHECK(before == after);
    STSYNC_CHECK_EQ(new_calls, rows.size());
    STSYNC_CHECK(old_calls > new_calls * 10);
    STSYNC_CHECK_EQ(peak, std::size_t{1024});
}

STSYNC_TEST(bootstrap_sort_record_merge_keeps_right_first_ties_and_eof) {
    const auto left_row = row_for("Data/SAME.json", 1);
    const auto right_row = row_for("data/same.json", 2);
    Record left(left_row, row_key), right(right_row, row_key), empty("", row_key);
    STSYNC_CHECK_EQ(left.key(), right.key());
    STSYNC_CHECK(!bootstrap_merge_take_left(true, left, true, right));
    STSYNC_CHECK(bootstrap_merge_take_left(true, left, false, empty));
    STSYNC_CHECK(!bootstrap_merge_take_left(false, empty, true, right));
    std::size_t old_calls = 0, new_calls = 0;
    const auto before = merge_runs({left_row}, {right_row}, false, old_calls);
    const auto after = merge_runs({left_row}, {right_row}, true, new_calls);
    STSYNC_CHECK(before == after);
    STSYNC_CHECK_EQ(after.front(), right_row);
    STSYNC_CHECK_EQ(new_calls, std::size_t{4});
}

STSYNC_TEST(bootstrap_sort_record_preserves_unicode_and_empty_key_comparisons) {
    const std::vector<std::string> rows = {"{}\n", "invalid\n", "{\"path\":3}\n", row_for("", 0), row_for("data/é.json", 1),
        row_for("Data/é.json", 2), row_for("data/Ａ.json", 3), row_for("data/a.json", 4),
        row_for("data/😀.json", 5), row_for("data/中文.json", 6), row_for("data/a-/b", 7)};
    std::size_t old_calls = 0, new_calls = 0, peak = 0;
    STSYNC_CHECK(sort_run(rows, false, old_calls, peak) == sort_run(rows, true, new_calls, peak));
    // The cache never turns malformed or colliding records into valid entries.
    // Existing final index validation remains responsible for refusing them.
    Record malformed("invalid\n", row_key), missing("{}\n", row_key);
    STSYNC_CHECK(malformed.key().empty() && missing.key().empty());
    STSYNC_CHECK(!bootstrap_merge_take_left(true, malformed, true, missing));
}

STSYNC_TEST(bootstrap_sort_record_does_not_suppress_key_failure) {
    bool threw = false;
    try {
        Record record("bytes", [](const std::string&) -> std::string { throw std::runtime_error("key failed"); });
    } catch (const std::runtime_error&) { threw = true; }
    STSYNC_CHECK(threw);
}

STSYNC_TEST(bootstrap_sort_record_external_run_boundaries_match_original) {
    for (const auto size : {0U, 1U, 1023U, 1024U, 1025U, 2048U, 2049U, 5002U}) {
        const auto rows = rows_for(size);
        std::size_t old_calls = 0, new_calls = 0, peak = 0;
        const auto before = external_sort(rows, false, old_calls, peak);
        const auto after = external_sort(rows, true, new_calls, peak);
        STSYNC_CHECK(before == after);
        STSYNC_CHECK_EQ(canonical_index_digest(before), canonical_index_digest(after));
        STSYNC_CHECK(peak <= 1024);
    }
}

STSYNC_TEST(bootstrap_sort_record_cross_run_conflicts_remain_visible_to_final_validation) {
    // This models the unchanged final key predicate, not Qt file I/O. The
    // comparison inputs and full merged row bytes must remain identical.
    const auto accepted_by_key_model = [](const std::vector<std::string>& rows) {
        std::string previous;
        for (const auto& row : rows) {
            const auto key = row_key(row);
            if (key.empty() || (!previous.empty() && (key <= previous || key.starts_with(previous + '/'))))
                return false;
            previous = key;
        }
        return true;
    };
    for (const auto& conflict : std::vector<std::pair<std::string, std::string>>{
            {row_for("Data/SAME", 1), row_for("data/same", 2)},
            {row_for("data/PARENT", 1), row_for("data/parent/child", 2)},
            {row_for("Data/角色/😀.json", 1), row_for("data/角色/😀.json", 2)},
            {row_for("data/valid", 1), "{\"path\":false}\n"}}) {
        auto rows = rows_for(2049);
        rows.front() = conflict.first;
        rows.back() = conflict.second;
        std::size_t old_calls = 0, new_calls = 0, peak = 0;
        const auto before = external_sort(rows, false, old_calls, peak);
        const auto after = external_sort(rows, true, new_calls, peak);
        STSYNC_CHECK(before == after);
        STSYNC_CHECK(!accepted_by_key_model(before));
        STSYNC_CHECK(!accepted_by_key_model(after));
    }
}

STSYNC_TEST(bootstrap_sort_record_large_index_preserves_bytes_and_digest) {
    const auto rows = rows_for(100000);
    std::size_t old_calls = 0, new_calls = 0, peak = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto before = external_sort(rows, false, old_calls, peak);
    const auto middle = std::chrono::steady_clock::now();
    const auto after = external_sort(rows, true, new_calls, peak);
    const auto end = std::chrono::steady_clock::now();
    STSYNC_CHECK(before == after);
    STSYNC_CHECK_EQ(canonical_index_digest(before), canonical_index_digest(after));
    STSYNC_CHECK_EQ(peak, std::size_t{1024});
    STSYNC_CHECK(new_calls < old_calls / 3);
    std::cout << "synthetic_sort rows=" << rows.size() << " old_key_calls=" << old_calls
              << " cached_key_calls=" << new_calls
              << " old_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(middle - start).count()
              << " cached_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(end - middle).count() << '\n';
}
