// OPTIONAL native probe: only a newly created temporary directory and one
// private transient file. Never a VSS operation or an existing-user-data test.
// Build separately WITHOUT STSYNC_OWNED_COPY_TEST_BUILD. Do not register in CTest.
#include "native_copy_parent.hpp"
#include "native_private_leaf.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <objbase.h>
#endif
int main(int argc,char** argv) {
    if(argc!=2 || std::string_view(argv[1])!="--temp-only")return 2;
#ifdef _WIN32
    using namespace stsync::desktop::snapshot;
    std::array<wchar_t,32768> temp{};const auto n=GetTempPathW(static_cast<DWORD>(temp.size()),temp.data());
    if(!n || n>=temp.size())return 3;
    GUID id{};if(CoCreateGuid(&id)!=S_OK)return 4;
    std::array<unsigned char,16> bytes{};std::memcpy(bytes.data(),&id,bytes.size());
    std::wstring name=L"stsync-private-copy-";constexpr wchar_t hex[]=L"0123456789abcdef";
    for(const auto b:bytes){name.push_back(hex[b>>4]);name.push_back(hex[b&15]);}
    const auto root=std::filesystem::path(temp.data())/name;
    HANDLE token{};if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return 5;
    DWORD size{};GetTokenInformation(token,TokenUser,nullptr,0,&size);
    if(!size || size>65536){CloseHandle(token);return 6;}
    std::vector<unsigned char> user;
    try {user.resize(size);}catch(...){CloseHandle(token);return 7;}
    const auto got=GetTokenInformation(token,TokenUser,user.data(),size,&size);CloseHandle(token);if(!got)return 8;
    auto sid=reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    EXPLICIT_ACCESSW access{};access.grfAccessPermissions=FILE_ALL_ACCESS;access.grfAccessMode=SET_ACCESS;
    access.grfInheritance=SUB_CONTAINERS_AND_OBJECTS_INHERIT;access.Trustee.TrusteeForm=TRUSTEE_IS_SID;
    access.Trustee.TrusteeType=TRUSTEE_IS_USER;access.Trustee.ptstrName=reinterpret_cast<LPWSTR>(sid);
    PACL acl{};if(SetEntriesInAclW(1,&access,nullptr,&acl)!=ERROR_SUCCESS || !acl)return 9;
    SECURITY_DESCRIPTOR sd{};
    const bool valid=InitializeSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION) &&
        SetSecurityDescriptorOwner(&sd,sid,FALSE) && SetSecurityDescriptorDacl(&sd,TRUE,acl,FALSE) &&
        SetSecurityDescriptorControl(&sd,SE_DACL_PROTECTED,SE_DACL_PROTECTED);
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES),&sd,FALSE};
    const auto created=valid?CreateDirectoryW(root.c_str(),&sa):FALSE;LocalFree(acl);
    if(!created)return 10; // Never remove a directory we did not create.
    std::wcout<<L"owned_fixture="<<root.wstring()<<L'\n';
    CopyParentStatus parent_status;auto parent=NativeCopyParent::open(root,parent_status);
    if(!parent){std::cout<<"parent_error="<<static_cast<int>(parent_status.error)<<" native="<<parent_status.native_error<<'\n';return 11;}
    PrivateLeafStatus status;auto leaf=NativePrivateLeaf::create(*parent,16,status);
    if(!leaf){std::cout<<"leaf_create_error="<<static_cast<int>(status.error)<<" native="<<status.native_error<<'\n';return 12;}
    const std::array<std::byte,3> input{std::byte{1},std::byte{2},std::byte{3}};
    std::array<std::byte,3> output{};std::size_t count{};
    const bool copied=leaf->append(input,status) && leaf->finish(status) && leaf->read_at(0,output,count,status) && count==3 && input==output;
    const bool drained=leaf->discard(status);leaf.reset();
    if(!copied || !drained){std::cout<<"copy_or_cleanup_failed="<<static_cast<int>(status.error)<<'\n';return 13;}
    if(!parent->close(parent_status)){std::cout<<"parent_close_failed="<<parent_status.native_error<<'\n';return 14;}
    parent.reset();
    // No recursive deletion: unexpected remaining files preserve the fixture.
    if(!RemoveDirectoryW(root.c_str())){std::cout<<"fixture_remove_failed="<<GetLastError()<<'\n';return 15;}
    std::cout<<"native_private_leaf_verified=1 source_authority=0 vss_executed=0\n";return 0;
#else
    std::cout<<"unsupported; no filesystem effect\n";return 77;
#endif
}
