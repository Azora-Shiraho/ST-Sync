// Authenticated owned-resource helper. Resource capture is not publication authority.
#include "runtime/owned_helper_process.hpp"
#include "runtime/helper_capture_channel.hpp"
#include <limits>
#include "runtime/captured_tree_export.hpp"
#include "runtime/native_copy_parent.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
namespace {
int run_capture(stsync::desktop::HelperCaptureChannel& channel) {
    using namespace stsync::desktop;
    using namespace stsync::desktop::snapshot;
    auto job=channel.request_capture_job();if(!job)return 71;
    auto identity=channel.request_source_identity();if(!identity)return 72;
    auto custody=channel.request_recovery_custody();if(!custody)return 73;
    CopyParentStatus parent_status;
    auto parent=NativeCopyParent::open(job->private_parent,parent_status);if(!parent)return 74;
    auto cancelled=std::make_shared<std::atomic_bool>(false);
    // Resources may outlive the source freeze only after the actual native point
    // receives its authenticated ACK; channel and receipt enforce both phases.
    const auto copy_deadline=channel.copy_deadline();
    RecoveryAdmissionStatus admission_status;
    auto admission=NativeRecoveryAdmission::consume(std::move(custody),*parent,cancelled,copy_deadline,admission_status);
    if(!admission){
        if(!admission_status.resources_drained){(void)parent.release();return 79;}
        const bool closed=parent->close(parent_status);return closed?75:79;
    }
    bool exported=false,drained=false;
    std::uint32_t capture_error=0,capture_stage=0,file_error=0,native_error=0;
    try {
        auto result=capture_owned_tree_stream(job->source,*identity,*parent,*admission,cancelled,copy_deadline,
            [&]{return channel.check();},[&](std::string_view block){return channel.send_resource_block(block);},job->budget,
            [&](const detail::VssSnapshotExpectation& point){return channel.announce_snapshot_point(point,*identity);});
        exported=result.completed&&result.complete_tree;
        capture_error=result.transaction.hresult;
        capture_stage=static_cast<std::uint32_t>(result.transaction.failed_stage);
        file_error=static_cast<std::uint32_t>(result.status.error);native_error=result.status.native_error;
        drained=result.resources_drained;
        for(auto& file:result.files){
            PrivateLeafStatus status;
            if(file.content&&!file.content->discard(status))drained=false;
            if(file.cleanup_pending&&!file.cleanup_pending->discard(status))drained=false;
            if(!file.resources_drained)drained=false;
        }
    }catch(...){cancelled->store(true);drained=false;}
    const bool admission_closed=admission->close(admission_status);
    // Unknown I/O retains parent/admission until process end; never call that drained.
    bool parent_closed=false;
    if(drained&&admission_closed)parent_closed=parent->close(parent_status);
    if(!drained||!admission_closed){(void)admission.release();(void)parent.release();}
    if(exported&&drained&&admission_closed&&parent_closed)return 0;
    if(capture_error)(void)channel.report_capture_failure(capture_stage,capture_error,file_error,native_error);
    // Preserve the native failure, without exposing paths or capture content.
    return capture_error?static_cast<int>(capture_error):79;
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace stsync::desktop;
    if(argc!=7)return 64;
    const bool recovery=std::wstring(argv[1])==L"--recovery-diagnostic";
    const bool prepared=std::wstring(argv[1])==L"--prepare-capture";
    const bool capture=prepared||std::wstring(argv[1])==L"--capture-tree";
    if(!capture&&!recovery&&std::wstring(argv[1])!=L"--transport-diagnostic")return 64;
    unsigned long long pid{}, born{}, expiry{};
    if (!helper_parse_unsigned(argv[3], pid) || pid == 0 || pid > std::numeric_limits<std::uint32_t>::max() ||
        !helper_parse_unsigned(argv[4], born) || born == 0 || !helper_parse_unsigned(argv[5], expiry)) return 64;
    const auto now = GetTickCount64();
    if (expiry <= now || expiry - now > (prepared?300000ULL:30000ULL)) return 65;
    std::string address, binding;
    for (const auto c : std::wstring(argv[2])) { if (c > 127) return 64; address += static_cast<char>(c); }
    for (const auto c : std::wstring(argv[6])) { if (c > 127) return 64; binding += static_cast<char>(c); }
    if (!helper_valid_binding(binding)) return 64;
    // Establish local monotonic cutoff BEFORE connect; never renew after I/O.
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(expiry - now);
    std::string error;
    auto pipe = WindowsPrivatePipe::connect_parent(address, static_cast<std::uint32_t>(pid), born, error,prepared);
    if (!pipe) return 66;
    if(prepared) {
        // No COM, source access or recovery custody before authenticated arm.
        // The source hold starts only after UAC and this permission check finish.
        if(!OwnedHelperProcess::capture_permissions_available(error)||
           !pipe->send_line("ready "+binding,30000,error))return 66;
        std::string arm;
        if(!pipe->receive_prepared_arm(arm,expiry,error)||GetTickCount64()>=expiry||
           !arm.starts_with("arm ")||arm.size()<70||arm[68]!=' ')return 66;
        const auto next_binding=arm.substr(4,64);
        const auto expiry_text=arm.substr(69);
        unsigned long long capture_expiry{};
        if(!helper_valid_binding(next_binding)||
           !helper_parse_unsigned(std::wstring(expiry_text.begin(),expiry_text.end()),capture_expiry))return 66;
        const auto armed_at=GetTickCount64();
        if(capture_expiry<=armed_at||capture_expiry-armed_at>30000)return 65;
        binding=next_binding;
        deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(capture_expiry-armed_at);
    }
    HelperCaptureChannel channel(std::move(pipe), HelperCaptureChannel::Side::Helper, binding, deadline,prepared);
    if(capture){
        const auto hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        if(FAILED(hr))return 76;
        int code=79;try{code=run_capture(channel);}catch(...){channel.revoke();}
        CoUninitialize();return code;
    }
    std::unique_ptr<ReceivedRecoveryCustody> custody;
    if(recovery){custody=channel.request_recovery_custody();if(!custody||!custody->current())return 70;}
    // One request, then await revocation/deadline. No completion receipt exists.
    if (!channel.check()||(custody&&!custody->current())) return 67;
    return channel.check() ? 68 : 0;
}
#else
int main() { return 69; }
#endif
