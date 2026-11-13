#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Owned journal belongs only in the dedicated helper."
#endif
#include "native_owned_journal.hpp"
#include "native_copy_parent.hpp"
#include "native_recovery_admission.hpp"
#include "pinned_source_origin.hpp"
#include "engine/vss_intent_record.hpp"
#include "copy_detail/snapshot_path.hpp"
#include <array>
#include <atomic>
#include <cstring>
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
bool fail(OwnedJournalStatus& status,OwnedJournalError code,std::uint32_t native=0) noexcept {
    status.error=code;status.native_error=native;return false;
}
#ifdef _WIN32
using CreateFn=NTSTATUS(NTAPI*)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);
std::atomic_bool journal_used{};
struct JournalState {
    PinnedSourceOrigin& origin;const NativeCopyParent& parent;NativeRecoveryAdmission& admission;
    const std::thread::id thread=std::this_thread::get_id();
    HANDLE pinned{},file{},output{};FILE_ID_INFO parent_id{},file_id{};std::wstring parent_path;
    bool attempted{},ready{},terminal{},unknown{},closed{};
    std::u16string leaf;std::wstring name;UNICODE_STRING unicode{};OBJECT_ATTRIBUTES attributes{};IO_STATUS_BLOCK io{};
    std::vector<unsigned char> token_user;SECURITY_DESCRIPTOR security{};PACL acl{};
    std::string bytes;DWORD count{};std::uint64_t written{};
    OwnedJournalStatus last;
    JournalState(PinnedSourceOrigin& o,const NativeCopyParent& p,NativeRecoveryAdmission& a):origin(o),parent(p),admission(a){}
    ~JournalState(){if(acl)LocalFree(acl);}
};
bool private_security(JournalState& request, OwnedJournalStatus& status) {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return fail(status, OwnedJournalError::Create);
    DWORD size{};
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (!size || size > 65536) { CloseHandle(token); return fail(status, OwnedJournalError::Create, ERROR_INVALID_DATA); }
    try { request.token_user.resize(size); } catch (...) { CloseHandle(token); throw; }
    const auto got = GetTokenInformation(token, TokenUser, request.token_user.data(), size, &size);
    const auto native = GetLastError(); CloseHandle(token);
    if (!got) return fail(status, OwnedJournalError::Create, native);
    auto sid = reinterpret_cast<TOKEN_USER*>(request.token_user.data())->User.Sid;
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_ALL_ACCESS; access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID; access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL built_acl{};
    const auto built = SetEntriesInAclW(1, &access, nullptr, &built_acl);
    if (built != ERROR_SUCCESS) return fail(status, OwnedJournalError::Create, built);
    if (!built_acl) return fail(status, OwnedJournalError::Create, ERROR_INVALID_DATA);
    request.acl = built_acl;
    if (!InitializeSecurityDescriptor(&request.security, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&request.security, sid, FALSE) ||
        !SetSecurityDescriptorDacl(&request.security, TRUE, request.acl, FALSE) ||
        !SetSecurityDescriptorControl(&request.security, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
        return fail(status, OwnedJournalError::Create);
    return true;
}
bool private_acl(JournalState& s) {
    PSID owner{};PACL acl{};PSECURITY_DESCRIPTOR descriptor{};
    const auto code=GetSecurityInfo(s.pinned,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
        &owner,nullptr,&acl,nullptr,&descriptor);
    if(code!=ERROR_SUCCESS)return fail(s.last,OwnedJournalError::Metadata,code);
    const auto sid=reinterpret_cast<TOKEN_USER*>(s.token_user.data())->User.Sid;
    SECURITY_DESCRIPTOR_CONTROL control{};DWORD revision{};void* ace{};
    bool valid=owner&&EqualSid(owner,sid)&&acl&&acl->AceCount==1&&
        GetSecurityDescriptorControl(descriptor,&control,&revision)&&(control&SE_DACL_PROTECTED)&&GetAce(acl,0,&ace);
    if(valid){const auto* allow=static_cast<ACCESS_ALLOWED_ACE*>(ace);valid=allow->Header.AceType==ACCESS_ALLOWED_ACE_TYPE&&
        !(allow->Header.AceFlags&(INHERIT_ONLY_ACE|INHERITED_ACE))&&allow->Mask==FILE_ALL_ACCESS&&
        EqualSid(const_cast<DWORD*>(&allow->SidStart),sid);}
    if(descriptor)LocalFree(descriptor);
    return valid||fail(s.last,OwnedJournalError::Metadata,ERROR_ACCESS_DENIED);
}
bool parent_observation(JournalState& s,FILE_ID_INFO& id,std::wstring& path) {
    FILE_STANDARD_INFO standard{};FILE_ATTRIBUTE_TAG_INFO tag{};std::array<wchar_t,32768> text{};
    if(GetFileType(s.pinned)!=FILE_TYPE_DISK||!GetFileInformationByHandleEx(s.pinned,FileIdInfo,&id,sizeof(id))||
       !GetFileInformationByHandleEx(s.pinned,FileStandardInfo,&standard,sizeof(standard))||
       !GetFileInformationByHandleEx(s.pinned,FileAttributeTagInfo,&tag,sizeof(tag)))return fail(s.last,OwnedJournalError::Metadata,GetLastError());
    if(!standard.Directory||standard.DeletePending||standard.NumberOfLinks!=1||(tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
        return fail(s.last,OwnedJournalError::Metadata,ERROR_NOT_SUPPORTED);
    const auto n=GetFinalPathNameByHandleW(s.pinned,text.data(),static_cast<DWORD>(text.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_GUID);
    if(!n||n>=text.size())return fail(s.last,OwnedJournalError::Metadata,GetLastError());
    path.assign(text.data(),n);return private_acl(s);
}
bool file_observation(JournalState& s) {
    if(!s.file)return true;
    FILE_ID_INFO id{};FILE_STANDARD_INFO standard{};FILE_ATTRIBUTE_TAG_INFO tag{};std::array<wchar_t,32768> text{};
    if(!GetFileInformationByHandleEx(s.file,FileIdInfo,&id,sizeof(id))||
        !GetFileInformationByHandleEx(s.file,FileStandardInfo,&standard,sizeof(standard))||
        !GetFileInformationByHandleEx(s.file,FileAttributeTagInfo,&tag,sizeof(tag))||standard.Directory||standard.DeletePending||
        standard.NumberOfLinks!=1||(tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||id.VolumeSerialNumber!=s.file_id.VolumeSerialNumber||
        std::memcmp(id.FileId.Identifier,s.file_id.FileId.Identifier,16)!=0)return fail(s.last,OwnedJournalError::Metadata);
    const auto n=GetFinalPathNameByHandleW(s.file,text.data(),static_cast<DWORD>(text.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_GUID);
    if(!n||n>=text.size())return fail(s.last,OwnedJournalError::Metadata,GetLastError());
    auto expected=s.parent_path;if(!expected.ends_with(L"\\"))expected+=L'\\';expected+=s.name;
    return std::wstring_view(text.data(),n)==expected||fail(s.last,OwnedJournalError::Metadata);
}
bool gate(JournalState& s) {
    if(s.thread!=std::this_thread::get_id()||s.unknown||s.closed||!s.pinned)return fail(s.last,OwnedJournalError::Revoked);
    SnapshotFileStatus source;FILE_ID_INFO id{};std::wstring path;
    if(!s.admission.current(s.parent)||!s.origin.allows_private_parent(s.parent,source)||!parent_observation(s,id,path)||path!=s.parent_path||
        id.VolumeSerialNumber!=s.parent_id.VolumeSerialNumber||std::memcmp(id.FileId.Identifier,s.parent_id.FileId.Identifier,16)!=0)
        return fail(s.last,OwnedJournalError::Revoked,s.last.native_error);
    return file_observation(s)&&s.admission.current(s.parent);
}
bool close_state(JournalState& s) noexcept {
    if(s.thread!=std::this_thread::get_id()){s.last.resources_drained=false;return fail(s.last,OwnedJournalError::Uncertain);}
    if(s.unknown){s.last.resources_drained=false;return fail(s.last,OwnedJournalError::Uncertain,s.last.native_error);}
    bool ok=true;
    for(auto* handle:{&s.file,&s.pinned})if(*handle){
        if(CloseHandle(*handle))*handle=nullptr;
        else{ok=false;fail(s.last,OwnedJournalError::Close,GetLastError());}
    }
    if(!ok){s.unknown=true;s.last.resources_drained=false;return false;}
    s.closed=true;return true;
}
bool append(JournalState& s,std::string bytes) {
    if(!gate(s)||!s.file||bytes.size()>512)return false;
    s.bytes=std::move(bytes);s.count=0;
    const auto ok=WriteFile(s.file,s.bytes.data(),static_cast<DWORD>(s.bytes.size()),&s.count,nullptr);
    if(!ok){const auto code=GetLastError();if(code==ERROR_IO_PENDING){s.unknown=true;s.last.resources_drained=false;}
        return fail(s.last,s.unknown?OwnedJournalError::Uncertain:OwnedJournalError::Write,code);}
    if(s.count!=s.bytes.size())return fail(s.last,OwnedJournalError::Write,ERROR_WRITE_FAULT);
    s.written+=s.count;
    if(!FlushFileBuffers(s.file)){const auto code=GetLastError();if(code==ERROR_IO_PENDING){s.unknown=true;s.last.resources_drained=false;}
        return fail(s.last,s.unknown?OwnedJournalError::Uncertain:OwnedJournalError::Flush,code);}
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(s.file,&size)||size.QuadPart<0||static_cast<std::uint64_t>(size.QuadPart)!=s.written)
        return fail(s.last,OwnedJournalError::Metadata,GetLastError());
    return gate(s);
}
#endif
}
struct NativeOwnedJournal::Impl {
    std::u16string leaf;
#ifdef _WIN32
    std::unique_ptr<JournalState> state;
    ~Impl(){if(state&&!close_state(*state))(void)state.release();}
#endif
};
NativeOwnedJournal::NativeOwnedJournal(std::unique_ptr<Impl> p):impl_(std::move(p)){}
NativeOwnedJournal::~NativeOwnedJournal()=default;
const std::u16string& NativeOwnedJournal::leaf_name()const noexcept{return impl_->leaf;}
bool NativeOwnedJournal::resources_drained()const noexcept{
#ifdef _WIN32
    return impl_&&impl_->state&&!impl_->state->unknown&&impl_->state->last.resources_drained;
#else
    return true;
#endif
}
bool NativeOwnedJournal::ready_for_owner()noexcept{
#ifdef _WIN32
    try{return impl_&&impl_->state&&!impl_->state->attempted&&gate(*impl_->state);}catch(...){return false;}
#else
    return false;
#endif
}
std::unique_ptr<NativeOwnedJournal> NativeOwnedJournal::prepare(PinnedSourceOrigin& origin,const NativeCopyParent& parent,NativeRecoveryAdmission& admission,OwnedJournalStatus& status){
    status={};
#ifdef _WIN32
    status.resources_drained=false; // Failed preparation has no returned close receipt.
    if(journal_used.exchange(true)){fail(status,OwnedJournalError::Invalid);return {};}
    try{
        auto owner=std::make_unique<Impl>();owner->state=std::make_unique<JournalState>(origin,parent,admission);auto& s=*owner->state;
        SnapshotFileStatus source;PrivateLeafStatus naming;
        if(!admission.current(parent)||!origin.allows_private_parent(parent,source)){fail(status,OwnedJournalError::Revoked);return {};}
        if(!parent.make_leaf_name(s.leaf,naming)){fail(status,OwnedJournalError::Create,naming.native_error);return {};}
        // The generated name remains unpredictable; recovery parses content,
        // not extension. Never accept a caller-selected file or overwrite one.
        s.leaf=u"vss-intent-"+s.leaf;owner->leaf=s.leaf;
        HANDLE duplicate{};
        if(!DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(parent.native_handle()),GetCurrentProcess(),&duplicate,0,FALSE,DUPLICATE_SAME_ACCESS)){
            fail(status,OwnedJournalError::Create,GetLastError());return {};}
        if(!duplicate||duplicate==INVALID_HANDLE_VALUE){fail(status,OwnedJournalError::Create,ERROR_INVALID_HANDLE);return {};}
        s.pinned=duplicate;
        if(!private_security(s,s.last)||!parent_observation(s,s.parent_id,s.parent_path)||!gate(s)){status=s.last;status.resources_drained=false;return {};}
        auto result=std::unique_ptr<NativeOwnedJournal>(new NativeOwnedJournal(std::move(owner)));
        status={};return result;
    }catch(...){status.resources_drained=false;fail(status,OwnedJournalError::Exception);return {};}
#else
    (void)origin;(void)parent;(void)admission;fail(status,OwnedJournalError::Unsupported);return {};
#endif
}
bool NativeOwnedJournal::begin(const detail::VssSnapshotExpectation& ids){
#ifdef _WIN32
    auto& s=*impl_->state;
    try{
        if(s.attempted||!gate(s)||!detail::valid_vss_intent_expectation(ids)||
            !copy_detail::ascii_equal(ids.original_volume,s.origin.identity().volume_guid_root))return false;
        s.attempted=true;
        CreateFn create{};const auto module=GetModuleHandleW(L"ntdll.dll");const auto address=module?GetProcAddress(module,"NtCreateFile"):nullptr;
        static_assert(sizeof(create)==sizeof(address));std::memcpy(&create,&address,sizeof(create));
        if(!create)return fail(s.last,OwnedJournalError::Unsupported);
        static_assert(sizeof(wchar_t)==sizeof(char16_t));s.name.reserve(s.leaf.size());for(const auto c:s.leaf)s.name.push_back(static_cast<wchar_t>(c));
        s.unicode.Buffer=s.name.data();s.unicode.Length=static_cast<USHORT>(s.name.size()*sizeof(wchar_t));s.unicode.MaximumLength=s.unicode.Length;
        s.attributes.Length=static_cast<ULONG>(sizeof(s.attributes));s.attributes.RootDirectory=s.pinned;s.attributes.ObjectName=&s.unicode;
        s.attributes.Attributes=0x1000;s.attributes.SecurityDescriptor=&s.security;s.io.Status=0x103;
        // FILE_CREATE, no sharing, synchronous write-through, no reparse, no
        // delete-on-close: an unresolved journal must survive helper retirement.
        const auto code=create(&s.output,GENERIC_WRITE|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&s.attributes,&s.io,nullptr,
            FILE_ATTRIBUTE_NORMAL,0,2,0x20|0x40|0x2|0x200000,nullptr,0);
        if(code!=0){if((static_cast<std::uint32_t>(code)&0xc0000000U)!=0xc0000000U){s.unknown=true;s.last.resources_drained=false;}
            return fail(s.last,s.unknown?OwnedJournalError::Uncertain:OwnedJournalError::Create,static_cast<std::uint32_t>(code));}
        if(s.io.Status!=0||s.io.Information!=2||!s.output||s.output==INVALID_HANDLE_VALUE){s.unknown=true;s.last.resources_drained=false;return fail(s.last,OwnedJournalError::Uncertain);}
        s.file=s.output;s.output=nullptr;
        if(!GetFileInformationByHandleEx(s.file,FileIdInfo,&s.file_id,sizeof(s.file_id)))return fail(s.last,OwnedJournalError::Metadata,GetLastError());
        FILE_STANDARD_INFO standard{};FILE_ATTRIBUTE_TAG_INFO tag{};
        if(GetFileType(s.file)!=FILE_TYPE_DISK||!GetFileInformationByHandleEx(s.file,FileStandardInfo,&standard,sizeof(standard))||
            !GetFileInformationByHandleEx(s.file,FileAttributeTagInfo,&tag,sizeof(tag))||standard.Directory||standard.DeletePending||
            standard.NumberOfLinks!=1||standard.EndOfFile.QuadPart!=0||(tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))return fail(s.last,OwnedJournalError::Metadata);
        s.ready=append(s,detail::pending_vss_intent_record(ids));return s.ready;
    }catch(...){s.unknown=true;s.last.resources_drained=false;return fail(s.last,OwnedJournalError::Exception);}
#else
    (void)ids;return false;
#endif
}
bool NativeOwnedJournal::record_confirmed_absent(){
#ifdef _WIN32
    auto& s=*impl_->state;
    try{if(!s.ready||s.terminal||!gate(s))return false;s.terminal=true;
        if(!append(s,"CONFIRMED-ABSENT\n"))return false;
        return close_state(s);
    }catch(...){s.unknown=true;s.last.resources_drained=false;return fail(s.last,OwnedJournalError::Exception);}
#else
    return false;
#endif
}
bool NativeOwnedJournal::close(OwnedJournalStatus& status)noexcept{
#ifdef _WIN32
    if(!impl_||!impl_->state)return fail(status,OwnedJournalError::Invalid);
    const auto ok=close_state(*impl_->state);status=impl_->state->last;return ok;
#else
    return fail(status,OwnedJournalError::Unsupported);
#endif
}
}
