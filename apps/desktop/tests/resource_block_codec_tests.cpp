#include "runtime/copy_detail/resource_block_codec.hpp"
#include <test_support.hpp>
using namespace stsync::desktop::snapshot::copy_detail;
STSYNC_TEST(resource_blocks_binary_roundtrip_and_exact_limit){
    std::string bytes;for(unsigned i=0;i<256;++i)bytes+=static_cast<char>(i);
    auto encoded=encode_resource_block(bytes);STSYNC_CHECK(encoded.has_value());auto decoded=decode_resource_block(*encoded);STSYNC_CHECK(decoded&&*decoded==bytes);
    bytes.assign(resource_block_limit,'\0');encoded=encode_resource_block(bytes);STSYNC_CHECK(encoded.has_value());STSYNC_CHECK_EQ(encoded->size(),resource_block_limit*2);
    decoded=decode_resource_block(*encoded);STSYNC_CHECK(decoded&&*decoded==bytes);
    STSYNC_CHECK(encode_resource_block("").has_value());STSYNC_CHECK(decode_resource_block("").has_value());
}
STSYNC_TEST(resource_blocks_reject_noncanonical_and_over_limit){
    for(auto text:{"0","AA","0g","-1","00 0","0\n","\\0","\"}"})STSYNC_CHECK(!decode_resource_block(text));
    STSYNC_CHECK(!encode_resource_block(std::string(resource_block_limit+1,'x')));
    STSYNC_CHECK(!decode_resource_block(std::string(resource_block_limit*2+2,'0')));
}
