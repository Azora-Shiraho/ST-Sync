#include "runtime/helper_recovery_custody.hpp"
#include <atomic>
#include <array>
#include <cstring>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#endif
namespace stsync::desktop {
namespace {
#ifdef _WIN32
bool private_acl(HANDLE h,bool protected_required) {
    HANDLE token{};if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return false;
    DWORD size{};GetTokenInformation(token,TokenUser,nullptr,0,&size);
    if(!size||size>65536){CloseHandle(token);return false;}
    std::vector<unsigned char> user;
    try{user.resize(size);}catch(...){CloseHandle(token);throw;}
    const auto got=GetTokenInformation(token,TokenUser,user.data(),size,&size);CloseHandle(token);if(!got)return false;
    const auto sid=reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    PSID owner{};PACL acl{};PSECURITY_DESCRIPTOR sd{};
    if(GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&acl,nullptr,&sd)!=ERROR_SUCCESS)return false;
    SECURITY_DESCRIPTOR_CONTROL control{};DWORD rev{};void* raw{};
    bool valid=owner&&EqualSid(owner,sid)&&acl&&acl->AceCount==1&&GetSecurityDescriptorControl(sd,&control,&rev)&&
        (!protected_required||(control&SE_DACL_PROTECTED))&&GetAce(acl,0,&raw);
    if(valid){const auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);valid=ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE&&
        !(ace->Header.AceFlags&INHERIT_ONLY_ACE)&&ace->Mask==FILE_ALL_ACCESS&&EqualSid(const_cast<DWORD*>(&ace->SidStart),sid);}
    if(sd)LocalFree(sd);return valid;
}
bool observe(HANDLE h,bool directory,FILE_ID_INFO& id,std::wstring& path) {
    FILE_STANDARD_INFO info{};FILE_ATTRIBUTE_TAG_INFO tag{};std::array<wchar_t,32768> text{};
    if(!h||h==INVALID_HANDLE_VALUE||GetFileType(h)!=FILE_TYPE_DISK||
        !GetFileInformationByHandleEx(h,FileStandardInfo,&info,sizeof(info))||
        !GetFileInformationByHandleEx(h,FileAttributeTagInfo,&tag,sizeof(tag))||
        !GetFileInformationByHandleEx(h,FileIdInfo,&id,sizeof(id))||
        static_cast<bool>(info.Directory)!=directory||info.DeletePending||info.NumberOfLinks!=1||
        (tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||!private_acl(h,directory))return false;
    const auto count=GetFinalPathNameByHandleW(h,text.data(),static_cast<DWORD>(text.size()),VOLUME_NAME_GUID|FILE_NAME_NORMALIZED);
    if(!count||count>=text.size())return false;path.assign(text.data(),count);
    return path.starts_with(L"\\\\?\\Volume{");
}
#endif
}
bool detail::observe_recovery_handles(void* directory,void* lock,snapshot::copy_detail::RecoveryCustodyWire& result) noexcept {
#ifdef _WIN32
    try{
        FILE_ID_INFO d{},l{};std::wstring path,leaf;std::array<wchar_t,16> fs{};
        if(!observe(directory,true,d,path)||!observe(lock,false,l,leaf)||d.VolumeSerialNumber!=l.VolumeSerialNumber||
            !GetVolumeInformationByHandleW(directory,nullptr,0,nullptr,nullptr,nullptr,fs.data(),static_cast<DWORD>(fs.size()))||std::wstring_view(fs.data())!=L"NTFS")return false;
        if(!path.ends_with(L"\\"))path+=L'\\';path+=L".admission-lock";
        if(path!=leaf)return false;
        snapshot::copy_detail::RecoveryCustodyWire observed;
        observed.directory=reinterpret_cast<std::uintptr_t>(directory);observed.lock=reinterpret_cast<std::uintptr_t>(lock);observed.volume=d.VolumeSerialNumber;
        std::memcpy(observed.directory_id.data(),d.FileId.Identifier,16);std::memcpy(observed.lock_id.data(),l.FileId.Identifier,16);
        if(!snapshot::copy_detail::valid_recovery_custody(observed))return false;result=observed;return true;
    }catch(...){return false;}
#else
    (void)directory;(void)lock;(void)result;return false;
#endif
}
struct ReceivedRecoveryCustody::Impl {
    snapshot::copy_detail::RecoveryCustodyWire wire;
    const std::thread::id owner=std::this_thread::get_id();
    bool revoked{},uncertain{},consumed{};
    std::shared_ptr<const std::atomic_bool> cancelled;
    std::chrono::steady_clock::time_point deadline,copy_deadline;
    std::shared_ptr<const std::atomic_bool> copy_phase;
#ifdef _WIN32
    HANDLE directory{},lock{};
    bool close()noexcept{
        if(uncertain||owner!=std::this_thread::get_id())return false;
        for(auto* h:{&lock,&directory})if(*h){if(CloseHandle(*h))*h=nullptr;else{uncertain=true;return false;}}
        return true;
    }
#endif
};
ReceivedRecoveryCustody::ReceivedRecoveryCustody(std::unique_ptr<Impl> p):impl_(std::move(p)){}
ReceivedRecoveryCustody::~ReceivedRecoveryCustody(){
#ifdef _WIN32
    if(impl_&&!impl_->close())(void)impl_.release();
#endif
}
std::unique_ptr<ReceivedRecoveryCustody> ReceivedRecoveryCustody::accept(const snapshot::copy_detail::RecoveryCustodyWire& wire,
        std::shared_ptr<const std::atomic_bool> cancelled,std::chrono::steady_clock::time_point deadline,
        std::shared_ptr<const std::atomic_bool> copy_phase,std::chrono::steady_clock::time_point copy_deadline) {
#ifdef _WIN32
    static std::atomic_bool attempted{};
    if(attempted.exchange(true)||!cancelled||!copy_phase||copy_phase->load()||copy_deadline<deadline||cancelled->load()||std::chrono::steady_clock::now()>=deadline||!snapshot::copy_detail::valid_recovery_custody(wire))return {};
    try{
        const auto directory=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(wire.directory));
        const auto lock=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(wire.lock));
        snapshot::copy_detail::RecoveryCustodyWire actual;
        if(!detail::observe_recovery_handles(directory,lock,actual)||snapshot::copy_detail::recovery_custody_token(actual)!=snapshot::copy_detail::recovery_custody_token(wire))return {};
        // Do not close unvalidated numeric handles on any reject path. This
        // one-shot diagnostic exits instead; OS cleanup owns ambiguous delivery.
        auto p=std::make_unique<Impl>();p->cancelled=std::move(cancelled);p->deadline=deadline;p->copy_phase=std::move(copy_phase);p->copy_deadline=copy_deadline;p->wire=wire;p->directory=directory;p->lock=lock;
        return std::unique_ptr<ReceivedRecoveryCustody>(new ReceivedRecoveryCustody(std::move(p)));
    }catch(...){return {};}
#else
    (void)wire;(void)cancelled;(void)deadline;(void)copy_phase;(void)copy_deadline;return {};
#endif
}
bool ReceivedRecoveryCustody::current()noexcept {
#ifdef _WIN32
    if(!session_current()||impl_->consumed)return false;
    try{snapshot::copy_detail::RecoveryCustodyWire actual;
        const bool ok=detail::observe_recovery_handles(impl_->directory,impl_->lock,actual)&&
            snapshot::copy_detail::recovery_custody_token(actual)==snapshot::copy_detail::recovery_custody_token(impl_->wire);
        if(!ok)impl_->revoked=true;return ok;
    }catch(...){impl_->revoked=true;return false;}
#else
    return false;
#endif
}
}

namespace stsync::desktop {
bool ReceivedRecoveryCustody::session_current() noexcept {
    if(!impl_)return false;
    const bool ok=!impl_->revoked&&!impl_->uncertain&&impl_->owner==std::this_thread::get_id()&&
        impl_->cancelled&&!impl_->cancelled->load()&&impl_->copy_phase&&std::chrono::steady_clock::now()<(impl_->copy_phase->load()?impl_->copy_deadline:impl_->deadline);
    if(!ok)impl_->revoked=true;
    return ok;
}
bool ReceivedRecoveryCustody::take_for_admission(void*& directory,void*& lock) noexcept {
    directory=nullptr;lock=nullptr;
#ifdef _WIN32
    if(!current())return false;
    impl_->consumed=true;
    directory=impl_->directory;lock=impl_->lock;
    impl_->directory=nullptr;impl_->lock=nullptr;
    return true;
#else
    return false;
#endif
}
}
