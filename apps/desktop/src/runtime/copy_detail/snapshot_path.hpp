#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
namespace stsync::desktop::snapshot::copy_detail {
inline wchar_t ascii_lower(wchar_t c) {return c>=L'A'&&c<=L'Z'?static_cast<wchar_t>(c+32):c;}
inline bool ascii_equal(std::wstring_view a,std::wstring_view b) {
    return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](wchar_t x,wchar_t y){return ascii_lower(x)==ascii_lower(y);});
}
inline bool valid_volume_root(std::wstring_view p) {
    constexpr std::wstring_view prefix=L"\\\\?\\Volume{";
    if(p.size()!=prefix.size()+38 || !ascii_equal(p.substr(0,prefix.size()),prefix) || !p.ends_with(L"}\\"))return false;
    for(std::size_t i=0;i<36;++i) {
        const auto c=ascii_lower(p[prefix.size()+i]);
        if(i==8||i==13||i==18||i==23){if(c!=L'-')return false;}
        else if(!((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f')))return false;
    }
    return true;
}
inline bool valid_shadow_device(std::wstring_view p) {
    constexpr std::wstring_view prefix=L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    if(p.size()<=prefix.size() || p.size()>prefix.size()+10 || !ascii_equal(p.substr(0,prefix.size()),prefix))return false;
    return std::all_of(p.begin()+static_cast<std::ptrdiff_t>(prefix.size()),p.end(),[](wchar_t c){return c>=L'0'&&c<=L'9';});
}
inline bool valid_relative_file(const std::vector<std::u16string>& parts) {
    if(parts.empty() || parts.size()>64)return false;
    for(const auto& p:parts) {
        if(p.empty() || p.size()>255 || p==u"." || p==u".." || p.back()==u' ' || p.back()==u'.' ||
           p.find_first_of(u"\\/:*?\"<>|")!=std::u16string::npos)return false;
        for(const auto c:p)if(c<32)return false;
    }
    return true;
}
}
