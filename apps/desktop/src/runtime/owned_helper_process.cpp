#include "runtime/owned_helper_process.hpp"
#include "runtime/helper_capture_channel.hpp"
#include "runtime/helper_lifecycle_custody.hpp"
#include "engine/vss_intent_admission.hpp"
#include <atomic>
#include "runtime/copy_detail/recovery_transfer_state.hpp"
#include <array>
#include <algorithm>
#include <limits>
#include <thread>
#include <utility>
#include <cstdio>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#endif
namespace stsync::desktop {
struct PreparedOwnedHelper::Impl {
    std::atomic_bool claimed{false};
    std::unique_ptr<WindowsPrivatePipe> pipe;
    std::filesystem::path executable;
    std::string nonce;
#ifdef _WIN32
    HANDLE process = nullptr;
    ~Impl() { if (pipe) pipe->close(); if (process) CloseHandle(process); }
#endif
};
PreparedOwnedHelper::PreparedOwnedHelper(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
PreparedOwnedHelper::~PreparedOwnedHelper() = default;
bool OwnedHelperProcess::capture_permissions_available(std::string& error) {
    error.clear();
#ifdef _WIN32
    HANDLE processToken{},token{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&processToken)){
        error="snapshot-token-query-failed";return false;
    }
    const bool duplicated=DuplicateToken(processToken,SecurityIdentification,&token)!=FALSE;
    CloseHandle(processToken);
    if(!duplicated){error="snapshot-token-query-failed";return false;}
    bool permitted=false,checked=true;
    for(const auto group:{WinBuiltinAdministratorsSid,WinBuiltinBackupOperatorsSid}){
        alignas(DWORD) unsigned char sid[SECURITY_MAX_SID_SIZE]{};DWORD size=sizeof(sid);BOOL member=FALSE;
        if(!CreateWellKnownSid(group,nullptr,sid,&size)||!CheckTokenMembership(token,sid,&member)){
            checked=false;break;
        }
        permitted=permitted||member;
    }
    CloseHandle(token);
    if(!checked){error="snapshot-token-query-failed";return false;}
    if(!permitted){error="snapshot-permission-required";return false;}
    return true;
#else
    error="snapshot-windows-required";return false;
#endif
}
bool helper_valid_binding(const std::string& value) noexcept {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool helper_parse_unsigned(const std::wstring& value, unsigned long long& result) noexcept {
    result = 0;
    if (value.empty() || value.size() > 20 || (value.size() > 1 && value.front() == L'0')) return false;
    for (auto c : value) {
        if (c < L'0' || c > L'9') return false;
        const auto digit = static_cast<unsigned>(c - L'0');
        if (result > (std::numeric_limits<unsigned long long>::max() - digit) / 10) return false;
        result = result * 10 + digit;
    }
    return true;
}
struct OwnedHelperProcess::Impl {
    State state = State::NotStarted;
    bool child_started=false;
    bool capture_mode=false, capture_started=false;
    bool pull_recovery_handles=false;
    std::string startup_error;
    CaptureJob capture_job;
    snapshot::SourceDirectoryIdentity source_identity;
    std::shared_ptr<HelperLifecycleCustody> lifecycle;
    std::unique_ptr<HelperCaptureChannel> channel;
    std::function<bool()> current;
    std::shared_ptr<detail::VssIntentAdmission> recovery;
    snapshot::copy_detail::RecoveryTransferState transfer;
    std::chrono::steady_clock::time_point deadline;
    const std::thread::id owner = std::this_thread::get_id();
#ifdef _WIN32
    HANDLE process = nullptr;
    ~Impl() { if (process) CloseHandle(process); }
#endif
    bool live_policy() noexcept {
        if ((lifecycle&&lifecycle->cancelled()) || std::this_thread::get_id() != owner || state != State::Running ||
            std::chrono::steady_clock::now() >= deadline) return false;
        try { return current && current(); } catch (...) { return false; }
    }
};
OwnedHelperProcess::OwnedHelperProcess(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
OwnedHelperProcess::~OwnedHelperProcess() {
    cancel();
    if(impl_&&impl_->recovery&&impl_->child_started&&poll()!=State::ExitedUnqualified){
        // Preserve the one held job's resource custody, including the
        // original lock and real process handle if exit cannot be confirmed.
        // No force-kill, PID reopen, remote-handle close, or false drain receipt.
        if(impl_->lifecycle&&!impl_->lifecycle->process_ended())impl_->lifecycle->unknown();
        (void)impl_.release();
        return;
    }
    // Do not kill an unknown worker. This diagnostic never owns VSS/resources.
    // A future resource mode must retain the actual held-job custodian as well;
    // it cannot reuse this diagnostic destructor as drain evidence.
}
#ifdef _WIN32
namespace {
std::uint64_t born(HANDLE h) {
    FILETIME c{}, e{}, k{}, u{};
    return GetProcessTimes(h, &c, &e, &k, &u) ?
        (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime : 0;
}
}
#endif
std::shared_ptr<PreparedOwnedHelper> OwnedHelperProcess::prepare_elevated_capture(std::string& error) {
    error.clear();
#ifndef _WIN32
    error="snapshot-windows-required";return {};
#else
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(com)){error="snapshot-elevation-com-unavailable";return {};}
    struct ComScope { ~ComScope(){CoUninitialize();} } com_scope;
    std::array<wchar_t,32768> image{};
    const auto length=GetModuleFileNameW(nullptr,image.data(),static_cast<DWORD>(image.size()));
    if(!length||length>=image.size()){error="helper-controller-image-unavailable";return {};}
    auto p=std::make_unique<PreparedOwnedHelper::Impl>();
    p->executable=std::filesystem::path(std::wstring(image.data(),length)).parent_path()/L"stsync_owned_helper_diagnostic.exe";
    p->pipe=WindowsPrivatePipe::create(error);if(!p->pipe)return {};
    const auto ticks=born(GetCurrentProcess());
    if(!ticks){error="parent identity unavailable";return {};}
    const auto address=p->pipe->address();p->nonce=address.substr(address.size()-64);
    // UAC time is outside the source hold. The idle helper has no resources and
    // exits on disconnect; arming later supplies the original, unrenewed cutoff.
    const auto expiry=GetTickCount64()+300000;
    const std::wstring parameters=L"--prepare-capture "+std::wstring(address.begin(),address.end())+L" "+
        std::to_wstring(GetCurrentProcessId())+L" "+std::to_wstring(ticks)+L" "+std::to_wstring(expiry)+L" "+
        std::wstring(p->nonce.begin(),p->nonce.end());
    const auto executable=p->executable.wstring();
    const auto directory=p->executable.parent_path().wstring();
    SHELLEXECUTEINFOW launch{};launch.cbSize=sizeof(launch);
    launch.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
    launch.lpVerb=L"runas";launch.lpFile=executable.c_str();launch.lpParameters=parameters.c_str();
    launch.lpDirectory=directory.c_str();launch.nShow=SW_HIDE;
    if(!ShellExecuteExW(&launch)) {
        const auto code=GetLastError();
        error=code==ERROR_CANCELLED?"snapshot-elevation-cancelled":"snapshot-elevation-failed: "+std::to_string(code);
        return {};
    }
    p->process=launch.hProcess;
    const auto child_born=p->process?born(p->process):0;
    std::string ready;
    if(!child_born||GetTickCount64()>=expiry||
       !p->pipe->accept_owned_child(p->process,child_born,30000,error)||
       !p->pipe->receive_line(ready,30000,error)||ready!="ready "+p->nonce) {
        if(error.empty())error="snapshot-elevation-handshake-failed";return {};
    }
    return std::shared_ptr<PreparedOwnedHelper>(new PreparedOwnedHelper(std::move(p)));
#endif
}
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start(const Options& o,
        std::function<bool()> current,std::string& error) {
    return start_impl(o,{},std::move(current),error);
}
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start_recovery_diagnostic(const Options& o,
        std::shared_ptr<detail::VssIntentAdmission> recovery,std::function<bool()> current,std::string& error) {
    if(!o.diagnostic_recovery_enabled||!recovery){error="recovery diagnostic disabled or missing real guard";return {};}
    return start_impl(o,std::move(recovery),std::move(current),error);
}
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start_held_recovery_diagnostic(const Options& o,
        std::shared_ptr<HelperLifecycleCustody> lifecycle,std::function<bool()> current,std::string& error) {
    if(!lifecycle||!o.diagnostic_recovery_enabled||!lifecycle->recovery_||!lifecycle->claim(o.binding,o.deadline)) {
        error="held helper custody unavailable";return {};
    }
    try {
        auto result=start_impl(o,lifecycle->recovery_,std::move(current),error,lifecycle);
        // A partially launched child is returned or retained by start_impl RAII.
        // Only a still-Launching token can become NoChild.
        lifecycle->no_child();return result;
    }catch(...) { lifecycle->no_child();throw; }
}
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start_impl(const Options& o,
        std::shared_ptr<detail::VssIntentAdmission> recovery,std::function<bool()> current,std::string& error,
        std::shared_ptr<HelperLifecycleCustody> lifecycle) {
    error.clear();
    if (o.capture_tree_enabled&&!lifecycle) { error="capture requires actual held lifecycle custody"; return {}; }
    if (!o.diagnostic_transport_enabled) { error = "helper disabled"; return {}; }
    const auto now = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(o.deadline - now).count();
    if (!helper_valid_binding(o.binding) || ms <= 0 || ms > 30000 || !current ||
        !o.executable.is_absolute()) { error = "invalid helper request"; return {}; }
    try { if (!current()) { error = "holder revoked"; return {}; } }
    catch (...) { error = "holder check failed"; return {}; }
#ifndef _WIN32
    (void)recovery;(void)lifecycle;error = "Windows helper unavailable"; return {};
#else
    if(recovery){
        // Never grant directory/lock custody to an arbitrary Options executable.
        // Resource diagnostics are restricted to the fixed sibling helper image.
        std::array<wchar_t,32768> image{};
        const auto length=GetModuleFileNameW(nullptr,image.data(),static_cast<DWORD>(image.size()));
        if(!length||length>=image.size()||o.executable.lexically_normal()!=
            (std::filesystem::path(std::wstring(image.data(),length)).parent_path()/L"stsync_owned_helper_diagnostic.exe").lexically_normal()){
            error="recovery helper must be the fixed controller sibling";return {};
        }
        if(!o.capture_tree_enabled) {
            static std::atomic_bool launched{};
            if(launched.exchange(true)){error="recovery diagnostic is one-shot";return {};}
        }
        // Real capture is single-use per held lifecycle, not per GUI process.
        // A new job still needs fresh admission, binding and retained custody.
    }
    const auto boot_expiry = GetTickCount64() + static_cast<ULONGLONG>(ms);
    auto p = std::make_unique<Impl>();
    p->capture_mode=o.capture_tree_enabled;
    p->lifecycle=std::move(lifecycle);p->current = std::move(current); p->deadline = o.deadline;p->recovery=std::move(recovery);
    auto prepared=o.prepared;
    if(prepared && (!o.capture_tree_enabled || !prepared->impl_ ||
       prepared->impl_->executable.lexically_normal()!=o.executable.lexically_normal() ||
       prepared->impl_->claimed.exchange(true))) {error="prepared helper unavailable";return {};}
    auto pipe = prepared?std::move(prepared->impl_->pipe):WindowsPrivatePipe::create(error);
    if (!pipe) return {};
    const auto exe = o.executable.wstring();
    // Explicit lpApplicationName, no shell/PATH resolution and no inherited handles.
    if (exe.find(L'"') != std::wstring::npos) { error = "invalid executable"; return {}; }
    const auto ticks = born(GetCurrentProcess());
    if (!ticks) { error = "parent identity unavailable"; return {}; }
    const auto address = pipe->address();
    std::wstring cmd = L"\"" + exe + L"\" " + (o.capture_tree_enabled?L"--capture-tree ":(p->recovery?L"--recovery-diagnostic ":L"--transport-diagnostic ")) +
        std::wstring(address.begin(), address.end()) + L" " + std::to_wstring(GetCurrentProcessId()) +
        L" " + std::to_wstring(ticks) + L" " + std::to_wstring(boot_expiry) +
        L" " + std::wstring(o.binding.begin(), o.binding.end());
    auto result = std::unique_ptr<OwnedHelperProcess>(new OwnedHelperProcess(std::move(p)));
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if(prepared) {
        pi.hProcess=std::exchange(prepared->impl_->process,nullptr);
        result->impl_->pull_recovery_handles=true;
    } else if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, o.executable.parent_path().c_str(), &si, &pi)) {
        error = "helper CreateProcess failed: " + std::to_string(GetLastError()); return {};
    }
    result->impl_->process = pi.hProcess;result->impl_->child_started=true;
    if(result->impl_->lifecycle){result->impl_->lifecycle->started();result->impl_->lifecycle->observe_process(pi.hProcess);}
    if(pi.hThread)CloseHandle(pi.hThread);
    result->impl_->state = State::Running;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(o.deadline - std::chrono::steady_clock::now()).count();
    const auto child_born = born(pi.hProcess);
    if (!child_born || remaining <= 0 || !result->impl_->live_policy() ||
        (!prepared && !pipe->accept_owned_child(pi.hProcess, child_born, static_cast<std::uint32_t>(std::min<std::int64_t>(remaining, 30000)), error))) {
        pipe->close(); result->cancel();
        if (error.empty()) error = "helper startup revoked";
        result->impl_->startup_error=error;
        // Return custody even on partial launch; caller must poll, not retry.
        return result;
    }
    if(prepared && !pipe->send_line("arm "+o.binding+" "+std::to_string(boot_expiry),
            static_cast<std::uint32_t>(std::min<std::int64_t>(remaining,30000)),error)) {
        result->impl_->startup_error="helper-arm: "+error;
        pipe->close();result->cancel();return result;
    }
    result->impl_->channel = std::make_unique<HelperCaptureChannel>(std::move(pipe),
        HelperCaptureChannel::Side::Controller, o.binding, o.deadline,result->impl_->pull_recovery_handles);
    return result;
#endif
}
bool OwnedHelperProcess::serve_check() {
    if (!impl_->live_policy() || !impl_->channel) { cancel(); return false; }
    if (!impl_->channel->serve_check([this] { return impl_->live_policy(); })) { cancel(); return false; }
    return true;
}
void OwnedHelperProcess::cancel() noexcept {
    if (impl_->state == State::Running) impl_->state = State::RevokedUnknown;
    if (impl_->channel) impl_->channel->revoke();
}
OwnedHelperProcess::State OwnedHelperProcess::poll() noexcept {
#ifdef _WIN32
    if (impl_->process) {
        const auto wait = WaitForSingleObject(impl_->process, 0);
        if (wait == WAIT_OBJECT_0) { cancel(); impl_->state = State::ExitedUnqualified;impl_->transfer.child_exited();if(impl_->lifecycle)impl_->lifecycle->exited(); }
        else if (wait != WAIT_TIMEOUT) cancel();
    }
#endif
    if (impl_->state == State::Running && !impl_->live_policy()) cancel();
    return impl_->state;
}
}

namespace stsync::desktop {
bool OwnedHelperProcess::serve_recovery_custody() {
    if(!impl_->recovery||!impl_->live_policy()||!impl_->channel||impl_->transfer.phase()!=snapshot::copy_detail::RecoveryTransferState::Phase::NotAttempted){cancel();return false;}
    const auto issue=[this]()->std::optional<snapshot::copy_detail::RecoveryCustodyWire>{
#ifdef _WIN32
        auto& p=*impl_;
        if(!p.live_policy()||!p.process||WaitForSingleObject(p.process,0)!=WAIT_TIMEOUT||!p.transfer.begin())return {}; // Before either native duplicate; irreversible.
        snapshot::copy_detail::RecoveryCustodyWire observed;
        if(!detail::observe_recovery_handles(p.recovery->directory_,p.recovery->lock_,observed))return {};
        // The elevated helper pulls from its authenticated, retained parent.
        // The UI never obtains PROCESS_DUP_HANDLE access to the elevated child.
        if(p.pull_recovery_handles) {
            observed.directory=reinterpret_cast<std::uintptr_t>(p.recovery->directory_);
            observed.lock=reinterpret_cast<std::uintptr_t>(p.recovery->lock_);
            if(!p.live_policy()||!snapshot::copy_detail::valid_recovery_custody(observed))return {};
            return observed;
        }
        HANDLE directory{},lock{};
        if(!DuplicateHandle(GetCurrentProcess(),p.recovery->directory_,p.process,&directory,0,FALSE,DUPLICATE_SAME_ACCESS))return {};
        if(!DuplicateHandle(GetCurrentProcess(),p.recovery->lock_,p.process,&lock,0,FALSE,DUPLICATE_SAME_ACCESS))return {};
        // These values exist in the child's handle table. Never CloseHandle them
        // locally or retry/guess remote closure after partial transmission.
        snapshot::copy_detail::RecoveryCustodyWire after;
        if(!p.live_policy()||!detail::observe_recovery_handles(p.recovery->directory_,p.recovery->lock_,after)||
            snapshot::copy_detail::recovery_custody_token(observed)!=snapshot::copy_detail::recovery_custody_token(after))return {};
        observed.directory=reinterpret_cast<std::uintptr_t>(directory);observed.lock=reinterpret_cast<std::uintptr_t>(lock);
        if(!snapshot::copy_detail::valid_recovery_custody(observed))return {};
        return observed;
#else
        return {};
#endif
    };
    if(!impl_->channel->serve_recovery_custody(issue,[this]{return impl_->live_policy();})){impl_->transfer.failed();cancel();return false;}
    if(!impl_->transfer.transmitted()){impl_->transfer.failed();cancel();return false;}
    return true;
}
}

namespace stsync::desktop {
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start_held_capture(const Options& options,
        std::shared_ptr<HelperLifecycleCustody> lifecycle,const CaptureJob& job,
        const snapshot::SourceDirectoryIdentity& identity,std::function<bool()> current,std::string& error) {
    if(!options.capture_tree_enabled||!lifecycle||!lifecycle->recovery_||
       !job.source.is_absolute()||!job.private_parent.is_absolute()||!snapshot::valid_source_directory_identity(identity)||
       !lifecycle->claim(options.binding,options.deadline)) {error="invalid bound capture job";return {};}
    try {
        auto result=start_impl(options,lifecycle->recovery_,std::move(current),error,lifecycle);
        lifecycle->no_child();
        if(result){result->impl_->capture_job=job;result->impl_->source_identity=identity;}
        return result;
    }catch(...){lifecycle->no_child();throw;}
}
bool OwnedHelperProcess::pump_captured_tree(const std::function<bool(std::string_view)>& accept,
        const std::function<bool(std::string_view)>& snapshot_point, std::string* error) {
    auto& p=*impl_;
    if(error)error->clear();
    const auto failed=[&](const char* stage) {
        cancel();
        std::string detail=!p.startup_error.empty()?p.startup_error:
            p.channel&&!p.channel->capture_failure().empty()?p.channel->capture_failure():stage;
#ifdef _WIN32
        // Failure-only bounded drain observation; never renew capture authority.
        if(p.process&&WaitForSingleObject(p.process,1000)==WAIT_OBJECT_0){
            DWORD code=0;
            if(GetExitCodeProcess(p.process,&code)){
                char value[16]{};std::snprintf(value,sizeof(value),"0x%08lx",static_cast<unsigned long>(code));
                detail+="; helper-exit=";detail+=value;
            }
            (void)poll();
        } else detail+="; helper-exit-unconfirmed";
#endif
        if(error)*error=std::move(detail);
        return false;
    };
    if(!p.capture_mode||p.capture_started||!accept||!p.live_policy()||!p.channel){return failed("capture-admission");}
    p.capture_started=true;
    try {
        const auto current=[this]{return impl_->live_policy();};
        if(!p.channel->serve_capture_job(p.capture_job,current)||
           !p.channel->serve_source_identity(p.source_identity,current)||!serve_recovery_custody()) {return failed("capture-handshake");}
        bool complete=false, validation_rejected=false, point_rejected=false;
        while(!complete) {
            if(!p.channel->serve_capture_step([&](std::string_view block){
                if(!accept(block)){validation_rejected=true;return false;}
                complete=!block.empty()&&block.front()=='T';return true;
            },current,[&](std::string_view receipt){
                if(!snapshot_point||!snapshot_point_matches_source(receipt,p.source_identity)||
                   !snapshot_point(receipt)){point_rejected=true;return false;}
                p.deadline=p.channel->copy_deadline();return true;
            })) {return failed(validation_rejected?"resource-validation":point_rejected?"snapshot-point-validation":"capture-resource-channel");}
        }
#ifdef _WIN32
        // T/ACK confirms only staged bytes. The helper must then close its
        // owned leaves/admission/parent and exit zero before staging can seal.
        for(;;) {
            if(!p.live_policy()){return failed("capture-exit-wait");}
            const auto wait=WaitForSingleObject(p.process,10);
            if(wait==WAIT_TIMEOUT)continue;
            if(wait!=WAIT_OBJECT_0){return failed("capture-exit-wait");}
            DWORD code=1;
            const bool exited=GetExitCodeProcess(p.process,&code)!=FALSE;
            const bool still_current=p.current&&p.current()&&(!p.lifecycle||!p.lifecycle->cancelled())&&
                std::chrono::steady_clock::now()<p.deadline;
            p.state=State::ExitedUnqualified;p.transfer.child_exited();
            if(p.lifecycle)p.lifecycle->exited();
            if(p.channel)p.channel->revoke();
            if(exited&&code==0&&still_current)return true;
            return failed("capture-final-exit");
        }
#else
        cancel();return false;
#endif
    }catch(...){return failed("capture-exception");}
}
}
