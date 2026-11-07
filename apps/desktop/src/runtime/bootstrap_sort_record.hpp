#pragma once

#include <functional>
#include <utility>

namespace stsync::desktop::detail {

// A record and its comparison key travel together. The key is computed once
// from the owned bytes and cannot outlive or be changed independently of them.
// Callers retain the existing run-size and input-record bounds. This cache does
// not validate a record or replace final index/conflict/digest verification.
template <typename Row, typename Key>
class BootstrapSortRecord {
public:
    template <typename KeyFor>
    BootstrapSortRecord(Row row, KeyFor&& key_for)
        : row_(std::move(row)),
          key_(std::invoke(std::forward<KeyFor>(key_for), std::as_const(row_))) {}

    const Row& row() const { return row_; }
    const Key& key() const { return key_; }

private:
    Row row_;
    Key key_;
};

template <typename Record>
bool bootstrap_sort_record_less(const Record& left, const Record& right) {
    return left.key() < right.key();
}

// Preserve the external merge's original right-first tie behavior. End-of-run
// is supplied separately, so even an empty comparison key remains ordinary data.
template <typename Record>
bool bootstrap_merge_take_left(bool have_left, const Record& left,
                               bool have_right, const Record& right) {
    return !have_right || (have_left && bootstrap_sort_record_less(left, right));
}

} // namespace stsync::desktop::detail
