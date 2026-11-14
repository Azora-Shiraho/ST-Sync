#pragma once
#include "resource_block_codec.hpp"
#include <filesystem>
#include <cstdint>
#include <utility>
#include "runtime/snapshot_capture_budget.hpp"
namespace stsync::desktop {
struct CaptureJob { std::filesystem::path source, private_parent; snapshot::SnapshotCaptureBudget budget{}; };
// Call after controller canonical/overlap checks; native open still validates
// every component, reparse status, directory identity and private ACL.
inline CaptureJob make_native_capture_job(std::filesystem::path source, std::filesystem::path parent,
                                          snapshot::SnapshotCaptureBudget budget = {}) {
    source.make_preferred();parent.make_preferred();
    return {std::move(source),std::move(parent),budget};
}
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
        if(!job.budget.valid()||!job_utf8(x)||!job_utf8(y)||x.size()+y.size()+39>resource_block_limit)return {};
        std::string out="STCJ2";
        const auto append=[&](std::uint64_t value){for(int shift=56;shift>=0;shift-=8)out+=static_cast<char>((value>>shift)&255);};
        append(job.budget.max_bytes);append(job.budget.max_file_bytes);
        append(job.budget.max_entries);append(job.budget.max_metadata_bytes);
        out+=static_cast<char>(x.size()>>8);out+=static_cast<char>(x.size()&255);out+=x;out+=y;
        return encode_resource_block(out);
    }catch(...){return {};}
}
inline std::optional<CaptureJob> decode_capture_job(std::string_view hex) {
    try {
        auto bytes=decode_resource_block(hex);if(!bytes||bytes->size()<41||bytes->substr(0,5)!="STCJ2")return {};
        std::size_t at=5;
        const auto read=[&](){std::uint64_t value=0;for(unsigned i=0;i<8;++i)value=(value<<8)|static_cast<unsigned char>((*bytes)[at++]);return value;};
        SnapshotCaptureBudget budget;budget.max_bytes=read();budget.max_file_bytes=read();
        const auto entries=read();if(entries>100000)return {};budget.max_entries=static_cast<std::uint32_t>(entries);budget.max_metadata_bytes=read();
        if(!budget.valid())return {};
        auto n=(static_cast<unsigned char>((*bytes)[at])<<8)|static_cast<unsigned char>((*bytes)[at+1]);at+=2;
        if(static_cast<std::size_t>(n)>bytes->size()-at)return {};
        auto a=bytes->substr(at,n),b=bytes->substr(at+n);
        if(!job_utf8(a)||!job_utf8(b))return {};
        return CaptureJob{std::filesystem::path(std::u8string(a.begin(),a.end())),std::filesystem::path(std::u8string(b.begin(),b.end())),budget};
    }catch(...){return {};}
}
}
}
