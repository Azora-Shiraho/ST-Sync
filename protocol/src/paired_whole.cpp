#include "stsync/protocol/paired_whole.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <set>

#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::protocol {
namespace {
constexpr std::array<std::string_view,8> kNames{"open","roster","scan","page","seal","result_query","result","reject"};
constexpr bool hex(char ch) { return (ch>='0' && ch<='9') || (ch>='a' && ch<='f'); }
bool hash(std::string_view s) { return s.size()==64 && std::all_of(s.begin(),s.end(),hex); }
bool uuid(std::string_view s) {
    if (s.size()!=36 || s=="00000000-0000-0000-0000-000000000000") return false;
    for (std::size_t i=0;i<s.size();++i)
        if ((i==8||i==13||i==18||i==23) ? s[i]!='-' : !hex(s[i])) return false;
    return true;
}
bool token(std::string_view s,std::size_t max=128) {
    return !s.empty() && s.size()<=max && s!="." && s!=".." &&
        std::all_of(s.begin(),s.end(),[](char c) {
            return (c>='0'&&c<='9') || (c>='a'&&c<='z') || (c>='A'&&c<='Z') ||
                c=='-' || c=='_' || c=='.';
        });
}
bool account(std::string_view s) {
    const auto alnum=[](char c){return (c>='0'&&c<='9') || (c>='a'&&c<='z');};
    return !s.empty() && s.size()<=255 && alnum(s.front()) && alnum(s.back()) &&
        std::all_of(s.begin(),s.end(),[&](char c){return alnum(c)||c=='-';});
}
bool sorted_accounts(const std::vector<std::string>& accounts) {
    return accounts.size()<=kPairedWholeRosterLimit &&
        std::adjacent_find(accounts.begin(),accounts.end(),std::greater_equal<>())==accounts.end() &&
        std::all_of(accounts.begin(),accounts.end(),account);
}
bool row_ok(const PairedWholeRow& row) {
    if (!row.path.starts_with("data/") || row.path.size()>kMaxPathBytes ||
        !row.digest.starts_with("sha256:") || !hash(std::string_view(row.digest).substr(7)) ||
        row.size>8ull*1024*1024*1024) return false;
    const auto p=core::normalize_relative_path(row.path,core::PathRules::windows());
    return p.ok() && p.path.value==row.path && p.path.components.size()>=3 && account(p.path.components[1]);
}
bool binding_ok(const PairedWholeBinding& b,bool all) {
    return token(b.pcMapping) && token(b.pcRoot) &&
        (all?(token(b.phoneMapping)&&token(b.phoneRoot)):(b.phoneMapping.empty()&&b.phoneRoot.empty()));
}
bool unique(const JsonValue& value) {
    if (value.is_object()) {
        std::set<std::string_view> names;
        for (const auto& [k,v]:value.as_object())
            if (!names.insert(k).second || !unique(v)) return false;
    } else if (value.is_array()) {
        for (const auto& item:value.as_array()) if (!unique(item)) return false;
    }
    return true;
}

bool valid(const PairedWholeMessage& m) {
    if (static_cast<std::size_t>(m.op)>=kNames.size() || !is_compatible(m.envelope.version) ||
        !uuid(m.id) || !uuid(m.job) || m.id!=m.envelope.task_id || !token(m.envelope.request_id) ||
        !token(m.envelope.session_id) || !m.generation ||
        m.generation>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        !binding_ok(m.binding,m.op!=PairedWholeOp::kOpen && m.op!=PairedWholeOp::kReject))
        return false;
    if (m.op==PairedWholeOp::kOpen || m.op==PairedWholeOp::kRoster) {
        if (!sorted_accounts(m.accounts) || m.accounts.empty()) return false;
    } else if (!m.accounts.empty()) return false;
    if (m.op==PairedWholeOp::kScan || m.op==PairedWholeOp::kPage) {
        if (m.offset>4096 || (!m.snapshot.empty() && !hash(m.snapshot)) ||
            (m.offset && m.snapshot.empty())) return false;
        if (m.op==PairedWholeOp::kPage) {
            if (!hash(m.snapshot) || m.total>4096 || m.held>50'000 || m.offset>m.total ||
                m.entries.size()>kPairedWholeEntriesPage || m.entries.size()>m.total-m.offset ||
                (m.offset<m.total && m.entries.empty())) return false;
            for (std::size_t n=0;n<m.entries.size();++n)
                if (!row_ok(m.entries[n]) || (n && m.entries[n-1].path>=m.entries[n].path)) return false;
        } else if (m.total || m.held || !m.entries.empty()) return false;
    } else if (!m.snapshot.empty() || m.offset || m.total || m.held || !m.entries.empty()) return false;
    if (m.op==PairedWholeOp::kSeal || (m.op==PairedWholeOp::kResult && m.outcome!="missing")) {
        if (!hash(m.pcFinal)||!hash(m.phoneFinal) ||
            (m.outcome!="complete"&&m.outcome!="partial")) return false;
    } else if (!m.pcFinal.empty() || !m.phoneFinal.empty() ||
               (m.op==PairedWholeOp::kResult?m.outcome!="missing":!m.outcome.empty())) return false;
    if (m.op==PairedWholeOp::kReject) return token(m.reason,48);
    return m.reason.empty();
}

JsonValue text(std::string_view s) { return JsonValue::string(std::string(s)); }
JsonValue rows(const std::vector<PairedWholeRow>& items) {
    JsonArray out;
    for (const auto& item:items)
        out.push_back(JsonValue::array({text(item.path),text(item.digest),text(std::to_string(item.size))}));
    return JsonValue::array(std::move(out));
}
JsonValue roster(const std::vector<std::string>& handles) {
    JsonArray out;
    for (const auto& handle:handles) out.push_back(text(handle));
    return JsonValue::array(std::move(out));
}
std::int64_t decimal(const JsonValue* v) {
    if (!v || !v->is_string()) return -1;
    const auto s=v->as_string();
    if (s.empty() || s.size()>19 || (s.size()>1&&s.front()=='0') ||
        !std::all_of(s.begin(),s.end(),[](char ch){return ch>='0'&&ch<='9';})) return -1;
    return json_int64(v,-1);
}
} // namespace

bool paired_whole_response(PairedWholeOp op) {
    return op==PairedWholeOp::kRoster || op==PairedWholeOp::kPage ||
        op==PairedWholeOp::kResult || op==PairedWholeOp::kReject;
}

JsonValue paired_whole_to_json(const PairedWholeMessage& m) {
    if (!valid(m)) return JsonValue::null();
    const auto frame=paired_whole_response(m.op)?MessageType::kTaskResult:MessageType::kTaskStatus;
    auto outer=to_json(m.envelope,frame).as_object();
    JsonObject body{
        {"op",text(kNames[static_cast<std::size_t>(m.op)])}, {"policy",text(kPairedWholePolicy)},
        {"id",text(m.id)}, {"job",text(m.job)}, {"pc_mapping",text(m.binding.pcMapping)},
        {"pc_root",text(m.binding.pcRoot)}
    };
    set_int64(body,"generation",static_cast<std::int64_t>(m.generation));
    const auto optional=[&](const char* field,const std::string& value) {
        if (!value.empty()) body.emplace_back(field,text(value));
    };
    optional("phone_mapping",m.binding.phoneMapping); optional("phone_root",m.binding.phoneRoot);
    optional("snapshot",m.snapshot); optional("pc_final",m.pcFinal); optional("phone_final",m.phoneFinal);
    optional("outcome",m.outcome); optional("reason",m.reason);
    if (m.op==PairedWholeOp::kOpen || m.op==PairedWholeOp::kRoster)
        body.emplace_back("accounts",roster(m.accounts));
    if (m.op==PairedWholeOp::kScan || m.op==PairedWholeOp::kPage)
        set_int64(body,"offset",m.offset);
    if (m.op==PairedWholeOp::kScan && m.includeCache)
        body.emplace_back("include_cache", JsonValue::boolean(true));
    if (m.op==PairedWholeOp::kPage) {
        set_int64(body,"total",m.total);set_int64(body,"held",m.held);
        body.emplace_back("entries",rows(m.entries));
    }
    outer.emplace_back("paired_whole",JsonValue::object(std::move(body)));
    return JsonValue::object(std::move(outer));
}

bool paired_whole_from_json(const JsonValue& outer, MessageType frame, PairedWholeMessage& output) {
    const auto* body=outer.find("paired_whole");
    if (!body || !body->is_object() || body->size()>18 || !unique(outer) ||
        outer.find("paired_sync") || outer.find("bootstrap")) return false;
    const auto get=[&](std::string_view key) {
        const auto* value=body->find(key);
        return value&&value->is_string()?std::string(value->as_string()):std::string{};
    };
    if (get("policy")!=kPairedWholePolicy) return false;
    const auto name=get("op");
    const auto found=std::find(kNames.begin(),kNames.end(),name);
    if (found==kNames.end()) return false;
    PairedWholeMessage m;
    m.op=static_cast<PairedWholeOp>(found-kNames.begin());
    if (frame!=(paired_whole_response(m.op)?MessageType::kTaskResult:MessageType::kTaskStatus) ||
        !from_json(outer,m.envelope)) return false;
    m.id=get("id");m.job=get("job");
    m.binding={get("pc_mapping"),get("pc_root"),get("phone_mapping"),get("phone_root")};
    const auto gen=decimal(body->find("generation"));
    if (gen<=0) return false;
    m.generation=static_cast<std::uint64_t>(gen);
    m.snapshot=get("snapshot");m.pcFinal=get("pc_final");m.phoneFinal=get("phone_final");
    m.outcome=get("outcome");m.reason=get("reason");
    if (m.op==PairedWholeOp::kScan||m.op==PairedWholeOp::kPage) {
        const auto n=decimal(body->find("offset"));
        if (n<0||n>4096) return false;
        m.offset=static_cast<std::uint32_t>(n);
        if (m.op==PairedWholeOp::kScan) {
            if (const auto* ic = body->find("include_cache")) {
                if (!ic->is_bool()) return false;
                m.includeCache = ic->as_bool();
            }
        }
    }
    if (m.op==PairedWholeOp::kOpen||m.op==PairedWholeOp::kRoster) {
        const auto* a=body->find("accounts");
        if (!a||!a->is_array()||a->size()>kPairedWholeRosterLimit)return false;
        for (const auto& v:a->as_array()) {
            if (!v.is_string())return false;
            m.accounts.emplace_back(v.as_string());
        }
    }
    if (m.op==PairedWholeOp::kPage) {
        const auto t=decimal(body->find("total")), h=decimal(body->find("held"));
        const auto* a=body->find("entries");
        if (t<0||t>4096||h<0||h>50'000||!a||!a->is_array()||a->size()>kPairedWholeEntriesPage)return false;
        m.total=static_cast<std::uint32_t>(t);m.held=static_cast<std::uint32_t>(h);
        for (const auto& v:a->as_array()) {
            const auto count=decimal(&v.at(2));
            if (!v.is_array()||v.size()!=3||!v.at(0).is_string()||!v.at(1).is_string()||count<0)return false;
            m.entries.push_back({std::string(v.at(0).as_string()),std::string(v.at(1).as_string()),
                                 static_cast<std::uint64_t>(count)});
        }
    }
    const auto canonical=paired_whole_to_json(m);
    const auto* expected=canonical.find("paired_whole");
    if (!expected||*expected!=*body || write_canonical(canonical).size()>kMaxControlPayload) return false;
    output=std::move(m);
    return true;
}

std::string paired_whole_inventory_id(const PairedWholeBinding& b,bool phone,
    const std::vector<std::string>& handles,const std::vector<PairedWholeRow>& items,std::uint32_t held) {
    if (!binding_ok(b,true) || !sorted_accounts(handles) || items.size()>4096 || held>50'000) return {};
    std::uint64_t total=0;
    for (std::size_t n=0;n<items.size();++n) {
        const auto& row=items[n];
        if (!row_ok(row) || (n && items[n-1].path>=row.path) ||
            row.size>64ull*1024*1024*1024-total) return {};
        const std::string_view suffix=std::string_view(row.path).substr(5);
        const auto handle=suffix.substr(0,suffix.find('/'));
        if (!std::binary_search(handles.begin(),handles.end(),handle)) return {};
        total+=row.size;
    }
    return core::sha256_hex(write_canonical(JsonValue::array({text(kPairedWholePolicy),
        text(b.pcMapping),text(b.pcRoot),text(b.phoneMapping),text(b.phoneRoot),
        JsonValue::boolean(phone),roster(handles),rows(items),JsonValue::integer(held)})));
}

} // namespace stsync::protocol
