#include "runtime/helper_lifecycle_custody.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
namespace stsync::desktop {
HelperLifecycleCustody::~HelperLifecycleCustody() {
#ifdef _WIN32
    const auto h=process_.load();if(h)CloseHandle(h);
#endif
}
void HelperLifecycleCustody::observe_process(void* source) noexcept {
#ifdef _WIN32
    HANDLE observer{};
    // This handle observes the actual CreateProcess object; no PID lookup and
    // no access to mutation, termination, source files or the child handle table.
    if(!source||process_.load()||!DuplicateHandle(GetCurrentProcess(),source,GetCurrentProcess(),
        &observer,SYNCHRONIZE,FALSE,0)){unknown();return;}
    process_.store(observer);
#else
    (void)source;unknown();
#endif
}
bool HelperLifecycleCustody::process_ended() const noexcept {
    const auto p=phase();if(p==Phase::Exited||p==Phase::NoChild)return true;
#ifdef _WIN32
    const auto h=process_.load();
    if(h&&WaitForSingleObject(h,0)==WAIT_OBJECT_0){phase_.store(Phase::Exited);return true;}
#endif
    return false;
}
}
