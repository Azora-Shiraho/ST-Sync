#include "runtime/live_source_directory.hpp"
#include "runtime/pinned_source_origin.hpp"
#include <iostream>
#include "runtime/owned_selected_capture.hpp"
namespace { auto* volatile compiled_capture = &stsync::desktop::snapshot::capture_owned_selected_files; }
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
int wmain(int argc, wchar_t** argv) {
    (void)compiled_capture;
    if (argc != 2) return 2;
    const std::wstring mode(argv[1]);
    if (mode != L"--temp-only-bound" && mode != L"--temp-only-mismatch") return 2;
    GUID guid{}; wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, name, 40)) return 3;
    std::error_code error;
    const auto temp = std::filesystem::temp_directory_path(error);
    if (error) return 4;
    const auto root = temp / (std::wstring(L"stsync-source-id-") + name);
    if (!std::filesystem::create_directory(root, error) || error) return 5;
    using namespace stsync::desktop;
    auto anchor = LiveSourceDirectory::capture(root);
    const auto actual = anchor ? anchor->native_identity() : std::nullopt;
    if (!actual) return 6; // Keep the fresh fixture on any unknown result.
    auto expected = *actual;
    if (mode == L"--temp-only-mismatch") expected.volume_serial = expected.volume_serial == 1 ? 2 : 1;
    auto cancelled = std::make_shared<const std::atomic_bool>(false);
    snapshot::SnapshotFileStatus status;
    auto origin = snapshot::PinnedSourceOrigin::open_bound(root, expected, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(10),
        [&] { return anchor && anchor->matches(root); }, status);
    if (mode == L"--temp-only-bound") {
        if (!origin || !snapshot::same_source_directory_identity(origin->identity(), *actual) ||
            !origin->current(status) || !origin->close(status)) return 7;
    } else if (origin || status.error != snapshot::SnapshotFileError::Changed) return 8;
    origin.reset(); anchor.reset();
    if (!std::filesystem::remove(root, error) || error) return 9;
    std::cout << "native retained source identity check passed; no VSS or user source accessed\n";
    return 0;
}
#else
int main() { (void)compiled_capture; return 77; }
#endif
