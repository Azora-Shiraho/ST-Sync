#pragma once
#include <optional>
#include <string>
#include <string_view>
namespace stsync::desktop::snapshot::copy_detail {
inline constexpr std::size_t resource_block_limit=16*1024;
inline std::optional<std::string> encode_resource_block(std::string_view bytes){
    if(bytes.size()>resource_block_limit)return {};
    constexpr char hex[]="0123456789abcdef";std::string out;out.reserve(bytes.size()*2);
    for(unsigned char c:bytes){out+=hex[c>>4];out+=hex[c&15];}return out;
}
inline std::optional<std::string> decode_resource_block(std::string_view text){
    if(text.size()>resource_block_limit*2||text.size()%2)return {};
    const auto digit=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;return -1;};
    std::string out;out.reserve(text.size()/2);
    for(std::size_t i=0;i<text.size();i+=2){const auto a=digit(text[i]),b=digit(text[i+1]);if(a<0||b<0)return {};out+=static_cast<char>((a<<4)|b);}return out;
}
}
