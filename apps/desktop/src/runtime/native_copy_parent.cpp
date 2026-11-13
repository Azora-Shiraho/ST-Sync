#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Private copy parent must remain in the dedicated helper."
#endif
#include "native_copy_parent.hpp"
#include "copy_detail/copy_parent_path.hpp"
#include <array>
#include <atomic>
#include <cstring>
#include <vector>
#include <utility>
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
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
#include <objbase.h>
#endif
namespace stsync::desktop::snapshot {
namespace {
#ifdef _WIN32
static_assert(sizeof(wchar_t)==sizeof(char16_t));
using CreateFn=NTSTATUS(NTAPI*)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);
constexpr ULONG file_open=1, file_directory=1, file_sync=0x20, file_open_reparse=0x200000, obj_dont_reparse=0x1000;
struct OpenRequest {
    std::wstring name;
    UNICODE_STRING unicode{};
    OBJECT_ATTRIBUTES attributes{};
    IO_STATUS_BLOCK io{};
    HANDLE output{};
};
std::atomic_bool parent_used{};
bool fail(CopyParentStatus& s,CopyParentError e,DWORD n=GetLastError()) {s={e,n};return false;}
bool qualified_directory(HANDLE h,CopyParentStatus& status) {
    FILE_STANDARD_INFO info{};FILE_ATTRIBUTE_TAG_INFO tag{};std::array<wchar_t,32> fs{};
    if(GetFileType(h)!=FILE_TYPE_DISK || !GetFileInformationByHandleEx(h,FileStandardInfo,&info,sizeof(info)) ||
       !GetFileInformationByHandleEx(h,FileAttributeTagInfo,&tag,sizeof(tag)))return fail(status,CopyParentError::Open);
    if(!info.Directory || info.DeletePending || (tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
        return fail(status,CopyParentError::Reparse,ERROR_NOT_SUPPORTED);
    if(!GetVolumeInformationByHandleW(h,nullptr,0,nullptr,nullptr,nullptr,fs.data(),static_cast<DWORD>(fs.size())) ||
       std::wstring_view(fs.data())!=L"NTFS")return fail(status,CopyParentError::Filesystem,ERROR_NOT_SUPPORTED);
    std::array<wchar_t,32768> path{};
    const auto count=GetFinalPathNameByHandleW(h,path.data(),static_cast<DWORD>(path.size()),VOLUME_NAME_GUID|FILE_NAME_OPENED);
    if(!count || count>=path.size() || !std::wstring_view(path.data(),count).starts_with(L"\\\\?\\Volume{"))
        return fail(status,CopyParentError::Filesystem,ERROR_NOT_SUPPORTED);
    return true;
}
bool private_acl(HANDLE h,CopyParentStatus& status) {
    HANDLE token{};if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return fail(status,CopyParentError::Security);
    DWORD size=0;GetTokenInformation(token,TokenUser,nullptr,0,&size);
    if(!size || size>65536){CloseHandle(token);return fail(status,CopyParentError::Security,ERROR_INVALID_DATA);}
    std::vector<unsigned char> user;
    try { user.resize(size); } catch (...) { CloseHandle(token); throw; }
    const auto got=GetTokenInformation(token,TokenUser,user.data(),size,&size);const auto error=GetLastError();CloseHandle(token);
    if(!got)return fail(status,CopyParentError::Security,error);
    auto sid=reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    PSID owner{};PACL acl{};PSECURITY_DESCRIPTOR sd{};
    const auto code=GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&acl,nullptr,&sd);
    if(code!=ERROR_SUCCESS)return fail(status,CopyParentError::Security,code);
    SECURITY_DESCRIPTOR_CONTROL control{};DWORD revision{};void* raw{};
    bool valid=owner && EqualSid(owner,sid) && acl && acl->AceCount==1 &&
        GetSecurityDescriptorControl(sd,&control,&revision) && (control&SE_DACL_PROTECTED) && GetAce(acl,0,&raw);
    if(valid) {
        const auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);
        valid=ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE && !(ace->Header.AceFlags&(INHERIT_ONLY_ACE|INHERITED_ACE)) &&
            ace->Mask==FILE_ALL_ACCESS && EqualSid(const_cast<DWORD*>(&ace->SidStart),sid);
    }
    LocalFree(sd);return valid || fail(status,CopyParentError::Security,ERROR_ACCESS_DENIED);
}
#endif
}
struct NativeCopyParent::Impl {
#ifdef _WIN32
    std::vector<HANDLE> handles;
    std::unique_ptr<OpenRequest> request;
    bool uncertain{};
    bool close(CopyParentStatus& status) noexcept {
        if(uncertain)return fail(status,CopyParentError::Uncertain,ERROR_IO_PENDING);
        bool success=true;
        for(auto it=handles.rbegin();it!=handles.rend();++it)if(*it) {
            if(CloseHandle(*it))*it=nullptr;
            else {success=false;status={CopyParentError::Uncertain,GetLastError()};}
        }
        return success;
    }
#else
    bool close(CopyParentStatus&) noexcept {return true;}
#endif
};
NativeCopyParent::NativeCopyParent(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
NativeCopyParent::~NativeCopyParent() {
    CopyParentStatus ignored;
    // One process-wide parent admission bounds retained storage to this single
    // state. Do not destroy pending request buffers or guess output ownership.
    if(!close(ignored))(void)impl_.release();
}
bool NativeCopyParent::close(CopyParentStatus& status) noexcept {
    status={};return !impl_ || impl_->close(status);
}
std::unique_ptr<NativeCopyParent> NativeCopyParent::open(const std::filesystem::path& path,CopyParentStatus& status) {
    status={};
#ifdef _WIN32
    if(parent_used.exchange(true)){fail(status,CopyParentError::Busy,ERROR_BUSY);return {};}
    std::vector<std::u16string> parts;
    std::u16string input;input.reserve(path.native().size());
    for(const auto unit:path.native())input.push_back(static_cast<char16_t>(unit));
    if(!copy_detail::split_copy_parent_path(input,parts)){fail(status,CopyParentError::InvalidPath,ERROR_INVALID_NAME);return {};}
    auto result=std::unique_ptr<NativeCopyParent>(new NativeCopyParent(std::make_unique<Impl>()));
    auto& state=*result->impl_;state.handles.reserve(parts.size()+1);
    const auto drive=path.native().substr(0,3);
    const auto root=CreateFileW(drive.c_str(),FILE_LIST_DIRECTORY|FILE_TRAVERSE|FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(root==INVALID_HANDLE_VALUE){fail(status,CopyParentError::Open);return {};}
    state.handles.push_back(root);
    if(!qualified_directory(root,status))return {};
    CreateFn create{};const auto module=GetModuleHandleW(L"ntdll.dll");const auto address=module?GetProcAddress(module,"NtCreateFile"):nullptr;
    static_assert(sizeof(create)==sizeof(address));std::memcpy(&create,&address,sizeof(create));
    if(!create){fail(status,CopyParentError::Unsupported,ERROR_NOT_SUPPORTED);return {};}
    for(const auto& name:parts) {
        state.request=std::make_unique<OpenRequest>();auto& q=*state.request;q.name.reserve(name.size());
        for(const auto unit:name)q.name.push_back(static_cast<wchar_t>(unit));
        q.unicode.Buffer=q.name.data();q.unicode.Length=static_cast<USHORT>(q.name.size()*sizeof(wchar_t));q.unicode.MaximumLength=q.unicode.Length;
        q.attributes.Length=static_cast<ULONG>(sizeof(q.attributes));q.attributes.RootDirectory=state.handles.back();q.attributes.ObjectName=&q.unicode;
        q.attributes.Attributes=obj_dont_reparse;q.io.Status=0x103;
        const auto code=create(&q.output,FILE_LIST_DIRECTORY|FILE_TRAVERSE|FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE,
            &q.attributes,&q.io,nullptr,0,FILE_SHARE_READ|FILE_SHARE_WRITE,file_open,file_directory|file_sync|file_open_reparse,nullptr,0);
        if(code!=0) {
            if((static_cast<std::uint32_t>(code)&0xc0000000U)!=0xc0000000U)state.uncertain=true;
            fail(status,state.uncertain?CopyParentError::Uncertain:CopyParentError::Open,static_cast<DWORD>(code));return {};
        }
        if(q.io.Status!=0 || q.io.Information!=1 || !q.output || q.output==INVALID_HANDLE_VALUE) {
            state.uncertain=true;fail(status,CopyParentError::Uncertain,ERROR_IO_PENDING);return {};
        }
        state.handles.push_back(q.output);q.output=nullptr;state.request.reset();
        if(!qualified_directory(state.handles.back(),status))return {};
    }
    if(!private_acl(state.handles.back(),status))return {};
    return result;
#else
    (void)path;status={CopyParentError::Unsupported,0};return {};
#endif
}
std::uintptr_t NativeCopyParent::native_handle() const noexcept {
#ifdef _WIN32
    return impl_ && !impl_->uncertain && !impl_->handles.empty()?reinterpret_cast<std::uintptr_t>(impl_->handles.back()):0;
#else
    return 0;
#endif
}
bool NativeCopyParent::make_leaf_name(std::u16string& output,PrivateLeafStatus& status) const {
#ifdef _WIN32
    CopyParentStatus checked;const auto h=reinterpret_cast<HANDLE>(native_handle());
    if(!h || !qualified_directory(h,checked) || !private_acl(h,checked)) {
        status={PrivateLeafError::Create,checked.native_error};return false;
    }
    GUID id{};if(CoCreateGuid(&id)!=S_OK){status={PrivateLeafError::Create,ERROR_GEN_FAILURE};return false;}
    std::array<unsigned char,16> bytes{};static_assert(sizeof(id)==16);std::memcpy(bytes.data(),&id,bytes.size());
    constexpr char16_t hex[]=u"0123456789abcdef";output=u"stsync-private-";
    for(const auto b:bytes){output.push_back(hex[b>>4]);output.push_back(hex[b&15]);}output+=u".tmp";return true;
#else
    (void)output;status={PrivateLeafError::Unsupported,0};return false;
#endif
}
}
