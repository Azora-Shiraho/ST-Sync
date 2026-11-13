// Explicit fresh-temp diagnostic only. Never registered as an automatic test.
// No source directory, VSS, journal creation, transfer, or publication is run.
#include "runtime/owned_helper_process.hpp"
#include "engine/vss_intent_admission.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
int wmain(int argc,wchar_t** argv) {
    using namespace stsync::desktop;
    if(argc!=2||std::wstring(argv[1])!=L"--fresh-temp-custody")return 64;
    const auto root=std::filesystem::temp_directory_path()/(L"stsync-custody-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    if(!CreateDirectoryW(root.c_str(),nullptr))return 65; // Exclusive wrapper.
    const auto records=root/L"records";std::string error;
    auto guard=detail::VssIntentAdmission::acquire(records,error);
    if(!guard){std::cerr<<"guard admission failed\n";return 66;}
    std::array<wchar_t,32768> image{};const auto n=GetModuleFileNameW(nullptr,image.data(),static_cast<DWORD>(image.size()));
    if(!n||n>=image.size())return 67;
    OwnedHelperProcess::Options options;options.diagnostic_transport_enabled=true;options.diagnostic_recovery_enabled=true;
    options.executable=std::filesystem::path(std::wstring(image.data(),n)).parent_path()/L"stsync_owned_helper_diagnostic.exe";
    options.binding=std::string(64,'b');options.deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    auto child=OwnedHelperProcess::start_recovery_diagnostic(options,guard,[]{return true;},error);
    if(!child){std::cerr<<error<<'\n';return 68;}
    if(!child->serve_recovery_custody()||!child->serve_check()){std::cerr<<"custody handshake unverified\n";return 69;}
    // Drop the outer reference. The child owner must still retain the same lock.
    guard.reset();
    if(detail::VssIntentAdmission::acquire(records,error)){std::cerr<<"lock exclusion lost\n";return 70;}
    child->cancel();
    const auto stop=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(child->poll()!=OwnedHelperProcess::State::ExitedUnqualified&&std::chrono::steady_clock::now()<stop)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if(child->poll()!=OwnedHelperProcess::State::ExitedUnqualified){std::cerr<<"child exit unknown; custody retained\n";return 71;}
    child.reset();
    guard=detail::VssIntentAdmission::acquire(records,error);
    if(!guard){std::cerr<<"lock not available after verified child exit\n";return 72;}
    guard.reset();
    // Only exact files/directories created by this probe, never recursive delete.
    std::error_code ec;std::filesystem::remove(records/L".admission-lock",ec);
    if(ec)return 73;
    std::filesystem::remove(records,ec);if(ec)return 74;
    std::filesystem::remove(root,ec);if(ec)return 75;
    std::cout<<"actual custody transfer and held lock lifecycle passed; no VSS or source qualification\n";
    return 0;
}
#else
int main(){return 76;}
#endif
