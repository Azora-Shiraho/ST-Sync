#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Native admission is restricted to the dedicated helper."
#endif
#include "native_recovery_admission.hpp"
#include "native_copy_parent.hpp"
#include "helper_recovery_custody.hpp"
#include <functional>
#include "copy_detail/recovery_directory_entries.hpp"
#include "copy_detail/recovery_admission_lifetime.hpp"
#include "engine/vss_intent_record.hpp"
#include <array>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#include <aclapi.h>
#endif
namespace stsync::desktop::snapshot {
namespace {
bool fail(RecoveryAdmissionStatus& s,RecoveryAdmissionError e,std::uint32_t code=0) noexcept{s.error=e;s.native_error=code;return false;}
#ifdef _WIN32
using CreateFn=NTSTATUS(NTAPI*)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);
std::atomic_bool admission_used{};
struct State {
    const NativeCopyParent& parent;const std::thread::id thread=std::this_thread::get_id();
    HANDLE pinned{},lock{},file{},output{};FILE_ID_INFO parent_id{},lock_id{};std::wstring parent_path;
    std::function<bool()> session;
    bool ready{},closed{},unknown{};copy_detail::RecoveryAdmissionLifetime lifetime;RecoveryAdmissionStatus status;
    std::shared_ptr<const std::atomic_bool> cancelled;std::chrono::steady_clock::time_point deadline;
    std::vector<unsigned char> token_user;SECURITY_DESCRIPTOR security{};PACL acl{};
    std::wstring name;UNICODE_STRING unicode{};OBJECT_ATTRIBUTES attributes{};IO_STATUS_BLOCK io{};
    alignas(8) std::array<std::byte,65536> directory_bytes{};
    std::array<char,512> record{};DWORD read{};
    State(const NativeCopyParent& p,std::shared_ptr<const std::atomic_bool> c,std::chrono::steady_clock::time_point d):parent(p),cancelled(std::move(c)),deadline(d){}
    ~State(){if(acl)LocalFree(acl);}
};
bool create_security(State& s) {
    HANDLE token{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return fail(s.status,RecoveryAdmissionError::Parent,GetLastError());
    DWORD size{};GetTokenInformation(token,TokenUser,nullptr,0,&size);
    if(!size||size>65536){CloseHandle(token);return fail(s.status,RecoveryAdmissionError::Parent);}
    try{s.token_user.resize(size);}catch(...){CloseHandle(token);throw;}
    const auto ok=GetTokenInformation(token,TokenUser,s.token_user.data(),size,&size);const auto error=GetLastError();CloseHandle(token);
    if(!ok)return fail(s.status,RecoveryAdmissionError::Parent,error);
    const auto sid=reinterpret_cast<TOKEN_USER*>(s.token_user.data())->User.Sid;
    EXPLICIT_ACCESSW access{};access.grfAccessPermissions=FILE_ALL_ACCESS;access.grfAccessMode=SET_ACCESS;access.grfInheritance=NO_INHERITANCE;
    access.Trustee.TrusteeForm=TRUSTEE_IS_SID;access.Trustee.TrusteeType=TRUSTEE_IS_USER;access.Trustee.ptstrName=reinterpret_cast<LPWSTR>(sid);
    const auto code=SetEntriesInAclW(1,&access,nullptr,&s.acl);
    if(code!=ERROR_SUCCESS||!s.acl)return fail(s.status,RecoveryAdmissionError::Parent,code);
    return (InitializeSecurityDescriptor(&s.security,SECURITY_DESCRIPTOR_REVISION)&&SetSecurityDescriptorOwner(&s.security,sid,FALSE)&&
        SetSecurityDescriptorDacl(&s.security,TRUE,s.acl,FALSE)&&SetSecurityDescriptorControl(&s.security,SE_DACL_PROTECTED,SE_DACL_PROTECTED))||
        fail(s.status,RecoveryAdmissionError::Parent,GetLastError());
}
bool private_acl(State& s,HANDLE h,bool require_protected) {
    PSID owner{};PACL acl{};PSECURITY_DESCRIPTOR descriptor{};
    const auto code=GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&acl,nullptr,&descriptor);
    if(code!=ERROR_SUCCESS)return fail(s.status,RecoveryAdmissionError::Parent,code);
    const auto sid=reinterpret_cast<TOKEN_USER*>(s.token_user.data())->User.Sid;
    SECURITY_DESCRIPTOR_CONTROL control{};DWORD revision{};void* raw{};
    bool valid=owner&&EqualSid(owner,sid)&&acl&&acl->AceCount==1&&GetSecurityDescriptorControl(descriptor,&control,&revision)&&
        (!require_protected||(control&SE_DACL_PROTECTED))&&GetAce(acl,0,&raw);
    if(valid){const auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);valid=ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE&&
        !(ace->Header.AceFlags&INHERIT_ONLY_ACE)&&ace->Mask==FILE_ALL_ACCESS&&EqualSid(const_cast<DWORD*>(&ace->SidStart),sid);}
    if(descriptor)LocalFree(descriptor);
    return valid||fail(s.status,RecoveryAdmissionError::Parent,ERROR_ACCESS_DENIED);
}
bool identity(HANDLE h,FILE_ID_INFO& id,std::wstring& path,bool directory) {
    FILE_STANDARD_INFO info{};FILE_ATTRIBUTE_TAG_INFO tag{};std::array<wchar_t,32768> text{};
    if(GetFileType(h)!=FILE_TYPE_DISK||!GetFileInformationByHandleEx(h,FileStandardInfo,&info,sizeof(info))||
        !GetFileInformationByHandleEx(h,FileAttributeTagInfo,&tag,sizeof(tag))||!GetFileInformationByHandleEx(h,FileIdInfo,&id,sizeof(id))||
        static_cast<bool>(info.Directory)!=directory||info.DeletePending||info.NumberOfLinks!=1||(tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    const auto count=GetFinalPathNameByHandleW(h,text.data(),static_cast<DWORD>(text.size()),VOLUME_NAME_GUID|FILE_NAME_NORMALIZED);
    if(!count||count>=text.size())return false;
    path.assign(text.data(),count);return path.starts_with(L"\\\\?\\Volume{");
}
bool equal_id(const FILE_ID_INFO& a,const FILE_ID_INFO& b){return a.VolumeSerialNumber==b.VolumeSerialNumber&&std::memcmp(a.FileId.Identifier,b.FileId.Identifier,16)==0;}
std::wstring child_path(const State& s,std::wstring_view leaf){auto p=s.parent_path;if(!p.ends_with(L"\\"))p+=L'\\';p+=leaf;return p;}
bool gate(State& s) {
    if((s.session&&!s.session())||s.thread!=std::this_thread::get_id()||s.closed||s.unknown||!s.lifetime.current()||!s.pinned||!s.cancelled||s.cancelled->load()||std::chrono::steady_clock::now()>=s.deadline)return fail(s.status,RecoveryAdmissionError::Revoked);
    FILE_ID_INFO id{};std::wstring path;
    if(!identity(s.pinned,id,path,true)||!equal_id(id,s.parent_id)||path!=s.parent_path||!private_acl(s,s.pinned,true))
        return fail(s.status,RecoveryAdmissionError::Revoked,GetLastError());
    if(s.lock&&(!identity(s.lock,id,path,false)||!equal_id(id,s.lock_id)||path!=child_path(s,L".admission-lock")||!private_acl(s,s.lock,false)))
        return fail(s.status,RecoveryAdmissionError::Revoked,GetLastError());
    return true;
}
bool close_one(State& s,HANDLE& h) noexcept {
    if(!h)return true;
    if(CloseHandle(h)){h=nullptr;return true;}
    s.unknown=true;s.status.resources_drained=false;return fail(s.status,RecoveryAdmissionError::Close,GetLastError());
}
bool close_state(State& s) noexcept {
    s.ready=false;
    if(!s.lifetime.request_close()){s.status.resources_drained=false;return fail(s.status,RecoveryAdmissionError::Busy);}
    if(s.unknown||s.thread!=std::this_thread::get_id()){s.status.resources_drained=false;return fail(s.status,RecoveryAdmissionError::Uncertain);}
    // Stop on the first unknown close. Never retry the same handle later.
    if(!close_one(s,s.file)||!close_one(s,s.lock)||!close_one(s,s.pinned))return false;
    s.closed=true;return true;
}
bool open_leaf(State& s,std::u16string_view name,bool lock) {
    if(!gate(s)||s.file||s.output)return false;
    s.name.clear();for(const auto c:name)s.name+=static_cast<wchar_t>(c);
    s.unicode.Buffer=s.name.data();s.unicode.Length=static_cast<USHORT>(s.name.size()*sizeof(wchar_t));s.unicode.MaximumLength=s.unicode.Length;
    s.attributes={};s.attributes.Length=static_cast<ULONG>(sizeof(s.attributes));s.attributes.RootDirectory=s.pinned;s.attributes.ObjectName=&s.unicode;
    s.attributes.Attributes=0x1000;s.attributes.SecurityDescriptor=lock?&s.security:nullptr;s.io={};s.io.Status=0x103;
    CreateFn create{};const auto module=GetModuleHandleW(L"ntdll.dll");const auto address=module?GetProcAddress(module,"NtCreateFile"):nullptr;
    static_assert(sizeof(create)==sizeof(address));std::memcpy(&create,&address,sizeof(create));
    if(!create)return fail(s.status,RecoveryAdmissionError::Unsupported);
    const auto code=create(&s.output,GENERIC_READ|READ_CONTROL|FILE_READ_ATTRIBUTES|SYNCHRONIZE|(lock?GENERIC_WRITE:0),&s.attributes,&s.io,nullptr,
        FILE_ATTRIBUTE_NORMAL,lock?0:FILE_SHARE_READ,lock?3:1,0x20|0x40|0x200000,nullptr,0);
    if(code!=0){if(s.output||(static_cast<std::uint32_t>(code)&0xc0000000U)!=0xc0000000U){s.unknown=true;s.status.resources_drained=false;}
        return fail(s.status,s.unknown?RecoveryAdmissionError::Uncertain:(lock?RecoveryAdmissionError::Lock:RecoveryAdmissionError::Record),static_cast<std::uint32_t>(code));}
    if(s.io.Status!=0||(s.io.Information!=1&&!(lock&&s.io.Information==2))||!s.output||s.output==INVALID_HANDLE_VALUE){
        s.unknown=true;s.status.resources_drained=false;return fail(s.status,RecoveryAdmissionError::Uncertain);}
    s.file=s.output;s.output=nullptr;return true;
}
bool check_record(State& s,const copy_detail::RecoveryEntry& entry) {
    if(!open_leaf(s,entry.name,false))return false;
    FILE_ID_INFO id{};std::wstring path;LARGE_INTEGER size{};
    bool ok=identity(s.file,id,path,false)&&id.VolumeSerialNumber==s.parent_id.VolumeSerialNumber&&
        std::memcmp(id.FileId.Identifier,entry.id.data(),16)==0&&path==child_path(s,s.name)&&private_acl(s,s.file,false)&&
        GetFileSizeEx(s.file,&size)&&size.QuadPart>0&&size.QuadPart<=static_cast<LONGLONG>(s.record.size());
    if(ok){s.read=0;ok=ReadFile(s.file,s.record.data(),static_cast<DWORD>(size.QuadPart),&s.read,nullptr)!=0;
        if(!ok&&GetLastError()==ERROR_IO_PENDING){s.unknown=true;s.status.resources_drained=false;return fail(s.status,RecoveryAdmissionError::Uncertain);}
        ok=ok&&static_cast<LONGLONG>(s.read)==size.QuadPart&&detail::has_complete_vss_intent_record(std::string_view(s.record.data(),s.read));}
    FILE_ID_INFO after{};std::wstring after_path;
    ok=ok&&identity(s.file,after,after_path,false)&&equal_id(id,after)&&path==after_path&&gate(s);
    if(!close_one(s,s.file))return false;
    return ok||fail(s.status,RecoveryAdmissionError::Record);
}
bool scan(State& s) {
    static_assert(offsetof(FILE_ID_EXTD_DIR_INFO,FileName)==88);
    static_assert(offsetof(FILE_ID_EXTD_DIR_INFO,FileId)==72);
    bool restart=true,lock_seen=false;std::size_t count=0;std::vector<std::u16string> names;
    while(true){
        if(!gate(s))return false;
        s.directory_bytes.fill(std::byte{});
        const auto kind=restart?FileIdExtdDirectoryRestartInfo:FileIdExtdDirectoryInfo;restart=false;
        if(!GetFileInformationByHandleEx(s.pinned,kind,s.directory_bytes.data(),static_cast<DWORD>(s.directory_bytes.size()))){
            const auto code=GetLastError();if(code==ERROR_NO_MORE_FILES)return (lock_seen&&gate(s))||fail(s.status,RecoveryAdmissionError::Enumeration);
            return fail(s.status,RecoveryAdmissionError::Enumeration,code);}
        std::vector<copy_detail::RecoveryEntry> entries;
        if(!copy_detail::recovery_entries(s.directory_bytes,entries))return fail(s.status,RecoveryAdmissionError::Enumeration);
        // Bound even batches containing only pseudo entries.
        if(++count>4096)return fail(s.status,RecoveryAdmissionError::Enumeration);
        for(const auto& entry:entries){
            if(names.size()>=4096)return fail(s.status,RecoveryAdmissionError::Enumeration);
            for(const auto& old:names)if(old==entry.name)return fail(s.status,RecoveryAdmissionError::Enumeration);
            names.push_back(entry.name);
            if(entry.name==u".admission-lock"){
                if(lock_seen||std::memcmp(entry.id.data(),s.lock_id.FileId.Identifier,16)!=0)return fail(s.status,RecoveryAdmissionError::Lock);
                lock_seen=true;
            }else if(!check_record(s,entry))return false;
        }
    }
}
#endif
}
struct NativeRecoveryAdmission::Impl {
#ifdef _WIN32
    std::unique_ptr<State> state;
    ~Impl(){if(state&&!close_state(*state))(void)state.release();}
#endif
};
NativeRecoveryAdmission::NativeRecoveryAdmission(std::unique_ptr<Impl> p):impl_(std::move(p)){}
NativeRecoveryAdmission::~NativeRecoveryAdmission()=default;
std::unique_ptr<NativeRecoveryAdmission> NativeRecoveryAdmission::acquire(const NativeCopyParent& parent,std::shared_ptr<const std::atomic_bool> cancelled,std::chrono::steady_clock::time_point deadline,RecoveryAdmissionStatus& status) {
    status={};
#ifdef _WIN32
    status.resources_drained=false;
    if(admission_used.exchange(true)){fail(status,RecoveryAdmissionError::Busy);return {};}
    try{
        auto impl=std::make_unique<Impl>();impl->state=std::make_unique<State>(parent,std::move(cancelled),deadline);auto& s=*impl->state;
        const auto raw=reinterpret_cast<HANDLE>(parent.native_handle());
        if(!raw||!DuplicateHandle(GetCurrentProcess(),raw,GetCurrentProcess(),&s.pinned,0,FALSE,DUPLICATE_SAME_ACCESS)){
            fail(status,RecoveryAdmissionError::Parent,GetLastError());return {};}
        if(!create_security(s)||!identity(s.pinned,s.parent_id,s.parent_path,true)||!private_acl(s,s.pinned,true)||!open_leaf(s,u".admission-lock",true)){
            status=s.status;if(status.error==RecoveryAdmissionError::None)status.error=RecoveryAdmissionError::Parent;status.resources_drained=false;return {};}
        s.lock=s.file;s.file=nullptr;std::wstring path;
        if(!identity(s.lock,s.lock_id,path,false)||path!=child_path(s,L".admission-lock")||!private_acl(s,s.lock,false)||!scan(s)){
            status=s.status;if(status.error==RecoveryAdmissionError::None)status.error=RecoveryAdmissionError::Parent;status.resources_drained=false;return {};}
        s.ready=true;status={};return std::unique_ptr<NativeRecoveryAdmission>(new NativeRecoveryAdmission(std::move(impl)));
    }catch(...){status.resources_drained=false;fail(status,RecoveryAdmissionError::Exception);return {};}
#else
    (void)parent;(void)cancelled;(void)deadline;fail(status,RecoveryAdmissionError::Unsupported);return {};
#endif
}

std::unique_ptr<NativeRecoveryAdmission> NativeRecoveryAdmission::consume(std::unique_ptr<ReceivedRecoveryCustody> receipt,
        const NativeCopyParent& parent,std::shared_ptr<const std::atomic_bool> cancelled,
        std::chrono::steady_clock::time_point deadline,RecoveryAdmissionStatus& status) {
    status={};
#ifdef _WIN32
    status.resources_drained=false;
    if(admission_used.exchange(true)){fail(status,RecoveryAdmissionError::Busy);return {};}
    try {
        // Allocate all native ownership containers and the session callback before
        // taking either handle. The original controller lock stays held throughout.
        auto result=std::unique_ptr<NativeRecoveryAdmission>(new NativeRecoveryAdmission(std::make_unique<Impl>()));
        result->impl_->state=std::make_unique<State>(parent,std::move(cancelled),deadline);
        auto& s=*result->impl_->state;
        auto retained=std::shared_ptr<ReceivedRecoveryCustody>(std::move(receipt));
        if(!retained||!retained->current()){fail(status,RecoveryAdmissionError::Revoked);return {};}
        s.session=[retained]{return retained->session_current();};
        void* directory{};void* lock{};
        if(!retained->take_for_admission(directory,lock)){fail(status,RecoveryAdmissionError::Revoked);return {};}
        s.pinned=directory;s.lock=lock;
        // Do not open a second lock. Identity is checked against the still-open
        // independently qualified parent, not accepted from wire integers.
        FILE_ID_INFO expected{};std::wstring expected_path,lock_path;
        const auto raw=reinterpret_cast<HANDLE>(parent.native_handle());
        if(!raw||!create_security(s)||!identity(raw,expected,expected_path,true)||!private_acl(s,raw,true)||
            !identity(s.pinned,s.parent_id,s.parent_path,true)||!equal_id(expected,s.parent_id)||expected_path!=s.parent_path||
            !private_acl(s,s.pinned,true)||!identity(s.lock,s.lock_id,lock_path,false)||
            lock_path!=child_path(s,L".admission-lock")||!private_acl(s,s.lock,false)||!gate(s)||!scan(s)) {
            status=s.status;if(status.error==RecoveryAdmissionError::None)status.error=RecoveryAdmissionError::Parent;
            status.resources_drained=false;return {};
        }
        s.ready=true;
        if(!result->current(parent)){status=s.status;status.resources_drained=false;return {};}
        status={};return result;
    }catch(...){status.resources_drained=false;fail(status,RecoveryAdmissionError::Exception);return {};}
#else
    (void)receipt;(void)parent;(void)cancelled;(void)deadline;fail(status,RecoveryAdmissionError::Unsupported);return {};
#endif
}

bool NativeRecoveryAdmission::current(const NativeCopyParent& parent) noexcept {
#ifdef _WIN32
    try{
        if(!impl_||!impl_->state)return false;
        auto& s=*impl_->state;
        FILE_ID_INFO actual{};std::wstring path;
        const bool valid=&s.parent==&parent&&parent.native_handle()&&s.ready&&
            identity(reinterpret_cast<HANDLE>(parent.native_handle()),actual,path,true)&&equal_id(actual,s.parent_id)&&
            path==s.parent_path&&private_acl(s,reinterpret_cast<HANDLE>(parent.native_handle()),true)&&gate(s);
        if(!valid){s.ready=false;s.lifetime.revoke();}
        return valid;
    }catch(...){if(impl_&&impl_->state){impl_->state->ready=false;impl_->state->lifetime.revoke();}return false;}
#else
    (void)parent;return false;
#endif
}
bool NativeRecoveryAdmission::close(RecoveryAdmissionStatus& status) noexcept {
#ifdef _WIN32
    if(!impl_||!impl_->state)return fail(status,RecoveryAdmissionError::Revoked);
    const auto ok=close_state(*impl_->state);status=impl_->state->status;return ok;
#else
    return fail(status,RecoveryAdmissionError::Unsupported);
#endif
}
bool NativeRecoveryAdmission::resources_drained()const noexcept {
#ifdef _WIN32
    return impl_&&impl_->state&&!impl_->state->unknown&&impl_->state->lifetime.drained()&&impl_->state->status.resources_drained;
#else
    return true;
#endif
}
bool NativeRecoveryAdmission::begin_capture(const NativeCopyParent& parent) noexcept {
#ifdef _WIN32
    return current(parent)&&impl_->state->lifetime.begin();
#else
    (void)parent;return false;
#endif
}
void NativeRecoveryAdmission::finish_capture(bool drained) noexcept {
#ifdef _WIN32
    if(!impl_||!impl_->state)return;
    auto& s=*impl_->state;
    if(!s.lifetime.finish(drained&&s.thread==std::this_thread::get_id())){
        s.unknown=true;s.ready=false;s.status.resources_drained=false;
        fail(s.status,RecoveryAdmissionError::Uncertain);return;
    }
    if(!s.unknown)s.status.resources_drained=true;
#else
    (void)drained;
#endif
}

}
