#include "test_harness_helpers.hpp"
#include <test_support.hpp>

using namespace stsync::desktop::test_harness;

STSYNC_TEST(harness_npm_dependency_operations_require_exact_native_arguments) {
    STSYNC_CHECK(npm_dependency_operation({"ci", "--no-audit", "--no-fund"}, {}) == "ci");
    STSYNC_CHECK(npm_dependency_operation({"install", "--no-audit", "--no-fund"}, {}) == "install");
    STSYNC_CHECK(npm_dependency_operation({"ls", "--depth=0"}, {}) == "ls");
    for (const std::vector<std::string>& arguments : {
            std::vector<std::string>{}, {"ci"}, {"ls"}, {"ls", "--depth=1"},
            {"ci", "--no-fund", "--no-audit"}, {"ci", "--no-audit", "--no-fund", "extra"},
            {"prefix", "ls", "--depth=0"}, {"ci --no-audit --no-fund"}}) {
        STSYNC_CHECK(npm_dependency_operation(arguments, {}).empty());
    }
}

STSYNC_TEST(harness_npm_dependency_operations_match_exact_windows_cli_prefix) {
    const std::string cli = "C:\\Program Files\\nodejs\\node_modules/npm/bin/npm-cli.js";
    STSYNC_CHECK(npm_dependency_operation({cli, "ci", "--no-audit", "--no-fund"}, {cli}) == "ci");
    STSYNC_CHECK(npm_dependency_operation({cli, "install", "--no-audit", "--no-fund"}, {cli}) == "install");
    STSYNC_CHECK(npm_dependency_operation({cli, "ls", "--depth=0"}, {cli}) == "ls");
    STSYNC_CHECK(npm_dependency_operation({cli, "ls", "--depth=0"}, {}).empty());
    STSYNC_CHECK(npm_dependency_operation({"ls", "--depth=0"}, {cli}).empty());
    STSYNC_CHECK(npm_dependency_operation({"C:/other/npm-cli.js", "ls", "--depth=0"}, {cli}).empty());
    STSYNC_CHECK(npm_dependency_operation({cli, cli, "ls", "--depth=0"}, {cli}).empty());
    STSYNC_CHECK(npm_dependency_operation({cli, "ls", "--depth=0", "ci"}, {cli}).empty());
}

STSYNC_TEST(harness_npm_cli_paths_are_not_command_tokens) {
    for (const std::string& cli : {std::string("C:/ci/ls/install/npm-cli.js"),
             std::string("C:/tools & fixtures/npm-cli.js")}) {
        STSYNC_CHECK(npm_dependency_operation({cli}, {cli}).empty());
        STSYNC_CHECK(npm_dependency_operation({cli, "wrong", "ci", "--no-audit", "--no-fund"}, {cli}).empty());
        STSYNC_CHECK(npm_dependency_operation({cli, "ls", "--depth=0"}, {cli}) == "ls");
    }
}

STSYNC_TEST(harness_primary_ready_accepts_complete_lf_or_crlf_lines) {
    STSYNC_CHECK(contains_complete_line("primary\n", "primary"));
    STSYNC_CHECK(contains_complete_line("primary\r\n", "primary"));
    STSYNC_CHECK(contains_complete_line("diagnostic\r\nprimary\r\ntrailing", "primary"));
    STSYNC_CHECK(contains_complete_line("\nprimary\n", "primary"));
}

STSYNC_TEST(harness_primary_ready_rejects_partial_or_substring_lines) {
    for (const std::string_view bytes : {"", "primary", "primary\r", "not-primary\n",
            "primary-extra\n", " primary\n", "primary \n", "primary\r\r\n",
            "other\nprimary", "primary\rother\n"}) {
        STSYNC_CHECK(!contains_complete_line(bytes, "primary"));
    }
    STSYNC_CHECK(!contains_complete_line(std::string_view("primary\0\n", 9), "primary"));
    std::string accumulated = "pri";
    STSYNC_CHECK(!contains_complete_line(accumulated, "primary"));
    accumulated += "mary\r";
    STSYNC_CHECK(!contains_complete_line(accumulated, "primary"));
    accumulated += '\n';
    STSYNC_CHECK(contains_complete_line(accumulated, "primary"));
}
