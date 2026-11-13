#include "bootstrap_tree_input.hpp"
#include <test_support.hpp>
#include <fstream>
#include <stdexcept>
#ifdef __linux__
#include <cstdlib>
#endif
namespace {
using namespace stsync::desktop::test;
namespace fs=std::filesystem;
SourceFixtureBinding tree_binding(){SourceFixtureBinding b;b.device_id="tree-device";b.grant_generation=1;b.granted_at_ms=100;
    auto& p=b.prepare;p.op="prepare";p.job_id="job";p.mapping_id="mapping";p.root_id="root";
    p.envelope.request_id="request";p.envelope.session_id="session";p.envelope.task_id="job";p.envelope.instance_id="instance";
    p.categories={"source","user_data","plugins","other"};p.max_bytes=16*1024*1024;p.max_file_bytes=16*1024*1024;return b;}
#ifdef __linux__
struct TreeFixture{
    fs::path base,root;
    TreeFixture(){auto name=(fs::canonical(fs::temp_directory_path())/"stsync-tree-input-XXXXXX").string();auto p=mkdtemp(name.data());if(!p)throw std::runtime_error("mkdtemp");base=p;root=base/"source";fs::create_directory(root);}
    ~TreeFixture(){std::error_code e;fs::remove_all(base,e);}
    void write(std::string name,std::string bytes){auto p=root/fs::path(std::u8string(name.begin(),name.end()));fs::create_directories(p.parent_path());std::ofstream f(p,std::ios::binary);f<<bytes;if(!f)throw std::runtime_error("write");}
};
STSYNC_TEST(tree_input_preserves_historical_bytes_empty_directories_and_projection){
    TreeFixture f;f.write("a/x",std::string("a\0b",3));f.write("zero","");fs::create_directories(f.root/"empty/nested");
    auto b=tree_binding();SourceReadStatus s;auto input=BootstrapTreeInputForTest::capture(f.root,b,s);STSYNC_CHECK(input!=nullptr);
    STSYNC_CHECK_EQ(input->files().size(),2u);STSYNC_CHECK_EQ(input->directories().size(),3u);STSYNC_CHECK_EQ(input->total_bytes(),3u);
    f.write("a/x","new source contents");STSYNC_CHECK_EQ(input->files()[0].bytes,std::string("a\0b",3));
    STSYNC_CHECK(input->verify_scope(b,s));STSYNC_CHECK(input->materialize_new(f.base/"projected",s));
    STSYNC_CHECK(fs::is_directory(f.base/"projected/empty/nested"));
    STSYNC_CHECK(!input->materialize_new(f.base/"projected",s));
    auto changed=b;changed.grant_generation++;STSYNC_CHECK(!input->verify_scope(changed,s));
    STSYNC_CHECK(input->verify_scope(b,s)); // Immutable fixture, not a revocable session.
}
STSYNC_TEST(tree_input_rejects_links_and_byte_overflow_without_partial_result){
    TreeFixture f;auto b=tree_binding();SourceReadStatus s;f.write("large",std::string(BootstrapTreeInputForTest::maximum_bytes+1,'x'));
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,b,s));STSYNC_CHECK_EQ(s.code,SourceReadError::LimitExceeded);
    fs::remove(f.root/"large");f.write("target","x");fs::create_symlink("target",f.root/"alias");
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,b,s));
}
STSYNC_TEST(tree_input_rejects_aggregate_overflow_and_entry_overflow){
    TreeFixture f;auto b=tree_binding();SourceReadStatus s;f.write("a",std::string(4*1024*1024+1,'a'));f.write("b",std::string(4*1024*1024,'b'));
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,b,s));STSYNC_CHECK_EQ(s.code,SourceReadError::LimitExceeded);
    fs::remove(f.root/"a");fs::remove(f.root/"b");
    for(unsigned i=0;i<BootstrapTreeInputForTest::maximum_entries+1;++i)f.write("f"+std::to_string(i),"");
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,b,s));STSYNC_CHECK_EQ(s.code,SourceReadError::LimitExceeded);
}
STSYNC_TEST(tree_input_rejects_native_read_mutation){
    TreeFixture f;f.write("a","old");auto b=tree_binding();SourceReadStatus s;bool once=false;
    SourceReaderTestHooks h;h.at_boundary=[&](SourceReaderHookPoint p,std::string_view){if(!once&&p==SourceReaderHookPoint::AfterChunkRead){once=true;f.write("a","new longer");}};
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,b,s,h));STSYNC_CHECK(s.code!=SourceReadError::None);
}
STSYNC_TEST(tree_input_empty_tree_and_binding_scope){
    TreeFixture f;auto b=tree_binding();SourceReadStatus s;auto input=BootstrapTreeInputForTest::capture(f.root,b,s);STSYNC_CHECK(input!=nullptr);
    STSYNC_CHECK(input->files().empty());STSYNC_CHECK(input->directories().empty());STSYNC_CHECK(input->materialize_new(f.base/"empty-projection",s));
    auto other=b;other.prepare.source_relative="nested";STSYNC_CHECK(!input->verify_scope(other,s));
    STSYNC_CHECK(!BootstrapTreeInputForTest::capture(f.root,other,s));
}
#endif
}
