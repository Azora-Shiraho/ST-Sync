#include "runtime/copy_detail/tree_resource_stream.hpp"
#include <test_support.hpp>
#include <vector>
using namespace stsync::desktop::snapshot::copy_detail;
STSYNC_TEST(tree_resource_writer_chunks_and_terminal_transcript){
 std::vector<std::string> records;TreeResourceWriter w([&](std::string_view r){records.emplace_back(r);return true;});
 STSYNC_CHECK(w.directory("data"));STSYNC_CHECK(w.file("data/a",3));STSYNC_CHECK(w.bytes(std::string_view("a\0b",3)));STSYNC_CHECK(w.end_file());STSYNC_CHECK(w.finish());
 STSYNC_CHECK_EQ(records.size(),5U);STSYNC_CHECK_EQ(records.back().size(),81U);STSYNC_CHECK_EQ(resource_number(std::string_view(records.back()).substr(1,8)),1U);
 STSYNC_CHECK(!w.finish());STSYNC_CHECK(!w.file("x",0));
}
STSYNC_TEST(tree_resource_writer_all_failed_operations_are_sticky){
 for(int mode=0;mode<4;++mode){TreeResourceWriter w([](std::string_view){return true;});
 if(mode==0)STSYNC_CHECK(!w.directory(""));
 if(mode==1){STSYNC_CHECK(w.file("x",1));STSYNC_CHECK(!w.directory("dir"));}
 if(mode==2){STSYNC_CHECK(w.file("x",1));STSYNC_CHECK(!w.bytes("xx"));}
 if(mode==3){STSYNC_CHECK(w.file("x",1));STSYNC_CHECK(!w.end_file());}
 STSYNC_CHECK(!w.finish());}
}
STSYNC_TEST(tree_resource_writer_backpressure_failure_never_finishes){
 TreeResourceWriter w([](std::string_view){return false;});STSYNC_CHECK(!w.directory("data"));STSYNC_CHECK(!w.finish());
}
