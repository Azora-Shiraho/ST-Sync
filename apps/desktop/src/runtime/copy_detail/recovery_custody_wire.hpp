#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
namespace stsync::desktop::snapshot::copy_detail {
// Wire data only. Parsing NEVER creates native custody or source authority.
struct RecoveryCustodyWire {
    std::uint64_t directory{},lock{},volume{};
    std::array<std::uint8_t,16> directory_id{},lock_id{};
};
inline bool valid_recovery_custody(const RecoveryCustodyWire& w) {
    if(!w.directory||!w.lock||w.directory==w.lock||w.directory>std::numeric_limits<std::uintptr_t>::max()/2||
        w.lock>std::numeric_limits<std::uintptr_t>::max()/2||!w.volume)return false;
    bool dir=false,lock=false;
    for(auto b:w.directory_id)dir|=b!=0;
    for(auto b:w.lock_id)lock|=b!=0;
    return dir&&lock&&w.directory_id!=w.lock_id;
}
inline std::string recovery_custody_token(const RecoveryCustodyWire& w) {
    if(!valid_recovery_custody(w))return {};
    constexpr char hex[]="0123456789abcdef";std::string s;
    for(auto n:{w.directory,w.lock,w.volume}){for(int shift=60;shift>=0;shift-=4)s+=hex[(n>>shift)&15];s+=':';}
    for(const auto* id:{&w.directory_id,&w.lock_id}){for(auto b:*id){s+=hex[b>>4];s+=hex[b&15];}s+=':';}
    s.pop_back();return s;
}
inline std::optional<RecoveryCustodyWire> parse_recovery_custody(std::string_view s) {
    if(s.size()!=116||s[16]!=':'||s[33]!=':'||s[50]!=':'||s[83]!=':')return {};
    const auto nibble=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;return -1;};
    RecoveryCustodyWire w;std::size_t p=0;
    for(auto* n:{&w.directory,&w.lock,&w.volume}){for(int i=0;i<16;++i){const auto d=nibble(s[p++]);if(d<0)return {};*n=(*n<<4)|static_cast<std::uint64_t>(d);}++p;}
    for(auto* id:{&w.directory_id,&w.lock_id}){for(auto& b:*id){const auto a=nibble(s[p++]),c=nibble(s[p++]);if(a<0||c<0)return {};b=static_cast<std::uint8_t>((a<<4)|c);}++p;}
    if(!valid_recovery_custody(w))return {};
    return w;
}
}
