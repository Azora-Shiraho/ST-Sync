#include "captured_tree_export.hpp"
#include "helper_capture_channel.hpp"
#include <array>
namespace stsync::desktop::snapshot {
bool export_captured_file(const SnapshotTreeEntry& entry,NativePrivateLeaf& leaf,copy_detail::TreeResourceWriter& writer,const CaptureStillCurrent& current){
    try {
        if(entry.directory||!current||!current()||leaf.size()!=entry.size)return false;
        std::filesystem::path path;for(const auto& c:entry.components)path/=std::filesystem::path(c);
        const auto utf8=path.generic_u8string();const std::string name(utf8.begin(),utf8.end());
        if(!writer.file(name,entry.size))return false;
        std::array<std::byte,16383> bytes{};std::uint64_t offset=0;
        while(offset<entry.size){std::size_t n=0;PrivateLeafStatus status;
            if(!current()||!leaf.read_at(offset,bytes,n,status)||!n||n>entry.size-offset||
                !writer.bytes(std::string_view(reinterpret_cast<const char*>(bytes.data()),n)))return false;
            offset+=n;
        }
        return current()&&writer.end_file()&&current();
    }catch(...){return false;}
}
bool export_captured_tree(SelectedCaptureResult& result,const copy_detail::ResourceEmit& deliver,const CaptureStillCurrent& current){
    try{
        if(!result.complete_tree||!result.completed||!result.resources_drained||!current||!current())return false;
        copy_detail::TreeResourceWriter writer([&](std::string_view record){return current()&&deliver&&deliver(record)&&current();});
        std::size_t file_index=0;std::array<std::byte,16383> bytes{};
        for(const auto& entry:result.tree){
            std::filesystem::path path;for(const auto& c:entry.components)path/=std::filesystem::path(c);
            auto utf8=path.generic_u8string();std::string name(utf8.begin(),utf8.end());
            if(entry.directory){if(!writer.directory(name))return false;continue;}
            if(file_index>=result.files.size())return false;
            auto& file=result.files[file_index++];if(!file.content||file.content->size()!=entry.size||!writer.file(name,entry.size))return false;
            std::uint64_t offset=0;
            while(offset<entry.size){std::size_t n=0;PrivateLeafStatus status;
                if(!current()||!file.content->read_at(offset,bytes,n,status)||!n||n>entry.size-offset||!writer.bytes(std::string_view(reinterpret_cast<const char*>(bytes.data()),n)))return false;
                offset+=n;
            }
            if(!current()||!writer.end_file())return false;
        }
        return file_index==result.files.size()&&current()&&writer.finish()&&current();
    }catch(...){return false;}
}
bool export_captured_tree_to_channel(SelectedCaptureResult& result,HelperCaptureChannel& channel,const CaptureStillCurrent& current){
    return export_captured_tree(result,[&](std::string_view record){return channel.send_resource_block(record);},current);
}
}
