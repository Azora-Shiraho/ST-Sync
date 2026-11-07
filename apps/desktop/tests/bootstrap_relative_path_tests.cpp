#include <test_support.hpp>

#include "runtime/bootstrap_relative_path.hpp"
#include "runtime/bootstrap_cleanup_path.hpp"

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

STSYNC_TEST(bootstrap_cleanup_windows_paths_extend_only_absolute_drive_and_unc_names) {
    using stsync::desktop::detail::bootstrap_windows_extended_path;
    for (const auto& path : {std::wstring(L"C:\\owned\\objects\\blob"), std::wstring(L"C:/owned/objects/blob")}) {
        const auto result = bootstrap_windows_extended_path(path);
        STSYNC_CHECK(result && *result == L"\\\\?\\C:\\owned\\objects\\blob");
    }
    const auto unc = bootstrap_windows_extended_path(L"\\\\server\\share\\owned\\blob");
    STSYNC_CHECK(unc && *unc == L"\\\\?\\UNC\\server\\share\\owned\\blob");
    for (const auto& path : {std::wstring(L"\\\\?\\C:\\owned\\blob"), std::wstring(L"\\\\?\\UNC\\server\\share\\blob")}) {
        const auto result = bootstrap_windows_extended_path(path);
        STSYNC_CHECK(result && *result == path);
    }
    const auto long_suffix = std::wstring(180, L'a') + L"\\" + std::wstring(100, L'b');
    for (const auto& prefix : {std::wstring(L"C:\\owned\\"), std::wstring(L"\\\\server\\share\\owned\\")}) {
        const auto path = prefix + long_suffix;
        const auto result = bootstrap_windows_extended_path(path);
        const auto expected = prefix.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + path.substr(2) : L"\\\\?\\" + path;
        STSYNC_CHECK(path.size() > 260 && result && *result == expected);
        STSYNC_CHECK(bootstrap_windows_extended_path(expected) == result);
    }
    for (const auto* path : {L"relative\\blob", L"C:relative\\blob", L"\\rooted\\blob", L"\\\\server", L"\\\\server\\",
            L"\\\\.\\C:\\blob", L"\\\\?\\GLOBALROOT\\Device\\blob", L"C:\\owned\\..\\blob", L"C:\\owned\\.\\blob",
            L"C:\\owned.\\blob", L"C:\\owned \\blob", L"C:\\owned\\\\blob", L"C:\\owned\\blob:stream"})
        STSYNC_CHECK(!bootstrap_windows_extended_path(path));
}

STSYNC_TEST(bootstrap_cleanup_permission_adapter_preserves_platform_path_semantics) {
    using stsync::desktop::detail::bootstrap_cleanup_permissions_path;
#if defined(_WIN32)
    const auto result = bootstrap_cleanup_permissions_path(fs::path(L"C:\\owned\\blob"));
    STSYNC_CHECK(result && result->native() == L"\\\\?\\C:\\owned\\blob");
    STSYNC_CHECK(!bootstrap_cleanup_permissions_path(fs::path(L"relative\\blob")));
#else
    const fs::path path("/owned/literal\\name");
    const auto result = bootstrap_cleanup_permissions_path(path);
    STSYNC_CHECK(result && *result == path);
#endif
}
