// Test entry point for the desktop engine and runtime cases.
//
// The cases use the same self-contained harness as the core and protocol tests
// (tests/unit/test_support.hpp), so a desktop case reads exactly like a core
// case and the binary has no window and no Qt widgets.

#include <test_support.hpp>
#ifdef QT_CORE_LIB
#include <QCoreApplication>
#endif

#ifdef STSYNC_INSTALL_RECOVERY_TESTS
int run_install_crash_fixture(int argc, char** argv);
int run_release_state_fixture(int argc, char** argv);
#endif

#if defined(__APPLE__) && defined(STSYNC_MACOS_PROCESS_TESTS)
int run_macos_process_fixture(int argc, char** argv);
#endif

int main(int argc, char** argv) {
#if defined(__APPLE__) && defined(STSYNC_MACOS_PROCESS_TESTS)
    const int macos_fixture = run_macos_process_fixture(argc, argv);
    if (macos_fixture >= 0) return macos_fixture;
#endif
#ifdef STSYNC_INSTALL_RECOVERY_TESTS
    const int fixture = run_install_crash_fixture(argc, argv);
    if (fixture >= 0) return fixture;
    const int release_fixture = run_release_state_fixture(argc, argv);
    if (release_fixture >= 0) return release_fixture;
#endif
#ifdef QT_CORE_LIB
    // Destroy Qt before process-wide statics, not from a lazily registered
    // static unique_ptr whose destructor can run after Qt global teardown.
    QCoreApplication application(argc, argv);
#endif
    return stsync::test::run_all(argc, argv);
}
