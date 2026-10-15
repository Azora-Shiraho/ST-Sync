// Test entry point for the desktop engine and runtime cases.
//
// The cases use the same self-contained harness as the core and protocol tests
// (tests/unit/test_support.hpp), so a desktop case reads exactly like a core
// case and the binary has no window and no Qt widgets.

#include <test_support.hpp>

int main(int argc, char** argv) { return stsync::test::run_all(argc, argv); }
