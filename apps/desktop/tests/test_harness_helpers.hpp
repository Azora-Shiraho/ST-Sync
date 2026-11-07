#pragma once

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace stsync::desktop::test_harness {

// Stop before fixture creation if stale contents could not be removed. Keeping
// the original error and path prevents later failures from blaming test data.
template <typename RemoveAll, typename CreateDirectories>
std::filesystem::path reset_fixture_directory(const std::filesystem::path& directory,
    RemoveAll remove_all, CreateDirectories create_directories) {
    std::error_code code;
    remove_all(directory, code);
    if (code) throw std::filesystem::filesystem_error(
        "cannot reset test fixture directory", directory, code);
    create_directories(directory, code);
    if (code) throw std::filesystem::filesystem_error(
        "cannot create test fixture directory", directory, code);
    return directory;
}

inline std::filesystem::path reset_fixture_directory(const std::filesystem::path& directory) {
    return reset_fixture_directory(directory,
        [](const auto& path, auto& code) { std::filesystem::remove_all(path, code); },
        [](const auto& path, auto& code) { std::filesystem::create_directories(path, code); });
}

// Match the resolved invocation prefix and the entire dependency operation.
// Do not search for a command token inside a CLI path or accept extra arguments.
inline std::string_view npm_dependency_operation(
    const std::vector<std::string>& arguments,
    const std::vector<std::string>& expected_prefix) {
    if (arguments.size() <= expected_prefix.size() ||
        !std::equal(expected_prefix.begin(), expected_prefix.end(), arguments.begin())) return {};
    const auto matches = [&](std::initializer_list<std::string_view> operation) {
        return arguments.size() == expected_prefix.size() + operation.size() &&
            std::equal(operation.begin(), operation.end(), arguments.begin() +
                static_cast<std::vector<std::string>::difference_type>(expected_prefix.size()));
    };
    if (matches({"ci", "--no-audit", "--no-fund"})) return "ci";
    if (matches({"install", "--no-audit", "--no-fund"})) return "install";
    if (matches({"ls", "--depth=0"})) return "ls";
    return {};
}

// QProcess preserves stdout bytes. A Windows text stream may emit CRLF;
// accept either line ending, but only after receiving the complete exact line.
inline bool contains_complete_line(std::string_view bytes, std::string_view expected) {
    std::size_t start = 0;
    while (start < bytes.size()) {
        const auto end = bytes.find('\n', start);
        if (end == std::string_view::npos) return false;
        auto line = bytes.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line == expected) return true;
        start = end + 1;
    }
    return false;
}

}  // namespace stsync::desktop::test_harness
