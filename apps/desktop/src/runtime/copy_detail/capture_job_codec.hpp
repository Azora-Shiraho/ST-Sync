#pragma once
#include "resource_block_codec.hpp"
#include <filesystem>
#include <cstdint>
namespace stsync::desktop {
struct CaptureJob { std::filesystem::path source, private_parent; };
namespace snapshot::copy_detail {
inline bool job_utf8(std::string_view s) {
    if(s.empty())return false;
    for(std::size_t i=0;i<s.size();) {
        auto c=static_cast<unsigned char>(s[i++]);
        if(!c)return false;
        if(c<128)continue;
        unsigned n=0;std::uint32_t cp=0,minimum=0;
        if(c>=0xc2&&c<=0xdf){n=1;cp=c&31;minimum=0x80;}
        else if(c>=0xe0&&c<=0xef){n=2;cp=c&15;minimum=0x800;}
        else if(c>=0xf0&&c<=0xf4){n=3;cp=c&7;minimum=0x10000;}
        else return false;
        if(n>s.size()-i)return false;
        while(n--){auto d=static_cast<unsigned char>(s[i++]);if((d&0xc0)!=0x80)return false;cp=(cp<<6)|(d&63);}
        if(cp<minimum||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))return false;
    }
    return true;
}
inline std::optional<std::string> encode_capture_job(const CaptureJob& job) {
    try {
        auto a=job.source.u8string(),b=job.private_parent.u8string();
        std::string x(a.begin(),a.end()),y(b.begin(),b.end());
        if(!job_utf8(x)||!job_utf8(y)||x.size()+y.size()+2>resource_block_limit)return {};
        std::string out;out+=static_cast<char>(x.size()>>8);out+=static_cast<char>(x.size()&255);out+=x;out+=y;
        return encode_resource_block(out);
    }catch(...){return {};}
}
inline std::optional<CaptureJob> decode_capture_job(std::string_view hex) {
    try {
        auto bytes=decode_resource_block(hex);if(!bytes||bytes->size()<4)return {};
        auto n=(static_cast<unsigned char>((*bytes)[0])<<8)|static_cast<unsigned char>((*bytes)[1]);
        if(static_cast<std::size_t>(n)>bytes->size()-2)return {};
        auto a=bytes->substr(2,n),b=bytes->substr(2+n);
        if(!job_utf8(a)||!job_utf8(b))return {};
        return CaptureJob{std::filesystem::path(std::u8string(a.begin(),a.end())),std::filesystem::path(std::u8string(b.begin(),b.end()))};
    }catch(...){return {};}
}
}
}
