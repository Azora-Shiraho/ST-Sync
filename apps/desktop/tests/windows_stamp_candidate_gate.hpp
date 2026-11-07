#pragma once
#if !defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)
#error "Windows stamp candidate gate requires its explicit candidate definition."
#endif
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD) || defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD) || !defined(_WIN32)
#error "The Windows stamp copy candidate requires an isolated Windows fixture build."
#endif
