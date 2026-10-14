#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stsync::core::utf8 {

enum class DecodeStatus : std::uint8_t {
    kOk = 0,
    kTruncated,
    kOverlong,
    kSurrogate,
    kOutOfRange,
};

struct CodePoint {
    char32_t value{0};
    std::size_t offset{0};
    std::size_t length{0};
};

struct DecodeStep {
    DecodeStatus status{DecodeStatus::kOk};
    CodePoint point{};
};

// Decodes one code point starting at `offset`. Invalid input is reported
// instead of being replaced, so callers can decide whether it is blocking.
DecodeStep decode_one(std::string_view input, std::size_t offset);

bool is_well_formed(std::string_view input);
std::vector<char32_t> to_code_points(std::string_view input);

// Invalid bytes count as one position each, which keeps offset math stable.
std::size_t count_code_points(std::string_view input);

bool is_control(char32_t value);
bool is_ascii(char32_t value);
bool is_ascii_digit(char32_t value);
bool is_ascii_upper(char32_t value);
bool is_ascii_lower(char32_t value);
bool is_ascii_letter(char32_t value);

// Bounded combining-mark check. The range list covers the blocks that appear
// in practice for file names; it is deliberately not a full Unicode table and
// the caller reports the result as an advisory, never as a blocking issue.
bool is_combining_mark(char32_t value);

// True when every non-ASCII byte is outside the ASCII case-folding range,
// used to flag names whose case behaviour cannot be compared by byte folding.
bool has_non_ascii(std::string_view input);

}  // namespace stsync::core::utf8