#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
namespace stsync::desktop::snapshot {
struct SourceDirectoryIdentity {
    std::wstring volume_guid_root;
    std::uint64_t volume_serial{};
    std::array<std::uint8_t,16> file_id{};
};
inline bool valid_source_directory_identity(const SourceDirectoryIdentity& value) noexcept {
    const auto lower=[](wchar_t c){return c>=L'A'&&c<=L'Z'?static_cast<wchar_t>(c+32):c;};
    constexpr std::wstring_view prefix=L"\\\\?\\Volume{";
    const auto& p=value.volume_guid_root;
    if(p.size()!=prefix.size()+38 || !p.ends_with(L"}\\") || value.volume_serial==0 ||
        std::none_of(value.file_id.begin(),value.file_id.end(),[](std::uint8_t n){return n!=0;}))return false;
    for(std::size_t i=0;i<prefix.size();++i)if(lower(p[i])!=lower(prefix[i]))return false;
    bool nonzero=false;
    for(std::size_t i=0;i<36;++i) {
        const auto c=lower(p[prefix.size()+i]);
        if(i==8||i==13||i==18||i==23){if(c!=L'-')return false;}
        else {if(!((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f')))return false;nonzero|=c!=L'0';}
    }
    return nonzero;
}
inline bool same_source_directory_identity(const SourceDirectoryIdentity& a,const SourceDirectoryIdentity& b) noexcept {
    if(!valid_source_directory_identity(a)||!valid_source_directory_identity(b)||
        a.volume_serial!=b.volume_serial||a.file_id!=b.file_id)return false;
    const auto lower=[](wchar_t c){return c>=L'A'&&c<=L'Z'?static_cast<wchar_t>(c+32):c;};
    return std::equal(a.volume_guid_root.begin(),a.volume_guid_root.end(),b.volume_guid_root.begin(),
        [&](wchar_t x,wchar_t y){return lower(x)==lower(y);});
}
}
