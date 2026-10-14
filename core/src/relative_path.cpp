#include "stsync/core/relative_path.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <utility>

#include "stsync/core/utf8.hpp"

namespace stsync::core {
namespace {

bool contains_character(const std::string& set, char value) {
    return set.find(value) != std::string::npos;
}

bool is_digit_character(char value) {
    return value >= '0' && value <= '9';
}

std::string ascii_lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        if (character >= 'A' && character <= 'Z') {
            result.push_back(static_cast<char>(character - 'A' + 'a'));
        } else {
            result.push_back(character);
        }
    }
    return result;
}

std::string base_name(std::string_view component) {
    const std::size_t dot = component.find('.');
    const std::string_view base = dot == std::string_view::npos ? component : component.substr(0, dot);
    return ascii_lower(base);
}

bool matches_reserved(const std::string& base, const PathRules& rules) {
    for (const std::string& entry : rules.reserved_names) {
        if (base == ascii_lower(entry)) {
            return true;
        }
    }
    for (const std::string& prefix : rules.reserved_prefixes) {
        const std::string lowered = ascii_lower(prefix);
        if (base.size() == lowered.size() + 1 && base.compare(0, lowered.size(), lowered) == 0 &&
            is_digit_character(base.back())) {
            return true;
        }
    }
    return false;
}

void add_blocking(PathValidation& result, PathIssue issue, std::string component, std::string detail) {
    result.blocking.push_back(PathIssueRecord{issue, std::move(component), std::move(detail)});
}

void add_advisory(PathValidation& result, PathIssue issue, std::string component, std::string detail) {
    result.advisories.push_back(PathIssueRecord{issue, std::move(component), std::move(detail)});
}

}  // namespace

PathRules PathRules::posix() {
    PathRules rules;
    rules.case_sensitive = true;
    rules.preserves_case = true;
    rules.backslash_is_separator = false;
    rules.forbids_trailing_space_or_dot = false;
    rules.forbids_reserved_names = false;
    rules.forbids_control_characters = true;
    rules.max_component_bytes = 255;
    rules.max_path_bytes = 4096;
    rules.invalid_characters.clear();
    return rules;
}

PathRules PathRules::windows() {
    PathRules rules;
    rules.case_sensitive = false;
    rules.preserves_case = true;
    rules.backslash_is_separator = true;
    rules.forbids_trailing_space_or_dot = true;
    rules.forbids_reserved_names = true;
    rules.forbids_control_characters = true;
    rules.max_component_bytes = 255;
    rules.max_path_bytes = 32767;
    rules.invalid_characters = "<>:\"|?*";
    rules.reserved_names = {"CON", "PRN", "AUX", "NUL"};
    rules.reserved_prefixes = {"COM", "LPT"};
    return rules;
}

std::string NormalizedPath::leaf() const {
    return components.empty() ? std::string{} : components.back();
}

std::string NormalizedPath::parent() const {
    if (components.size() <= 1) {
        return {};
    }
    std::string result;
    for (std::size_t index = 0; index + 1 < components.size(); ++index) {
        if (index != 0) {
            result.push_back('/');
        }
        result += components[index];
    }
    return result;
}

bool PathValidation::has_blocking(PathIssue issue) const {
    return std::any_of(blocking.begin(), blocking.end(),
                       [issue](const PathIssueRecord& record) { return record.issue == issue; });
}

bool PathValidation::has_advisory(PathIssue issue) const {
    return std::any_of(advisories.begin(), advisories.end(),
                       [issue](const PathIssueRecord& record) { return record.issue == issue; });
}

PathValidation normalize_relative_path(std::string_view raw, const PathRules& rules) {
    PathValidation result;

    if (raw.empty()) {
        add_blocking(result, PathIssue::kEmpty, {}, "path is empty");
        return result;
    }

    if (!utf8::is_well_formed(raw)) {
        add_blocking(result, PathIssue::kInvalidUtf8, {}, "path is not valid UTF-8");
        return result;
    }

    if (raw.front() == '/') {
        add_blocking(result, PathIssue::kAbsolute, {}, "path must be relative");
    }

    if (raw.size() >= 2 && utf8::is_ascii_letter(static_cast<unsigned char>(raw[0])) && raw[1] == ':') {
        add_blocking(result, PathIssue::kDriveLetter, {}, "drive-letter paths are device-local");
    }

    if (raw.size() >= 3 && raw[0] == '\\' &&
        (raw[1] == '\\' || raw[1] == '?' || raw[1] == '.')) {
        add_blocking(result, PathIssue::kDevicePathPrefix, {}, "device path prefixes are not transferable");
    }

    std::string working(raw);
    if (rules.backslash_is_separator) {
        std::replace(working.begin(), working.end(), '\\', '/');
    } else if (working.find('\\') != std::string::npos) {
        add_advisory(result, PathIssue::kBackslashLiteral, {},
                     "backslash is part of the file name on this target");
    }

    std::vector<std::string> components;
    std::size_t start = 0;
    while (start <= working.size()) {
        const std::size_t separator = working.find('/', start);
        const std::size_t end = separator == std::string::npos ? working.size() : separator;
        components.emplace_back(working.substr(start, end - start));
        if (separator == std::string::npos) {
            break;
        }
        start = separator + 1;
    }

    std::vector<std::string> accepted;
    accepted.reserve(components.size());

    for (std::string& component : components) {
        if (component.empty()) {
            add_blocking(result, PathIssue::kEmptyComponent, {}, "empty path component");
            continue;
        }
        if (component == ".") {
            add_blocking(result, PathIssue::kCurrentDirectory, component, "'.' has no place in a mapped path");
            continue;
        }
        if (component == "..") {
            add_blocking(result, PathIssue::kTraversal, component, "'..' would escape the mapping root");
            continue;
        }
        if (component.size() > rules.max_component_bytes) {
            add_blocking(result, PathIssue::kComponentTooLong, component,
                         "component exceeds " + std::to_string(rules.max_component_bytes) + " bytes");
            result.path.components = accepted;
            result.path.value.clear();
            return result;
        }

        bool saw_combining = false;
        std::size_t offset = 0;
        while (offset < component.size()) {
            const utf8::DecodeStep step = utf8::decode_one(component, offset);
            if (step.status != utf8::DecodeStatus::kOk) {
                break;
            }
            const char32_t point = step.point.value;
            if (rules.forbids_control_characters && utf8::is_control(point)) {
                add_blocking(result, PathIssue::kControlCharacter, component, "control character in name");
                break;
            }
            if (!rules.invalid_characters.empty() && point < 0x80 &&
                contains_character(rules.invalid_characters, static_cast<char>(point))) {
                add_blocking(result, PathIssue::kInvalidCharacter, component,
                             std::string("character '") + static_cast<char>(point) +
                                 "' is not valid on this target");
                break;
            }
            if (utf8::is_combining_mark(point)) {
                saw_combining = true;
            }
            offset += step.point.length;
        }

        if (rules.forbids_trailing_space_or_dot && !component.empty() &&
            (component.back() == ' ' || component.back() == '.')) {
            add_blocking(result, PathIssue::kTrailingSpaceOrDot, component,
                         "name ends with a space or dot");
        }

        if (rules.forbids_reserved_names && matches_reserved(base_name(component), rules)) {
            add_blocking(result, PathIssue::kReservedName, component, "reserved device name on this target");
        }

        if (saw_combining) {
            add_advisory(result, PathIssue::kCombiningSequence, component,
                         "combining marks are present; the peer may store a different normalization");
        }

        accepted.push_back(std::move(component));
    }

    result.path.components = accepted;
    for (std::size_t index = 0; index < accepted.size(); ++index) {
        if (index != 0) {
            result.path.value.push_back('/');
        }
        result.path.value += accepted[index];
    }

    if (result.path.value.size() > rules.max_path_bytes) {
        add_blocking(result, PathIssue::kPathTooLong, {},
                     "path exceeds " + std::to_string(rules.max_path_bytes) + " bytes");
    }

    if (!rules.case_sensitive && utf8::has_non_ascii(result.path.value)) {
        add_advisory(result, PathIssue::kNonAsciiCaseAmbiguity, {},
                     "case folding is compared as ASCII only for non-ASCII names");
    }

    return result;
}

std::string fold_for_comparison(std::string_view path, const PathRules& rules) {
    if (!rules.case_sensitive) {
        return ascii_lower(path);
    }
    return std::string(path);
}

std::vector<CaseCollision> detect_case_collisions(const std::vector<std::string>& paths,
                                                  const PathRules& rules) {
    std::map<std::string, std::string> seen;
    std::vector<CaseCollision> collisions;
    for (const std::string& path : paths) {
        const std::string key = fold_for_comparison(path, rules);
        const auto inserted = seen.emplace(key, path);
        if (!inserted.second && inserted.first->second != path) {
            collisions.push_back(CaseCollision{inserted.first->second, path, key});
        }
    }
    return collisions;
}

const char* to_string(PathIssue issue) {
    switch (issue) {
        case PathIssue::kEmpty:
            return "empty";
        case PathIssue::kAbsolute:
            return "absolute";
        case PathIssue::kDriveLetter:
            return "drive_letter";
        case PathIssue::kDevicePathPrefix:
            return "device_path_prefix";
        case PathIssue::kTraversal:
            return "traversal";
        case PathIssue::kCurrentDirectory:
            return "current_directory";
        case PathIssue::kEmptyComponent:
            return "empty_component";
        case PathIssue::kControlCharacter:
            return "control_character";
        case PathIssue::kInvalidCharacter:
            return "invalid_character";
        case PathIssue::kTrailingSpaceOrDot:
            return "trailing_space_or_dot";
        case PathIssue::kReservedName:
            return "reserved_name";
        case PathIssue::kComponentTooLong:
            return "component_too_long";
        case PathIssue::kPathTooLong:
            return "path_too_long";
        case PathIssue::kInvalidUtf8:
            return "invalid_utf8";
        case PathIssue::kBackslashLiteral:
            return "backslash_literal";
        case PathIssue::kCombiningSequence:
            return "combining_sequence";
        case PathIssue::kNonAsciiCaseAmbiguity:
            return "non_ascii_case_ambiguity";
        case PathIssue::kCaseCollision:
            return "case_collision";
    }
    return "unknown";
}

}  // namespace stsync::core