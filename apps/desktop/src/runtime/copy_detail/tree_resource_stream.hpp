#pragma once
#include "stsync/core/sha256.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <cstdint>
namespace stsync::desktop::snapshot::copy_detail {
// Resource records only, never source/publication authority. The channel binds
// these to its actual owned child and job; this codec alone authenticates nothing.
using ResourceEmit=std::function<bool(std::string_view)>;
inline std::string resource_number(std::uint64_t n){std::string s(8,'\0');for(int i=7;i>=0;--i){s[i]=static_cast<char>(n&255);n>>=8;}return s;}
inline std::uint64_t resource_number(std::string_view s){std::uint64_t n=0;for(char c:s)n=(n<<8)|static_cast<unsigned char>(c);return n;}
class TreeResourceWriter final {
    ResourceEmit emit_;core::Sha256 transcript_,file_;std::uint64_t files_=0,bytes_=0,remaining_=0;bool open_=false,failed_=false,ended_=false;
    bool send(std::string record){if(failed_||ended_||record.size()>16384||!emit_||!emit_(record)){failed_=true;return false;}auto length=resource_number(record.size());transcript_.update(length.data(),length.size());transcript_.update(record.data(),record.size());return true;}
public:
    explicit TreeResourceWriter(ResourceEmit deliver):emit_(std::move(deliver)){}
    bool directory(std::string_view path){if(open_||path.empty())return failed_=true,false;return send("D"+std::string(path));}
    bool file(std::string_view path,std::uint64_t size){if(open_||path.empty()||!send("F"+resource_number(size)+std::string(path)))return failed_=true,false;file_=core::Sha256{};remaining_=size;open_=true;return true;}
    bool bytes(std::string_view bytes){if(!open_||bytes.empty()||bytes.size()>remaining_||bytes.size()>16383)return failed_=true,false;if(!send("B"+std::string(bytes)))return false;file_.update(bytes.data(),bytes.size());remaining_-=bytes.size();bytes_+=bytes.size();return true;}
    bool end_file(){if(!open_||remaining_)return failed_=true,false;if(!send("E"+core::to_lower_hex(file_.finish())))return false;open_=false;++files_;return true;}
    bool finish(){if(open_||failed_||ended_)return false;auto record="T"+resource_number(files_)+resource_number(bytes_)+core::to_lower_hex(transcript_.finish());ended_=true;return emit_&&emit_(record);}
};
}
