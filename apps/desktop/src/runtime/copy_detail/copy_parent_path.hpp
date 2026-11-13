#pragma once
#include <string>
#include <string_view>
#include <vector>
namespace stsync::desktop::snapshot::copy_detail {
// Lexical filter only. Actual native traversal and ACL checks are mandatory.
inline bool split_copy_parent_path(std::u16string_view p,std::vector<std::u16string>& output) {
    output.clear();
    if(p.size()<4 || p.size()>32760 || !((p[0]>=u'A'&&p[0]<=u'Z')||(p[0]>=u'a'&&p[0]<=u'z')) ||
       p[1]!=u':' || p[2]!=u'\\' || p.back()==u'\\') return false;
    std::vector<std::u16string> names;
    std::size_t start=3;
    while(start<p.size()) {
        auto end=p.find(u'\\',start);if(end==std::u16string_view::npos)end=p.size();
        const auto n=p.substr(start,end-start);
        if(n.empty() || n.size()>255 || n==u"." || n==u".." || n.back()==u' ' || n.back()==u'.' ||
           n.find_first_of(u"/:*?\"<>|")!=std::u16string_view::npos) return false;
        for(const auto c:n)if(c<32)return false;
        names.emplace_back(n);if(names.size()>128)return false;
        start=end+1;
    }
    if(names.empty())return false;
    output=std::move(names);return true;
}
}
