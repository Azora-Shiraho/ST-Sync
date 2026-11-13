#include <set>
#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Source mapper is restricted to the dedicated snapshot helper."
#endif
#include "pinned_source_origin.hpp"
#include "native_copy_parent.hpp"
#include "capture_revocation.hpp"
#include "copy_detail/copy_parent_path.hpp"
#include "copy_detail/snapshot_path.hpp"
#include "copy_detail/snapshot_directory_entries.hpp"
#include "copy_detail/snapshot_file_copy_driver.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <thread>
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
#endif
namespace stsync::desktop::snapshot {
namespace {
bool fail(SnapshotFileStatus& status,SnapshotFileError code,std::uint32_t native=0) noexcept {
    status.error=code;status.native_error=native;return false;
}
#ifdef _WIN32
using CreateFn=NTSTATUS(NTAPI*)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);
static_assert(sizeof(wchar_t)==sizeof(char16_t));
std::atomic_bool origin_used{};
constexpr ULONG nt_open=1,nt_directory=1,nt_sync=0x20,nt_file=0x40,nt_open_reparse=0x200000;
constexpr ULONG dont_reparse=0x1000,case_insensitive=0x40;
std::wstring wide(std::u16string_view text) {
    std::wstring out;out.reserve(text.size());for(const auto c:text)out.push_back(static_cast<wchar_t>(c));return out;
}
std::u16string utf16(std::wstring_view text) {
    std::u16string out;out.reserve(text.size());for(const auto c:text)out.push_back(static_cast<char16_t>(c));return out;
}
struct OpenRequest {
    std::wstring name;UNICODE_STRING unicode{};OBJECT_ATTRIBUTES attributes{};IO_STATUS_BLOCK io{};HANDLE output{};
};
struct DirectoryRequest {alignas(8) std::array<std::byte,65536> bytes{};};
struct ReadRequest {std::array<std::byte,65536> bytes{};DWORD count{};};
struct Handles {
    std::vector<HANDLE> values;
    std::unique_ptr<OpenRequest> opening;
    std::unique_ptr<ReadRequest> reading;
    std::unique_ptr<DirectoryRequest> enumerating;
    bool uncertain{};
    Handles(){values.reserve(256);}
    bool close(SnapshotFileStatus& status) noexcept {
        if(uncertain)return fail(status,SnapshotFileError::Uncertain,ERROR_IO_PENDING);
        bool ok=true;
        for(auto i=values.rbegin();i!=values.rend();++i)if(*i) {
            if(CloseHandle(*i))*i=nullptr;
            else {uncertain=true;return fail(status,SnapshotFileError::Cleanup,GetLastError());}
        }
        return ok;
    }
    HANDLE open(HANDLE parent,std::wstring name,bool directory,ULONG flags,SnapshotFileStatus& status) {
        if(uncertain || values.size()>=256){fail(status,SnapshotFileError::Uncertain,ERROR_BUSY);return nullptr;}
        CreateFn create{};const auto module=GetModuleHandleW(L"ntdll.dll");const auto address=module?GetProcAddress(module,"NtCreateFile"):nullptr;
        static_assert(sizeof(create)==sizeof(address));std::memcpy(&create,&address,sizeof(create));
        if(!create){fail(status,SnapshotFileError::Unsupported,ERROR_NOT_SUPPORTED);return nullptr;}
        opening=std::make_unique<OpenRequest>();auto& q=*opening;q.name=std::move(name);
        if(q.name.size()>32760){fail(status,SnapshotFileError::InvalidArgument);return nullptr;}
        q.unicode.Buffer=q.name.data();q.unicode.Length=static_cast<USHORT>(q.name.size()*sizeof(wchar_t));q.unicode.MaximumLength=q.unicode.Length;
        q.attributes.Length=static_cast<ULONG>(sizeof(q.attributes));q.attributes.RootDirectory=parent;q.attributes.ObjectName=&q.unicode;
        q.attributes.Attributes=flags;q.io.Status=0x103;
        const ACCESS_MASK access=static_cast<ACCESS_MASK>(FILE_READ_ATTRIBUTES|SYNCHRONIZE|(directory?(FILE_LIST_DIRECTORY|FILE_TRAVERSE):FILE_READ_DATA));
        const ULONG share=directory?static_cast<ULONG>(FILE_SHARE_READ|FILE_SHARE_WRITE):static_cast<ULONG>(FILE_SHARE_READ);
        const auto code=create(&q.output,access,&q.attributes,&q.io,nullptr,0,share,nt_open,
            nt_sync|nt_open_reparse|(directory?nt_directory:nt_file),nullptr,0);
        if(code!=0) {
            if(q.output||(static_cast<std::uint32_t>(code)&0xc0000000U)!=0xc0000000U)uncertain=true;
            fail(status,uncertain?SnapshotFileError::Uncertain:SnapshotFileError::Open,static_cast<std::uint32_t>(code));return nullptr;
        }
        if(q.io.Status!=0 || q.io.Information!=1 || !q.output || q.output==INVALID_HANDLE_VALUE) {
            uncertain=true;fail(status,SnapshotFileError::Uncertain,ERROR_IO_PENDING);return nullptr;
        }
        const auto handle=q.output;values.push_back(handle);q.output=nullptr;opening.reset();return handle;
    }
};
struct Sample {
    FILE_ID_INFO id{};FILE_STANDARD_INFO standard{};FILE_BASIC_INFO basic{};FILE_ATTRIBUTE_TAG_INFO tag{};
};
bool equal_id(const FILE_ID_INFO& a,const FILE_ID_INFO& b) {
    return a.VolumeSerialNumber==b.VolumeSerialNumber && std::memcmp(a.FileId.Identifier,b.FileId.Identifier,16)==0;
}
bool stable(const Sample& a,const Sample& b) {
    return equal_id(a.id,b.id) && a.standard.AllocationSize.QuadPart==b.standard.AllocationSize.QuadPart &&
        a.standard.EndOfFile.QuadPart==b.standard.EndOfFile.QuadPart && a.standard.NumberOfLinks==b.standard.NumberOfLinks &&
        a.standard.DeletePending==b.standard.DeletePending && a.standard.Directory==b.standard.Directory &&
        a.basic.CreationTime.QuadPart==b.basic.CreationTime.QuadPart && a.basic.LastWriteTime.QuadPart==b.basic.LastWriteTime.QuadPart &&
        a.basic.ChangeTime.QuadPart==b.basic.ChangeTime.QuadPart && a.basic.FileAttributes==b.basic.FileAttributes &&
        a.tag.FileAttributes==b.tag.FileAttributes;
}
bool sample_once(HANDLE h,bool directory,Sample& s,SnapshotFileStatus& status) {
    if(GetFileType(h)!=FILE_TYPE_DISK || !GetFileInformationByHandleEx(h,FileIdInfo,&s.id,sizeof(s.id)) ||
        !GetFileInformationByHandleEx(h,FileStandardInfo,&s.standard,sizeof(s.standard)) ||
        !GetFileInformationByHandleEx(h,FileBasicInfo,&s.basic,sizeof(s.basic)) ||
        !GetFileInformationByHandleEx(h,FileAttributeTagInfo,&s.tag,sizeof(s.tag)))
        return fail(status,SnapshotFileError::Metadata,GetLastError());
    constexpr DWORD unsupported=FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_ENCRYPTED|0x40000|0x400000;
    if((s.standard.Directory!=FALSE)!=directory || s.standard.DeletePending || s.standard.NumberOfLinks!=1 ||
        s.standard.EndOfFile.QuadPart<0 || s.standard.AllocationSize.QuadPart<0 ||
        (s.tag.FileAttributes&unsupported) || s.basic.FileAttributes!=s.tag.FileAttributes ||
        ((s.tag.FileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0)!=directory)
        return fail(status,SnapshotFileError::Metadata,ERROR_NOT_SUPPORTED);
    if(directory) {
        FILE_CASE_SENSITIVE_INFO info{};
        if(!GetFileInformationByHandleEx(h,FileCaseSensitiveInfo,&info,sizeof(info)) || info.Flags!=0)
            return fail(status,SnapshotFileError::Metadata,ERROR_NOT_SUPPORTED);
    }
    return true;
}
bool sample(HANDLE h,bool directory,Sample& out,SnapshotFileStatus& status) {
    Sample first,second;
    if(!sample_once(h,directory,first,status) || !sample_once(h,directory,second,status))return false;
    if(!stable(first,second))return fail(status,SnapshotFileError::Changed);
    out=second;return true;
}
bool final_path(HANDLE h,DWORD type,std::wstring& path,SnapshotFileStatus& status) {
    std::array<wchar_t,32768> buffer{};
    const auto n=GetFinalPathNameByHandleW(h,buffer.data(),static_cast<DWORD>(buffer.size()),type|FILE_NAME_NORMALIZED);
    if(!n || n>=buffer.size())return fail(status,SnapshotFileError::Mapping,GetLastError());
    path.assign(buffer.data(),n);return true;
}
bool local_ntfs(HANDLE h,SnapshotFileStatus& status) {
    std::array<wchar_t,32> fs{};
    if(!GetVolumeInformationByHandleW(h,nullptr,0,nullptr,nullptr,nullptr,fs.data(),static_cast<DWORD>(fs.size())) ||
        std::wstring_view(fs.data())!=L"NTFS")return fail(status,SnapshotFileError::Metadata,ERROR_NOT_SUPPORTED);
    return true;
}
struct Node {HANDLE handle{};FILE_ID_INFO id{};std::wstring path;};
struct OriginState {
    SnapshotCaptureBudget budget;
    Handles handles;
    std::vector<Node> nodes;
    std::vector<std::u16string> canonical_parts;
    SourceDirectoryIdentity identity;
    std::shared_ptr<const std::atomic_bool> cancelled;
    CaptureRevocation revoke;
    const std::thread::id owner=std::this_thread::get_id();
    bool invalid{},retained{};
    std::uint32_t copies{};std::uint64_t admitted_bytes{};
    OriginState(std::shared_ptr<const std::atomic_bool> stop,std::chrono::steady_clock::time_point deadline,CaptureStillCurrent check)
        :cancelled(std::move(stop)),revoke(*cancelled,deadline,std::move(check)){nodes.reserve(129);}
    bool current(SnapshotFileStatus& status) noexcept {
        if(std::this_thread::get_id()!=owner)return fail(status,SnapshotFileError::Busy);
        try {
            if(invalid || retained || handles.uncertain || revoke.stop_reason()) {invalid=true;return fail(status,SnapshotFileError::Revoked);}
            for(const auto& node:nodes) {
                Sample now;std::wstring path;
                if(!sample(node.handle,true,now,status) || !equal_id(now.id,node.id) ||
                    !final_path(node.handle,VOLUME_NAME_GUID,path,status) || path!=node.path) {
                    invalid=true;return fail(status,SnapshotFileError::Changed,status.native_error);
                }
            }
            if(revoke.stop_reason()){invalid=true;return fail(status,SnapshotFileError::Revoked);}
            return true;
        } catch(...) {invalid=true;return fail(status,SnapshotFileError::Exception);}
    }
    bool retain_node(HANDLE h,SnapshotFileStatus& status) {
        Sample value;std::wstring path;
        if(!sample(h,true,value,status) || !final_path(h,VOLUME_NAME_GUID,path,status))return false;
        if(!nodes.empty() && value.id.VolumeSerialNumber!=nodes.front().id.VolumeSerialNumber)
            return fail(status,SnapshotFileError::VolumeMismatch);
        nodes.push_back({h,value.id,std::move(path)});return current(status);
    }
};
struct FileState {
    Handles handles;
    std::vector<Node> nodes;
    HANDLE file{};Sample file_sample;std::wstring file_path;
    FileState(){nodes.reserve(194);}
};
class MappedFile final {
    OriginState& origin_;
    const BorrowedOwnedSnapshot& view_;
    std::unique_ptr<FileState> state_=std::make_unique<FileState>();
    bool invalid_{},directory_mode_{};
    const HANDLE target_parent_;
    const FILE_ID_INFO target_identity_;
    const std::wstring target_path_;
    bool gate(SnapshotFileStatus& status) noexcept {
        try {
            Sample parent;std::wstring path;
            if(invalid_ || !origin_.current(status) || !view_.current() ||
                !sample(target_parent_,true,parent,status) || !equal_id(parent.id,target_identity_) ||
                !final_path(target_parent_,VOLUME_NAME_GUID,path,status) || path!=target_path_) {
                invalid_=true;origin_.invalid=true;return fail(status,SnapshotFileError::Revoked,status.native_error);
            }
            return true;
        } catch(...) {invalid_=true;origin_.invalid=true;return fail(status,SnapshotFileError::Exception);}
    }
    bool retain_directory(HANDLE h,const std::wstring& expected,SnapshotFileStatus& status) {
        Sample value;std::wstring path;
        if(!sample(h,true,value,status) || !final_path(h,VOLUME_NAME_NT,path,status) || path!=expected ||
            (!state_->nodes.empty() && value.id.VolumeSerialNumber!=state_->nodes.front().id.VolumeSerialNumber))
            return fail(status,SnapshotFileError::Mapping,status.native_error);
        state_->nodes.push_back({h,value.id,std::move(path)});return current(status);
    }
public:
    MappedFile(OriginState& origin,const BorrowedOwnedSnapshot& view,HANDLE parent,
        FILE_ID_INFO identity,std::wstring path):origin_(origin),view_(view),target_parent_(parent),
        target_identity_(identity),target_path_(std::move(path)){}
    ~MappedFile() {
        SnapshotFileStatus ignored;
        if(!close(ignored)){origin_.retained=true;(void)state_.release();}
    }
    bool open(const std::vector<std::u16string>& relative,SnapshotFileStatus& status,bool final_directory=false) {
        directory_mode_=final_directory;
        if(!gate(status))return false;
        if(!copy_detail::ascii_equal(origin_.identity.volume_guid_root,view_.identity().original_volume))
            return fail(status,SnapshotFileError::VolumeMismatch);
        const auto& device=view_.device_object();
        if(!copy_detail::valid_shadow_device(device))return fail(status,SnapshotFileError::Mapping);
        const auto nt_root=device.substr(std::wstring_view(L"\\\\?\\GLOBALROOT").size())+L"\\";
        const auto root=state_->handles.open(nullptr,nt_root,true,case_insensitive|dont_reparse,status);
        if(!root || !local_ntfs(root,status) || !retain_directory(root,nt_root,status))return false;
        auto mapped=nt_root;
        auto parts=origin_.canonical_parts;parts.insert(parts.end(),relative.begin(),relative.end());
        for(std::size_t i=0;i<parts.size();++i) {
            if(!current(status))return false;
            const bool directory=final_directory||i+1<parts.size();
            const auto child=state_->handles.open(state_->handles.values.back(),wide(parts[i]),directory,dont_reparse,status);
            if(!child)return false;
            if(mapped.back()!=L'\\'){mapped+=L'\\';}
            mapped+=wide(parts[i]);
            if(directory) {if(!retain_directory(child,mapped,status))return false;}
            else {
                state_->file=child;state_->file_path=mapped;
                if(!sample(child,false,state_->file_sample,status) ||
                    state_->file_sample.id.VolumeSerialNumber!=state_->nodes.front().id.VolumeSerialNumber)
                    return fail(status,SnapshotFileError::Metadata,status.native_error);
            }
        }
        return current(status);
    }
    bool matches_inventory(const SnapshotTreeEntry& expected,SnapshotFileStatus& status) {
        if(!current(status)||expected.directory!=directory_mode_)return fail(status,SnapshotFileError::Changed);
        Sample actual;
        if(!sample(directory_mode_?state_->handles.values.back():state_->file,directory_mode_,actual,status)||
            actual.id.VolumeSerialNumber!=expected.volume||
            std::memcmp(actual.id.FileId.Identifier,expected.identity.data(),16)!=0||
            static_cast<std::uint64_t>(actual.standard.EndOfFile.QuadPart)!=expected.size)
            return fail(status,SnapshotFileError::Changed);
        return current(status);
    }
    bool list(std::vector<copy_detail::SnapshotDirectoryEntry>& output,SnapshotFileStatus& status) {
        static_assert(offsetof(FILE_ID_EXTD_DIR_INFO,FileName)==88);
        static_assert(offsetof(FILE_ID_EXTD_DIR_INFO,FileId)==72);
        if(!directory_mode_||state_->file||!current(status))return fail(status,SnapshotFileError::InvalidArgument);
        std::vector<copy_detail::SnapshotDirectoryEntry> result;
        const auto ordinal_less=[](const std::u16string& a,const std::u16string& b){
            return CompareStringOrdinal(reinterpret_cast<const wchar_t*>(a.data()),static_cast<int>(a.size()),
                reinterpret_cast<const wchar_t*>(b.data()),static_cast<int>(b.size()),TRUE)==CSTR_LESS_THAN;
        };
        std::set<std::u16string,decltype(ordinal_less)> names(ordinal_less);
        bool restart=true;std::size_t batches=0;std::uint64_t metadata=0;
        while(true) {
            if(!current(status)||++batches>static_cast<std::size_t>(origin_.budget.max_entries)+1)return fail(status,SnapshotFileError::Limit);
            state_->handles.enumerating=std::make_unique<DirectoryRequest>();auto& q=*state_->handles.enumerating;
            const auto kind=restart?FileIdExtdDirectoryRestartInfo:FileIdExtdDirectoryInfo;restart=false;
            if(!GetFileInformationByHandleEx(state_->handles.values.back(),kind,q.bytes.data(),static_cast<DWORD>(q.bytes.size()))) {
                const auto error=GetLastError();
                if(error==ERROR_IO_PENDING){state_->handles.uncertain=true;return fail(status,SnapshotFileError::Uncertain,error);}
                state_->handles.enumerating.reset();
                if(error==ERROR_NO_MORE_FILES&&current(status)){output=std::move(result);return true;}
                return fail(status,SnapshotFileError::Read,error);
            }
            std::vector<copy_detail::SnapshotDirectoryEntry> batch;
            if(!copy_detail::snapshot_directory_entries(q.bytes,batch))return fail(status,SnapshotFileError::Metadata);
            state_->handles.enumerating.reset();
            if(batch.size()>origin_.budget.max_entries-result.size())return fail(status,SnapshotFileError::Limit);
            for(auto& entry:batch) {
                const auto charge=static_cast<std::uint64_t>(entry.name.size())*4+128;
                if(charge>origin_.budget.max_metadata_bytes-metadata)return fail(status,SnapshotFileError::Limit);
                metadata+=charge;
                if(!names.insert(entry.name).second)return fail(status,SnapshotFileError::Changed);
                result.push_back(std::move(entry));
            }
        }
    }
    std::uint64_t volume()const{return state_->nodes.back().id.VolumeSerialNumber;}
    std::uint64_t size() const {return static_cast<std::uint64_t>(state_->file_sample.standard.EndOfFile.QuadPart);}
    bool current(SnapshotFileStatus& status) noexcept {
        try {
            if(!state_ || state_->handles.uncertain || !gate(status))return false;
            for(const auto& node:state_->nodes) {
                Sample now;std::wstring path;
                if(!sample(node.handle,true,now,status) || !equal_id(now.id,node.id) ||
                    !final_path(node.handle,VOLUME_NAME_NT,path,status) || path!=node.path) {
                    invalid_=true;return fail(status,SnapshotFileError::Changed,status.native_error);
                }
            }
            if(state_->file) {
                Sample now;std::wstring path;
                if(!sample(state_->file,false,now,status) || !stable(now,state_->file_sample) ||
                    !final_path(state_->file,VOLUME_NAME_NT,path,status) || path!=state_->file_path) {
                    invalid_=true;return fail(status,SnapshotFileError::Changed,status.native_error);
                }
            }
            return gate(status);
        } catch(...) {invalid_=true;return fail(status,SnapshotFileError::Exception);}
    }
    bool read(std::uint64_t offset,std::span<std::byte> output,std::size_t& count,SnapshotFileStatus& status) {
        if(!current(status) || !state_->file || output.size()>65536 || offset>size())return fail(status,SnapshotFileError::Read);
        state_->handles.reading=std::make_unique<ReadRequest>();auto& request=*state_->handles.reading;
        LARGE_INTEGER position{};position.QuadPart=static_cast<LONGLONG>(offset);
        if(!SetFilePointerEx(state_->file,position,nullptr,FILE_BEGIN))return fail(status,SnapshotFileError::Read,GetLastError());
        const auto ok=ReadFile(state_->file,request.bytes.data(),static_cast<DWORD>(output.size()),&request.count,nullptr);
        if(!ok) {
            const auto native=GetLastError();if(native==ERROR_IO_PENDING)state_->handles.uncertain=true;
            return fail(status,state_->handles.uncertain?SnapshotFileError::Uncertain:SnapshotFileError::Read,native);
        }
        if(request.count>output.size() || request.count>size()-offset || !current(status))return fail(status,SnapshotFileError::Read,status.native_error);
        std::copy_n(request.bytes.begin(),request.count,output.begin());count=request.count;state_->handles.reading.reset();return true;
    }
    bool finish(SnapshotFileStatus& status) {
        std::array<std::byte,1> eof{};std::size_t count{};
        return current(status) && read(size(),eof,count,status) && count==0 && current(status);
    }
    bool close(SnapshotFileStatus& status) noexcept {
        if(!state_)return true;
        const auto drained=state_->handles.close(status);
        if(!drained){origin_.retained=true;invalid_=true;return false;}
        state_.reset();return true;
    }
    bool final_current(SnapshotFileStatus& status) noexcept {return gate(status);}
};
#endif
}
struct PinnedSourceOrigin::Impl {
    bool identity_bound{};
#ifdef _WIN32
    std::unique_ptr<OriginState> state;
    ~Impl(){if(state){SnapshotFileStatus ignored;if(state->retained || !state->handles.close(ignored))(void)state.release();}}
#else
    SourceDirectoryIdentity identity;
#endif
};
PinnedSourceOrigin::PinnedSourceOrigin(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
PinnedSourceOrigin::~PinnedSourceOrigin()=default;
const SourceDirectoryIdentity& PinnedSourceOrigin::identity() const noexcept {
#ifdef _WIN32
    return impl_->state->identity;
#else
    return impl_->identity;
#endif
}
std::unique_ptr<PinnedSourceOrigin> PinnedSourceOrigin::open(const std::filesystem::path& path,
    std::shared_ptr<const std::atomic_bool> cancelled,std::chrono::steady_clock::time_point deadline,
    CaptureStillCurrent check,SnapshotFileStatus& status) {
    status={};
#ifdef _WIN32
    if(!cancelled || !check)return fail(status,SnapshotFileError::InvalidArgument),nullptr;
    if(origin_used.exchange(true))return fail(status,SnapshotFileError::Busy),nullptr;
    try {
        std::vector<std::u16string> parts;
        if(!copy_detail::split_copy_parent_path(utf16(path.native()),parts))return fail(status,SnapshotFileError::InvalidArgument),nullptr;
        auto owner=std::make_unique<Impl>();owner->state=std::make_unique<OriginState>(std::move(cancelled),deadline,std::move(check));
        auto& state=*owner->state;
        if(!state.current(status))return {};
        const auto drive=L"\\??\\"+path.native().substr(0,3);
        const auto root=state.handles.open(nullptr,drive,true,case_insensitive,status);
        if(!root || !local_ntfs(root,status) || !state.retain_node(root,status))return {};
        const auto volume=state.nodes.front().path;
        if(!copy_detail::valid_volume_root(volume) || GetDriveTypeW(volume.c_str())!=DRIVE_FIXED)
            return fail(status,SnapshotFileError::VolumeMismatch),nullptr;
        for(const auto& part:parts) {
            if(!state.current(status))return {};
            const auto h=state.handles.open(state.handles.values.back(),wide(part),true,dont_reparse,status);
            if(!h || !state.retain_node(h,status))return {};
        }
        const auto& actual=state.nodes.back().path;
        if(actual.size()<=volume.size() || !copy_detail::ascii_equal(std::wstring_view(actual).substr(0,volume.size()),volume))
            return fail(status,SnapshotFileError::Mapping),nullptr;
        const auto canonical=u"C:\\"+utf16(std::wstring_view(actual).substr(volume.size()));
        if(!copy_detail::split_copy_parent_path(canonical,state.canonical_parts) || state.canonical_parts.size()!=parts.size())
            return fail(status,SnapshotFileError::Mapping),nullptr;
        state.identity.volume_guid_root=volume;state.identity.volume_serial=state.nodes.back().id.VolumeSerialNumber;
        std::copy_n(state.nodes.back().id.FileId.Identifier,16,state.identity.file_id.begin());
        if(!state.current(status))return {};
        return std::unique_ptr<PinnedSourceOrigin>(new PinnedSourceOrigin(std::move(owner)));
    } catch(...) {fail(status,SnapshotFileError::Exception);return {};}
#else
    (void)path;(void)cancelled;(void)deadline;(void)check;fail(status,SnapshotFileError::Unsupported);return {};
#endif
}
std::unique_ptr<PinnedSourceOrigin> PinnedSourceOrigin::open_bound(const std::filesystem::path& path,
    const SourceDirectoryIdentity& expected,std::shared_ptr<const std::atomic_bool> cancelled,
    std::chrono::steady_clock::time_point deadline,CaptureStillCurrent check,SnapshotFileStatus& status,SnapshotCaptureBudget budget) {
    status={};
    if(!budget.valid()||!valid_source_directory_identity(expected)){fail(status,SnapshotFileError::InvalidArgument);return {};}
    auto origin=open(path,std::move(cancelled),deadline,std::move(check),status);
    if(!origin)return {};
    if(!same_source_directory_identity(origin->identity(),expected)){
        fail(status,SnapshotFileError::Changed);return {};
    }
    origin->impl_->identity_bound=true;
#ifdef _WIN32
    origin->impl_->state->budget=budget;
#endif
    if(!origin->current(status))return {};
    return origin;
}
bool PinnedSourceOrigin::current(SnapshotFileStatus& status) noexcept {
    status={};
#ifdef _WIN32
    return impl_ && impl_->state && impl_->state->current(status);
#else
    return fail(status,SnapshotFileError::Unsupported);
#endif
}
bool PinnedSourceOrigin::close(SnapshotFileStatus& status) noexcept {
    status={};
#ifdef _WIN32
    if(!impl_||!impl_->state)return fail(status,SnapshotFileError::InvalidArgument);
    auto& state=*impl_->state;
    if(std::this_thread::get_id()!=state.owner)return fail(status,SnapshotFileError::Busy);
    state.invalid=true;
    if(state.retained||state.handles.uncertain)return fail(status,SnapshotFileError::Uncertain);
    if(!state.handles.close(status)){state.retained=true;return false;}
    return true;
#else
    return fail(status,SnapshotFileError::Unsupported);
#endif
}
bool PinnedSourceOrigin::allows_private_parent(const NativeCopyParent& parent,SnapshotFileStatus& status) noexcept {
    status={};
#ifdef _WIN32
    try {
        if(!impl_||!impl_->identity_bound||!impl_->state||!impl_->state->current(status))return fail(status,SnapshotFileError::Revoked);
        const auto target=reinterpret_cast<HANDLE>(parent.native_handle());
        Sample value;std::wstring path;
        if(!target||!sample(target,true,value,status)||!final_path(target,VOLUME_NAME_GUID,path,status))return false;
        const auto& source=impl_->state->nodes.back().path;
        const bool prefix=path.size()>=source.size()&&CompareStringOrdinal(source.data(),static_cast<int>(source.size()),
            path.data(),static_cast<int>(source.size()),TRUE)==CSTR_EQUAL;
        if(prefix&&(path.size()==source.size()||path[source.size()]==L'\\'))return fail(status,SnapshotFileError::Target);
        return impl_->state->current(status);
    }catch(...){return fail(status,SnapshotFileError::Exception);}
#else
    (void)parent;return fail(status,SnapshotFileError::Unsupported);
#endif
}
SnapshotTreeInventory PinnedSourceOrigin::enumerate_tree(const BorrowedOwnedSnapshot& view,const NativeCopyParent& parent) {
    SnapshotTreeInventory result;
#ifdef _WIN32
    if(!impl_||!impl_->identity_bound||!impl_->state){fail(result.status,SnapshotFileError::InvalidArgument);return result;}
    auto& state=*impl_->state;
    if(std::this_thread::get_id()!=state.owner){result.resources_drained=false;fail(result.status,SnapshotFileError::Busy);return result;}
    result.resources_drained=!(state.retained||state.handles.uncertain);
    try {
        if(!allows_private_parent(parent,result.status)||!state.current(result.status)||!view.current())return result;
        const auto target=reinterpret_cast<HANDLE>(parent.native_handle());Sample target_sample;std::wstring target_path;
        if(!target||!sample(target,true,target_sample,result.status)||!final_path(target,VOLUME_NAME_GUID,target_path,result.status))return result;
        std::vector<SnapshotTreeEntry> directories(1);
        std::vector<SnapshotTreeEntry> entries;std::uint64_t bytes=0,metadata=0;
        for(std::size_t n=0;n<directories.size();++n) {
            MappedFile directory(state,view,target,target_sample.id,target_path);
            std::vector<copy_detail::SnapshotDirectoryEntry> batch;
            const bool listed=directory.open(directories[n].components,result.status,true)&&
                (n==0||directory.matches_inventory(directories[n],result.status))&&directory.list(batch,result.status);
            const auto volume=listed?directory.volume():0;
            SnapshotFileStatus cleanup;
            if(!directory.close(cleanup)){state.retained=true;result.resources_drained=false;state.invalid=true;result.status=cleanup;return result;}
            if(!listed){state.invalid=true;return result;}
            for(const auto& item:batch) {
                if(entries.size()>=state.budget.max_entries){state.invalid=true;fail(result.status,SnapshotFileError::Limit);return result;}
                auto path=directories[n].components;path.push_back(item.name);
                if(!copy_detail::valid_relative_file(path)){state.invalid=true;fail(result.status,SnapshotFileError::InvalidArgument);return result;}
                std::uint64_t charge=256;
                for(const auto& component:path)charge+=static_cast<std::uint64_t>(component.size())*4+64;
                if(charge>state.budget.max_metadata_bytes-metadata){state.invalid=true;fail(result.status,SnapshotFileError::Limit);return result;}
                metadata+=charge;
                if(!item.directory){
                    if(item.size>state.budget.max_file_bytes||item.size>state.budget.max_bytes-bytes){state.invalid=true;fail(result.status,SnapshotFileError::Limit);return result;}
                    bytes+=item.size;
                }
                SnapshotTreeEntry entry{std::move(path),item.id,volume,item.size,item.directory};
                if(entry.directory)directories.push_back(entry);
                entries.push_back(std::move(entry));
            }
        }
        if(!state.current(result.status)||!view.current()){state.invalid=true;return result;}
        std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.components<b.components;});
        result.entries=std::move(entries);result.completed=true;return result;
    }catch(...) {
        state.invalid=true;state.retained=true;result.resources_drained=false;
        fail(result.status,SnapshotFileError::Exception);return result;
    }
#else
    (void)view;(void)parent;fail(result.status,SnapshotFileError::Unsupported);return result;
#endif
}
SnapshotFileCopyResult PinnedSourceOrigin::copy_file(const BorrowedOwnedSnapshot& view,
    const std::vector<std::u16string>& path,const NativeCopyParent& parent,const SnapshotTreeEntry* expected_inventory) {
    SnapshotFileCopyResult result;
#ifdef _WIN32
    if(!impl_ || !impl_->state) {
        fail(result.status,SnapshotFileError::InvalidArgument);return result;
    }
    auto& state=*impl_->state;
    if(std::this_thread::get_id()!=state.owner){result.resources_drained=false;fail(result.status,SnapshotFileError::Busy);return result;}
    result.resources_drained=!(state.retained || state.handles.uncertain);
    if(!impl_->identity_bound){fail(result.status,SnapshotFileError::InvalidArgument);return result;}
    if(!copy_detail::valid_relative_file(path)||(expected_inventory&&(expected_inventory->directory||expected_inventory->components!=path))){fail(result.status,SnapshotFileError::InvalidArgument);return result;}
    try {
        if(!state.current(result.status)){state.invalid=true;result.resources_drained=!(state.retained || state.handles.uncertain);return result;}
        if(++state.copies>state.budget.max_entries){state.invalid=true;fail(result.status,SnapshotFileError::Limit);return result;}
        const auto target=reinterpret_cast<HANDLE>(parent.native_handle());
        Sample target_sample;std::wstring target_path;
        if(!target || !sample(target,true,target_sample,result.status) ||
            !final_path(target,VOLUME_NAME_GUID,target_path,result.status)) {
            fail(result.status,SnapshotFileError::Target,result.status.native_error);state.invalid=true;return result;
        }
        const auto& source_path=state.nodes.back().path;
        const bool prefix=target_path.size()>=source_path.size() &&
            CompareStringOrdinal(source_path.data(),static_cast<int>(source_path.size()),target_path.data(),
                static_cast<int>(source_path.size()),TRUE)==CSTR_EQUAL;
        if(prefix && (target_path.size()==source_path.size() || target_path[source_path.size()]==L'\\')) {
            fail(result.status,SnapshotFileError::Target);state.invalid=true;return result;
        }
        // The protected target is a verified local NTFS directory. Reserve a
        // bounded temporary-file margin before admitting this one disk leaf.
        // This is only preflight; actual write/flush failures remain authoritative.
        const auto target_disk_path=target_path;
        MappedFile file(state,view,target,target_sample.id,std::move(target_path));
        if(!file.open(path,result.status)||(expected_inventory&&!file.matches_inventory(*expected_inventory,result.status))) {
            SnapshotFileStatus cleanup;result.resources_drained=file.close(cleanup);
            if(!result.resources_drained)state.retained=true;
            state.invalid=true;return result;
        }
        if(file.size()>state.budget.max_file_bytes||file.size()>state.budget.max_bytes-state.admitted_bytes) {
            fail(result.status,SnapshotFileError::Limit);state.invalid=true;
            SnapshotFileStatus cleanup;result.resources_drained=file.close(cleanup);return result;
        }
        ULARGE_INTEGER available{};
        constexpr std::uint64_t disk_margin=64ULL*1024*1024;
        if(!GetDiskFreeSpaceExW(target_disk_path.c_str(),&available,nullptr,nullptr)||
            available.QuadPart<file.size()+disk_margin) {
            fail(result.status,SnapshotFileError::Target);state.invalid=true;
            SnapshotFileStatus cleanup;result.resources_drained=file.close(cleanup);return result;
        }
        state.admitted_bytes+=file.size();
        result=copy_detail::copy_file_resource(file,[&](std::uint64_t maximum,PrivateLeafStatus& status){return NativePrivateLeaf::create(parent,maximum,status);});
        if(!result.content)state.invalid=true;
        if(!result.resources_drained)state.retained=true;
        return result;
    } catch(...) {
        state.invalid=true;
        // Any interrupted mapper scope may have retained native I/O. Never
        // release the snapshot on an exception merely because its stack unwound.
        state.retained=true;result.resources_drained=false;fail(result.status,SnapshotFileError::Exception);return result;
    }
#else
    (void)view;(void)path;(void)parent;(void)expected_inventory;fail(result.status,SnapshotFileError::Unsupported);return result;
#endif
}
}
