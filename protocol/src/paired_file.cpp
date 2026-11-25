#include "stsync/protocol/paired_file.hpp"

#include <algorithm>
#include <array>
#include <set>

namespace stsync::protocol {
namespace {
constexpr std::array<std::string_view,9> ops{"pull","chunk","push","ack","apply","query","group","skip","status"};
bool hex(char c) {return (c>='0'&&c<='9')||(c>='a'&&c<='f');}
bool hash(std::string_view s) {return s.size()==64&&std::all_of(s.begin(),s.end(),hex);}
bool id(std::string_view s) {
    if (s.size()!=36 || s=="00000000-0000-0000-0000-000000000000") return false;
    for (std::size_t i=0;i<s.size();++i) {
        const bool hyphen=i==8||i==13||i==18||i==23;
        if (hyphen?s[i]!='-':!hex(s[i]))return false;
    }
    return true;
}
int val(char c) {
    if(c>='A'&&c<='Z')return c-'A';
    if(c>='a'&&c<='z')return c-'a'+26;
    if(c>='0'&&c<='9')return c-'0'+52;
    if(c=='+')return 62;
    return c=='/'?63:-1;
}
std::optional<std::size_t> decoded(std::string_view s) {
    if(s.empty())return 0;
    if(s.size()%4 || s.size()>kPairedFileChunk/3*4)return {};
    const auto pad=s.ends_with("==")?2u:s.ends_with('=')?1u:0u;
    for(char c:s.substr(0,s.size()-pad))if(val(c)<0)return {};
    if ((pad==1 && (val(s[s.size()-2])&3)) || (pad==2 && (val(s[s.size()-3])&15)))return {};
    return s.size()/4*3-pad;
}
bool unique(const JsonValue& v) {
    if (v.is_object()) {
        std::set<std::string_view> seen;
        for(const auto& [name,value]:v.as_object())if(!seen.insert(name).second||!unique(value))return false;
    } else if(v.is_array()) {
        for(const auto& child:v.as_array())if(!unique(child))return false;
    }
    return true;
}
std::string field(const JsonValue& v,std::string_view key) {
    const auto* r=v.find(key);
    return r&&r->is_string()?std::string(r->as_string()):std::string{};
}
JsonValue text(std::string_view v) {return JsonValue::string(std::string(v));}
bool one_of(std::string_view value,std::initializer_list<std::string_view> items) {
    return std::find(items.begin(),items.end(),value)!=items.end();
}
} // namespace

bool paired_file_response(PairedFileOp op) {
    return op==PairedFileOp::kChunk||op==PairedFileOp::kAck||op==PairedFileOp::kStatus;
}
JsonValue paired_file_to_json(const PairedFileMessage& m) {
    if(static_cast<std::size_t>(m.op)>=ops.size() || !id(m.id)||m.id!=m.envelope.task_id||
        !hash(m.sourceSnapshot)||!m.file.path.starts_with("data/")||!m.file.content)return {};
    auto envelope=m.envelope;
    envelope.task_id=m.file.operation_id;
    const auto base=paired_sync_to_json({envelope,PairedSyncOp::kStage,PairedSyncOp::kDescribe,m.file,
        PairedSyncStatus::kNone,{}});
    const auto* file=base.find("paired_sync");
    if(!file || m.offset>m.file.content->size)return {};
    const bool bytes=m.op==PairedFileOp::kChunk||m.op==PairedFileOp::kPush;
    const bool paging=m.op==PairedFileOp::kPull||m.op==PairedFileOp::kChunk||
        m.op==PairedFileOp::kPush||m.op==PairedFileOp::kAck;
    const auto count=decoded(m.data);
    if(!count || (!bytes&&*count) || *count>m.file.content->size-m.offset ||
        (bytes&&!*count&&m.offset!=m.file.content->size) || (!paging&&m.offset))
        return {};
    if(!m.status.empty()&&!(paired_file_response(m.op)&&one_of(m.status,
        {"staging","staged","applied","missing","held","interrupted"})))return {};
    if(m.op==PairedFileOp::kStatus&&m.status.empty())return {};
    if(m.op==PairedFileOp::kAck&&!one_of(m.status,{"staging","staged","held","interrupted"}))return {};
    if(!m.reason.empty() && (!one_of(m.status,{"held","interrupted","missing"}) || !one_of(m.reason,
        {"scope_changed","content_mismatch","storage_unavailable","quota_exceeded","result_pending",
         "runtime_active","path_rejected","service_busy","cancelled"})))return {};
    if(m.op!=PairedFileOp::kGroup&&!m.dependencies.empty())return {};
    if(m.dependencies.size()>40)return {};
    JsonArray dependencies;
    std::string_view previous;
    for(const auto& row:m.dependencies) {
        if((!previous.empty()&&previous>=row.path)||!row.path.starts_with("data/")||
           row.path.size()>kMaxPathBytes||!row.digest.starts_with("sha256:")||
           !hash(std::string_view(row.digest).substr(7))||row.size>kPairedSyncMaxFileBytes)return {};
        previous=row.path;
        dependencies.push_back(JsonValue::array({text(row.path),text(row.digest),text(std::to_string(row.size))}));
    }
    auto outer=to_json(m.envelope,paired_file_response(m.op)?MessageType::kTaskResult:MessageType::kTaskStatus).as_object();
    JsonObject inner{{"op",text(ops[static_cast<std::size_t>(m.op)])},{"id",text(m.id)},
        {"source_snapshot",text(m.sourceSnapshot)},{"binding",*file}};
    if(paging)set_int64(inner,"offset",static_cast<std::int64_t>(m.offset));
    if(bytes)inner.emplace_back("data",text(m.data));
    if(m.op==PairedFileOp::kGroup)inner.emplace_back("dependencies",JsonValue::array(std::move(dependencies)));
    if(!m.status.empty())inner.emplace_back("status",text(m.status));
    if(!m.reason.empty())inner.emplace_back("reason",text(m.reason));
    outer.emplace_back("paired_file",JsonValue::object(std::move(inner)));
    auto encoded=JsonValue::object(std::move(outer));
    return write_canonical(encoded).size()<=kMaxControlPayload?encoded:JsonValue::null();
}

bool paired_file_from_json(const JsonValue& outer,MessageType frame,PairedFileMessage& output) {
    const auto* inner=outer.find("paired_file");
    if(!inner||!inner->is_object()||inner->size()>8||!unique(outer)||outer.find("paired_sync")||
        outer.find("paired_whole")||outer.find("bootstrap"))return false;
    PairedFileMessage v;
    const auto op=field(*inner,"op");
    const auto i=std::find(ops.begin(),ops.end(),op);
    if(i==ops.end())return false;
    v.op=static_cast<PairedFileOp>(i-ops.begin());
    if(frame!=(paired_file_response(v.op)?MessageType::kTaskResult:MessageType::kTaskStatus)||
       !from_json(outer,v.envelope))return false;
    v.id=field(*inner,"id");v.sourceSnapshot=field(*inner,"source_snapshot");
    v.data=field(*inner,"data");v.status=field(*inner,"status");v.reason=field(*inner,"reason");
    if(auto* off=inner->find("offset")){
        const auto n=json_int64(off,-1);
        if(!off->is_string()||n<0)return false;
        v.offset=static_cast<std::uint64_t>(n);
    }
    const auto* payload=inner->find("binding");
    if(!payload||!payload->is_object())return false;
    auto env=v.envelope;env.task_id=field(*payload,"operation_id");
    auto fake=to_json(env,MessageType::kTaskStatus).as_object();
    fake.emplace_back("paired_sync",*payload);
    PairedSyncMessage original;
    if(!paired_sync_from_json(JsonValue::object(std::move(fake)),MessageType::kTaskStatus,original)||
       original.op!=PairedSyncOp::kStage)return false;
    v.file=std::move(original.binding);
    if(const auto* deps=inner->find("dependencies")) {
        if(!deps->is_array()||deps->size()>40)return false;
        for(const auto& row:deps->as_array()){
            const auto size=json_int64(&row.at(2),-1);
            if(!row.is_array()||row.size()!=3||!row.at(0).is_string()||!row.at(1).is_string()||size<0)return false;
            v.dependencies.push_back({std::string(row.at(0).as_string()),std::string(row.at(1).as_string()),
                static_cast<std::uint64_t>(size)});
        }
    }
    const auto canonical=paired_file_to_json(v);
    const auto* verified=canonical.find("paired_file");
    if(!verified||*verified!=*inner)return false;
    output=std::move(v);
    return true;
}
} // namespace stsync::protocol
