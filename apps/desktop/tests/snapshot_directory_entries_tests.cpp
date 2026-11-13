#include "runtime/copy_detail/snapshot_directory_entries.hpp"
#include <test_support.hpp>
using namespace stsync::desktop::snapshot::copy_detail;
namespace {
using Bytes=std::vector<std::byte>;
void put(Bytes& b,std::size_t at,std::uint64_t value,unsigned width=4){for(unsigned i=0;i<width;++i)b[at+i]=std::byte((value>>(i*8))&255);}
Bytes record(std::u16string name=u"file",std::uint32_t attrs=0x20,std::uint64_t size=0){
    Bytes b((88+name.size()*2+7)&~std::size_t(7));put(b,40,size,8);put(b,48,size,8);put(b,56,attrs);put(b,60,name.size()*2);b[72]=std::byte{1};
    for(std::size_t i=0;i<name.size();++i)put(b,88+i*2,name[i],2);
    return b;
}
void append(Bytes& a,const Bytes& b){put(a,0,a.size());a.insert(a.end(),b.begin(),b.end());}
bool accepts(const Bytes& b){std::vector<SnapshotDirectoryEntry> out;return snapshot_directory_entries(b,out);}
void rejected(const Bytes& b){std::vector<SnapshotDirectoryEntry> out{{u"untouched",{},false,777}};
    STSYNC_CHECK(!snapshot_directory_entries(b,out));STSYNC_CHECK_EQ(out.size(),1u);STSYNC_CHECK(out[0].name==u"untouched");STSYNC_CHECK_EQ(out[0].size,777u);}
}
STSYNC_TEST(snapshot_entries_files_directories_empty_and_unicode){
    auto b=record(u"empty",0x20,0);append(b,record(u"folder",0x10,0));std::vector<SnapshotDirectoryEntry> out;
    STSYNC_CHECK(snapshot_directory_entries(b,out));STSYNC_CHECK_EQ(out.size(),2u);STSYNC_CHECK(!out[0].directory);STSYNC_CHECK(out[1].directory);
    STSYNC_CHECK_EQ(out[0].size,0u);STSYNC_CHECK(accepts(record(u"\u8d44\u6599-\U0001f31f",0x20,1234)));
    auto large=record(u"large",0x20,0x100000001ULL);STSYNC_CHECK(snapshot_directory_entries(large,out));STSYNC_CHECK_EQ(out[0].size,0x100000001ULL);
}
STSYNC_TEST(snapshot_entries_dot_requires_ordinary_directory_and_id){
    auto b=record(u".",0x10);append(b,record(u"..",0x10));std::vector<SnapshotDirectoryEntry> out;
    STSYNC_CHECK(snapshot_directory_entries(b,out));STSYNC_CHECK(out.empty());rejected(record(u"."));rejected(record(u"..",0x410));
    b=record(u".",0x10);b[72]=std::byte{};rejected(b);
}
STSYNC_TEST(snapshot_entries_reject_special_attributes_sizes_and_ids){
    for(auto attr:{0x40u,0x400u,0x1000u,0x4000u,0x10000u,0x40000u,0x400000u,0x80000000u})rejected(record(u"bad",attr));
    rejected(record(u"negative",0x20,0x8000000000000000ULL));auto b=record();put(b,48,~std::uint64_t{},8);rejected(b);
    b=record();b[72]=std::byte{};rejected(b);b=record();put(b,68,1);rejected(b);
}
STSYNC_TEST(snapshot_entries_reject_malformed_components_and_utf16){
    for(auto name:{u"",u"/",u"a\\b",u"a:b",u"trailing.",u"trailing ",u"?",u"*",u"a|b",u"a<b",u"a>b",u"a\"b",u"CON.txt",u"lpt1",u"nul"})rejected(record(name));
    for(auto name:{std::u16string(1,0xd800),std::u16string(1,0xdc00),std::u16string{0xd800,u'a'},std::u16string{u'a',0,u'b'},std::u16string{u'a',1}})rejected(record(name));
    rejected(record(std::u16string(256,u'a')));
}
STSYNC_TEST(snapshot_entries_reject_offsets_and_partial_publication){
    rejected(Bytes(87));auto b=record();put(b,60,3);rejected(b);b=record();put(b,60,510);rejected(b);
    for(auto next:{8u,89u,0xfffffff8u}){b=record();put(b,0,next);rejected(b);}
    b=record();put(b,0,b.size());rejected(b);b=record();append(b,record(u"bad:ads"));rejected(b);
}
STSYNC_TEST(snapshot_entries_bounded_even_if_all_records_are_dot){
    const auto dot=record(u".",0x10);Bytes b;
    for(unsigned i=0;i<4097;++i){auto d=dot;if(i<4096)put(d,0,d.size());b.insert(b.end(),d.begin(),d.end());}
    rejected(b);
}
