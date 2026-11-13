#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
namespace stsync::desktop::snapshot::copy_detail {
struct SnapshotDirectoryEntry {std::u16string name;std::array<std::uint8_t,16> id{};bool directory{};std::uint64_t size{};};
namespace snapshot_entry_detail {
inline bool component(std::u16string_view name){
    if(name.empty()||name.size()>255)return false;
    for(std::size_t i=0;i<name.size();++i){const auto c=name[i];
        if(c<32||c==127||c==u'/'||c==u'\\'||c==u':'||c==u'<'||c==u'>'||c==u'"'||c==u'|'||c==u'?'||c==u'*')return false;
        if(c>=0xd800&&c<=0xdbff){if(++i>=name.size()||name[i]<0xdc00||name[i]>0xdfff)return false;}
        else if(c>=0xdc00&&c<=0xdfff)return false;
    }
    if(name==u"."||name==u"..")return true;
    if(name.back()==u' '||name.back()==u'.')return false;
    auto stem=name.substr(0,name.find(u'.'));std::u16string upper(stem);
    for(auto& c:upper)if(c>=u'a'&&c<=u'z')c-=u'a'-u'A';
    if(upper==u"CON"||upper==u"PRN"||upper==u"AUX"||upper==u"NUL"||upper==u"CONIN$"||upper==u"CONOUT$")return false;
    if(upper.size()==4&&(upper.starts_with(u"COM")||upper.starts_with(u"LPT"))&&
       ((upper[3]>=u'1'&&upper[3]<=u'9')||upper[3]==u'\u00b9'||upper[3]==u'\u00b2'||upper[3]==u'\u00b3'))return false;
    return true;
}
}
// FILE_ID_EXTD_DIR_INFO layout; native adapter must assert SDK offsets 88/72.
// Parsed identities are not authority: independently qualify opened objects.
// Failure leaves out untouched. Native buffer trailing capacity is ignored.
inline bool snapshot_directory_entries(std::span<const std::byte> bytes,std::vector<SnapshotDirectoryEntry>& out){
    constexpr std::size_t header=88;
    // Ordinary known metadata only: excludes reparse/device/offline/encrypted,
    // virtual, recall-on-open/data-access and unknown attribute bits.
    constexpr std::uint32_t allowed=0x1|0x2|0x4|0x10|0x20|0x80|0x100|0x200|0x800|0x2000|0x8000|0x20000|0x80000|0x100000;
    const auto u32=[&](std::size_t p){std::uint32_t n=0;for(unsigned i=0;i<4;++i)n|=std::uint32_t(std::to_integer<unsigned char>(bytes[p+i]))<<(8*i);return n;};
    const auto u64=[&](std::size_t p){std::uint64_t n=0;for(unsigned i=0;i<8;++i)n|=std::uint64_t(std::to_integer<unsigned char>(bytes[p+i]))<<(8*i);return n;};
    std::vector<SnapshotDirectoryEntry> parsed;std::size_t offset=0,count=0;
    while(true){
        if(++count>4096||offset>bytes.size()||bytes.size()-offset<header)return false;
        const auto next=u32(offset),attrs=u32(offset+56),length=u32(offset+60),tag=u32(offset+68);
        const auto size=u64(offset+40),allocation=u64(offset+48);
        if((size>>63)||(allocation>>63)||(attrs&~allowed)||tag)return false;
        if(!length||length%2||length>510||length>bytes.size()-offset-header)return false;
        if(next&&(next%8||next<header+length||next>bytes.size()-offset))return false;
        SnapshotDirectoryEntry entry;entry.directory=(attrs&0x10)!=0;entry.size=size;bool nonzero=false;
        for(std::size_t i=0;i<16;++i){entry.id[i]=std::to_integer<std::uint8_t>(bytes[offset+72+i]);nonzero|=entry.id[i]!=0;}
        if(!nonzero)return false;
        for(std::size_t i=0;i<length;i+=2){const auto p=offset+header+i;
            entry.name+=char16_t(std::to_integer<unsigned char>(bytes[p])|(std::uint16_t(std::to_integer<unsigned char>(bytes[p+1]))<<8));}
        if(!snapshot_entry_detail::component(entry.name))return false;
        if(entry.name==u"."||entry.name==u".."){if(!entry.directory)return false;}
        else parsed.push_back(std::move(entry));
        if(!next){out=std::move(parsed);return true;}
        offset+=next;
    }
}
}
