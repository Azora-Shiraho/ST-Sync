#include "stsync/core/utf8.hpp"

namespace stsync::core::utf8 {
namespace {

constexpr char32_t kReplacement = 0xFFFD;

bool is_continuation(unsigned char byte) {
    return (byte & 0xC0u) == 0x80u;
}

}  // namespace

DecodeStep decode_one(std::string_view input, std::size_t offset) {
    DecodeStep step{};
    step.point.offset = offset;
    if (offset >= input.size()) {
        step.status = DecodeStatus::kTruncated;
        return step;
    }

    const auto byte = static_cast<unsigned char>(input[offset]);

    if (byte < 0x80u) {
        step.point.value = byte;
        step.point.length = 1;
        return step;
    }

    std::size_t extra = 0;
    char32_t value = 0;
    if ((byte & 0xE0u) == 0xC0u) {
        extra = 1;
        value = byte & 0x1Fu;
    } else if ((byte & 0xF0u) == 0xE0u) {
        extra = 2;
        value = byte & 0x0Fu;
    } else if ((byte & 0xF8u) == 0xF0u) {
        extra = 3;
        value = byte & 0x07u;
    } else {
        step.status = DecodeStatus::kOutOfRange;
        step.point.length = 1;
        return step;
    }

    if (offset + extra >= input.size()) {
        step.status = DecodeStatus::kTruncated;
        step.point.length = input.size() - offset;
        return step;
    }

    for (std::size_t index = 1; index <= extra; ++index) {
        const auto next = static_cast<unsigned char>(input[offset + index]);
        if (!is_continuation(next)) {
            step.status = DecodeStatus::kOutOfRange;
            step.point.length = index;
            return step;
        }
        value = (value << 6) | (next & 0x3Fu);
    }

    const char32_t lower_bound = extra == 1 ? 0x80 : (extra == 2 ? 0x800 : 0x10000);
    if (value < lower_bound) {
        step.status = DecodeStatus::kOverlong;
        step.point.length = extra + 1;
        return step;
    }
    if (value >= 0xD800 && value <= 0xDFFF) {
        step.status = DecodeStatus::kSurrogate;
        step.point.length = extra + 1;
        return step;
    }
    if (value > 0x10FFFF) {
        step.status = DecodeStatus::kOutOfRange;
        step.point.length = extra + 1;
        return step;
    }

    step.point.value = value;
    step.point.length = extra + 1;
    return step;
}

bool is_well_formed(std::string_view input) {
    std::size_t offset = 0;
    while (offset < input.size()) {
        const DecodeStep step = decode_one(input, offset);
        if (step.status != DecodeStatus::kOk || step.point.length == 0) {
            return false;
        }
        offset += step.point.length;
    }
    return true;
}

std::vector<char32_t> to_code_points(std::string_view input) {
    std::vector<char32_t> points;
    points.reserve(input.size());
    std::size_t offset = 0;
    while (offset < input.size()) {
        const DecodeStep step = decode_one(input, offset);
        if (step.status != DecodeStatus::kOk || step.point.length == 0) {
            points.push_back(kReplacement);
            ++offset;
            continue;
        }
        points.push_back(step.point.value);
        offset += step.point.length;
    }
    return points;
}

std::size_t count_code_points(std::string_view input) {
    std::size_t count = 0;
    std::size_t offset = 0;
    while (offset < input.size()) {
        const DecodeStep step = decode_one(input, offset);
        ++count;
        offset += (step.status == DecodeStatus::kOk && step.point.length > 0) ? step.point.length : 1;
    }
    return count;
}

bool is_control(char32_t value) {
    return value < 0x20 || value == 0x7F;
}

bool is_ascii(char32_t value) {
    return value < 0x80;
}

bool is_ascii_digit(char32_t value) {
    return value >= U'0' && value <= U'9';
}

bool is_ascii_upper(char32_t value) {
    return value >= U'A' && value <= U'Z';
}

bool is_ascii_lower(char32_t value) {
    return value >= U'a' && value <= U'z';
}

bool is_ascii_letter(char32_t value) {
    return is_ascii_upper(value) || is_ascii_lower(value);
}

bool is_combining_mark(char32_t value) {
    return (value >= 0x0300 && value <= 0x036F) ||   // combining diacritics
           (value >= 0x1AB0 && value <= 0x1AFF) ||   // extended
           (value >= 0x1DC0 && value <= 0x1DFF) ||   // supplement
           (value >= 0x20D0 && value <= 0x20FF) ||   // symbols for symbols
           (value >= 0xFE20 && value <= 0xFE2F);     // half marks
}

bool has_non_ascii(std::string_view input) {
    for (const unsigned char byte : input) {
        if (byte >= 0x80u) {
            return true;
        }
    }
    return false;
}

}  // namespace stsync::core::utf8