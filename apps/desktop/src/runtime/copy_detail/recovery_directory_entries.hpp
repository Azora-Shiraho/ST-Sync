#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace stsync::desktop::snapshot::copy_detail {
struct RecoveryEntry {
    std::u16string name;
    std::array<std::uint8_t,16> id{};
};
// FILE_ID_EXTD_DIR_INFO's documented layout; checked against the SDK in the
// native adapter. This parser does not turn bytes into native authority.
inline bool recovery_entries(std::span<const std::byte> bytes, std::vector<RecoveryEntry>& out) {
    constexpr std::size_t header=88;
    std::size_t offset=0;
    const auto u32=[&](std::size_t p){std::uint32_t n=0;for(unsigned i=0;i<4;++i)n|=std::uint32_t(std::to_integer<unsigned char>(bytes[p+i]))<<(i*8);return n;};
    std::vector<RecoveryEntry> parsed;
    while(true) {
        if(offset>bytes.size()||bytes.size()-offset<header)return false;
        const auto next=u32(offset),attrs=u32(offset+56),length=u32(offset+60),tag=u32(offset+68);
        if(!length||(length%2)||length>510||length>bytes.size()-offset-header)return false;
        if(next&&(next%8||next<header+length||next>bytes.size()-offset))return false;
        RecoveryEntry entry;
        for(std::size_t i=0;i<length;i+=2) {
            const auto p=offset+header+i;
            const auto c=char16_t(std::to_integer<unsigned char>(bytes[p])|(std::uint16_t(std::to_integer<unsigned char>(bytes[p+1]))<<8));
            if(!c||c==u'/'||c==u'\\'||c==u':')return false;
            entry.name+=c;
        }
        // Pseudo entries may be directories but are never opened.
        if(entry.name!=u"."&&entry.name!=u"..") {
            if((attrs&(0x10U|0x400U|0x40U))||tag||entry.name.back()==u' '||entry.name.back()==u'.')return false;
            bool nonzero=false;
            for(std::size_t i=0;i<16;++i){entry.id[i]=std::to_integer<std::uint8_t>(bytes[offset+72+i]);nonzero|=entry.id[i]!=0;}
            if(!nonzero)return false;
            parsed.push_back(std::move(entry));
        }
        if(parsed.size()>4096)return false;
        if(!next){out=std::move(parsed);return true;}
        offset+=next;
    }
}
}
