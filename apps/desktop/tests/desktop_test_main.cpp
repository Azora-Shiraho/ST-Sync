// Test entry point for the desktop engine and runtime cases.
//
// The cases use the same self-contained harness as the core and protocol tests
// (tests/unit/test_support.hpp), so a desktop case reads exactly like a core
// case and the binary has no window and no Qt widgets.

#include <test_support.hpp>

#ifdef STSYNC_INSTALL_RECOVERY_TESTS
int run_install_crash_fixture(int argc, char** argv);
#endif

int main(int argc, char** argv) {
#ifdef STSYNC_INSTALL_RECOVERY_TESTS
    const int fixture = run_install_crash_fixture(argc, argv);
    if (fixture >= 0) return fixture;
#endif
    return stsync::test::run_all(argc, argv);
}
