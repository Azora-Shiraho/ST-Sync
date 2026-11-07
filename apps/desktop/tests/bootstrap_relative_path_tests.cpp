#include <test_support.hpp>

#include "runtime/bootstrap_relative_path.hpp"

namespace {
namespace fs = std::filesystem;
using stsync::desktop::detail::bootstrap_relative_path_utf8;
}

STSYNC_TEST(bootstrap_relative_paths_use_generic_separators_and_preserve_utf8) {
    auto root = fs::path(u8"fixture-root") / fs::path(u8"来源");
    auto path = root / "data" / fs::path(u8"角色") / fs::path(u8"中文 profile.json");
    root.make_preferred(); path.make_preferred();
    STSYNC_CHECK_EQ(bootstrap_relative_path_utf8(path, root),
                    std::string("data/角色/中文 profile.json"));
    STSYNC_CHECK_EQ(bootstrap_relative_path_utf8(root / "server.js", root),
                    std::string("server.js"));
}

STSYNC_TEST(bootstrap_relative_paths_preserve_platform_filename_semantics) {
#if defined(_WIN32)
    const fs::path root(LR"(C:\fixture\source)");
    const fs::path path(LR"(C:\fixture\source\data\profile.json)");
    STSYNC_CHECK_EQ(bootstrap_relative_path_utf8(path, root),
                    std::string("data/profile.json"));
#else
    const fs::path root("fixture-root/source");
    const auto path = root / fs::path("data\\profile.json");
    // The conversion must not turn a forbidden literal backslash into a
    // different, otherwise valid nested wire path.
    STSYNC_CHECK_EQ(bootstrap_relative_path_utf8(path, root),
                    std::string("data\\profile.json"));
#endif
}
