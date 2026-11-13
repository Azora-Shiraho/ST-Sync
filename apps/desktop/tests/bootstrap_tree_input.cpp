#include "bootstrap_tree_input.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <set>
namespace stsync::desktop::test {
namespace {
bool fail(SourceReadStatus& s,SourceReadError e,std::string why){s={e,std::move(why)};return false;}
std::string key(const SourceFixtureBinding& b){auto p=b.prepare;std::sort(p.categories.begin(),p.categories.end());return protocol::write_canonical(protocol::bootstrap_to_json(p));}
bool safe(const std::string& path){
    if(path.empty()||path.front()=='/'||path.find('\\')!=path.npos||path.find(':')!=path.npos||path.find('\0')!=path.npos)return false;
    std::size_t start=0;while(start<path.size()){auto end=path.find('/',start);auto part=path.substr(start,end==path.npos?end:end-start);
        if(part.empty()||part=="."||part=="..")return false;
        if(end==path.npos)return true;
        start=end+1;}return false;
}
}
std::unique_ptr<BootstrapTreeInputForTest> BootstrapTreeInputForTest::capture(const std::filesystem::path& root,
        const SourceFixtureBinding& binding,SourceReadStatus& status,SourceReaderTestHooks hooks){
    status={};
    try{
        auto source=BootstrapSourceSessionForTest::open(root,binding,status,{128,maximum_entries,64*1024},std::move(hooks));
        if(!source)return {};
        auto result=std::unique_ptr<BootstrapTreeInputForTest>(new BootstrapTreeInputForTest);result->binding_=binding;
        BootstrapSourceEntry entry;std::array<std::byte,64*1024> buffer{};
        while(source->next(binding,entry,status)){
            if(result->files_.size()+result->directories_.size()>=maximum_entries){fail(status,SourceReadError::LimitExceeded,"Tree entry limit exceeded");return {};}
            std::string path(entry.relative_path());
            if(!safe(path)){fail(status,SourceReadError::InvalidArgument,"Nonportable fixture path");return {};}
            if(entry.kind()==SourceEntryKind::Directory){result->directories_.push_back(std::move(path));continue;}
            if(entry.identity().size>maximum_bytes-result->total_){fail(status,SourceReadError::LimitExceeded,"Tree byte limit exceeded");return {};}
            auto stream=source->open_file(binding,entry,status);if(!stream)return {};
            File file{std::move(path),{}, {}};
            for(;;){auto n=stream->read(binding,buffer,status);if(status.code!=SourceReadError::None)return {};if(!n)break;
                if(n>maximum_bytes-result->total_){fail(status,SourceReadError::LimitExceeded,"Tree byte limit exceeded");return {};}
                file.bytes.append(reinterpret_cast<const char*>(buffer.data()),n);result->total_+=n;}
            auto observed=stream->finish(binding,status);if(!observed)return {};
            if(observed->relative_path!=file.relative_path||observed->bytes!=file.bytes.size()){
                fail(status,SourceReadError::Changed,"Tree file observation mismatch");return {};}
            file.digest=observed->digest;result->files_.push_back(std::move(file));
        }
        if(status.code!=SourceReadError::None)return {};
        std::sort(result->directories_.begin(),result->directories_.end());
        std::sort(result->files_.begin(),result->files_.end(),[](const auto& a,const auto& b){return a.relative_path<b.relative_path;});
        if(!result->verify_scope(binding,status))return {};
        return result;
    }catch(const std::exception&){fail(status,SourceReadError::Io,"Tree input capture failed");return {};}
}
bool BootstrapTreeInputForTest::verify_scope(const SourceFixtureBinding& b,SourceReadStatus& status)const{
    status={};try{
        if(b.device_id!=binding_.device_id||b.grant_generation!=binding_.grant_generation||b.granted_at_ms!=binding_.granted_at_ms||key(b)!=key(binding_))
            return fail(status,SourceReadError::Changed,"Tree fixture binding mismatch");
        if(files_.size()+directories_.size()>maximum_entries||total_>maximum_bytes)return fail(status,SourceReadError::LimitExceeded,"Tree limits exceeded");
        std::set<std::string> names,dirs(directories_.begin(),directories_.end());std::uint64_t total=0;
        auto check=[&](const std::string& p){if(!safe(p)||!names.insert(p).second)return false;auto slash=p.rfind('/');return slash==p.npos||dirs.contains(p.substr(0,slash));};
        for(const auto& d:directories_)if(!check(d))return fail(status,SourceReadError::Changed,"Invalid directory inventory");
        for(const auto& f:files_){
            if(!check(f.relative_path)||f.bytes.size()>maximum_bytes-total||f.digest!="sha256:"+core::sha256_hex(f.bytes)) {
                return fail(status,SourceReadError::Changed,"Invalid saved file inventory");
            }
            total+=f.bytes.size();
        }
        return total==total_||fail(status,SourceReadError::Changed,"Tree total mismatch");
    }catch(...){return fail(status,SourceReadError::Io,"Tree verification failed");}
}
bool BootstrapTreeInputForTest::materialize_new(const std::filesystem::path& destination,SourceReadStatus& status)const{
    if(!verify_scope(binding_,status))return false;
    try{
        if(!destination.is_absolute()||destination.filename().empty()||destination.lexically_normal()!=destination||
            std::filesystem::canonical(destination.parent_path())!=destination.parent_path())return fail(status,SourceReadError::InvalidArgument,"Projection requires a canonical existing parent");
        if(!std::filesystem::create_directory(destination))return fail(status,SourceReadError::InvalidArgument,"Projection destination already exists");
        for(const auto& d:directories_)if(!std::filesystem::create_directory(destination/std::filesystem::path(std::u8string(d.begin(),d.end()))))return fail(status,SourceReadError::Io,"Projection directory collision");
        for(const auto& f:files_){std::ofstream out(destination/std::filesystem::path(std::u8string(f.relative_path.begin(),f.relative_path.end())),std::ios::binary|std::ios::out);
            out.write(f.bytes.data(),static_cast<std::streamsize>(f.bytes.size()));out.close();if(!out)return fail(status,SourceReadError::Io,"Projection write failed");}
        // Re-read only the new projection, NEVER the original source. Confirm
        // exhaustive inventory including empty directories and historical bytes.
        auto projected=capture(destination,binding_,status);if(!projected)return false;
        if(projected->directories_!=directories_||projected->files_.size()!=files_.size()||projected->total_!=total_)
            return fail(status,SourceReadError::Changed,"Projection inventory mismatch");
        for(std::size_t i=0;i<files_.size();++i){const auto& a=files_[i];const auto& b=projected->files_[i];
            if(a.relative_path!=b.relative_path||a.bytes!=b.bytes||a.digest!=b.digest)return fail(status,SourceReadError::Changed,"Projection byte mismatch");}
        return true;
    }catch(...){return fail(status,SourceReadError::Io,"Projection failed; discard incomplete fixture output");}
}
}
