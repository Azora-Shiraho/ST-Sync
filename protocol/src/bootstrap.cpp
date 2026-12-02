#include "stsync/protocol/bootstrap.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::protocol {
namespace {
bool fail(std::string* error, const char* reason) { if (error) *error = reason; return false; }
bool token(std::string_view s) {
    return !s.empty() && s.size() <= 128 && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
bool digest(std::string_view s) {
    return s.size() == 71 && s.substr(0, 7) == "sha256:" &&
        std::all_of(s.begin() + 7, s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool category(std::string_view s) { return s == "source" || s == "user_data" || s == "plugins" || s == "other"; }
bool path(std::string_view s, bool allow_empty = false, std::uint32_t version = 1) {
    if (s.empty()) return allow_empty;
    if (s.size() > kMaxPathBytes || s.find('\\') != std::string_view::npos) return false;
    const auto result = core::normalize_relative_path(s, core::PathRules::windows());
    if(!result.ok() || result.path.value != s)return false;
    if(version==1)return !core::is_excluded(s,core::default_exclusion_rules());
    if(version!=2)return false;
    std::size_t start=0;
    while(start<s.size()){auto end=s.find('/',start);auto component=s.substr(start,end==s.npos?end:end-start);
        auto folded=core::fold_for_comparison(component,core::PathRules::windows());
        if(folded==".stsync"||folded=="_sync-report")return false;
        if(end==s.npos)break;
        start=end+1;
    }
    return true;
}
bool entry_valid(const BootstrapEntry& e,std::uint32_t version=1) {
    if((version!=1&&version!=2)||e.entry_id>kBootstrapMaxInteger||!path(e.path,false,version)||!category(e.category))return false;
    if(version==2&&e.kind=="directory")return e.size_bytes==0&&e.object_id.empty()&&e.digest.empty();
    return e.kind=="file"&&e.size_bytes<=kBootstrapMaxInteger&&token(e.object_id)&&digest(e.digest);
}
bool same_snapshot(const BootstrapMessage& a, const BootstrapMessage& b) {
    return a.version==b.version && a.tree_policy==b.tree_policy && a.job_id == b.job_id && a.mapping_id == b.mapping_id && a.root_id == b.root_id && a.snapshot_id == b.snapshot_id;
}
void str(JsonObject& o, const char* key, const std::string& value) { o.emplace_back(key, JsonValue::string(value)); }
void num(JsonObject& o, const char* key, std::uint64_t value) { str(o, key, std::to_string(value)); }
bool string_field(const JsonValue& o, const char* key, std::string& out) {
    const auto* v = o.find(key); if (!v || !v->is_string()) return false; out = v->as_string(); return true;
}
bool number_field(const JsonValue& o, const char* key, std::uint64_t& out) {
    std::string s; if (!string_field(o, key, s) || s.empty() || s.size() > 19 || (s.size() > 1 && s[0] == '0') ||
        !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    const auto parsed = std::from_chars(s.data(), s.data() + s.size(), out);
    return parsed.ec == std::errc{} && parsed.ptr == s.data() + s.size() && out <= kBootstrapMaxInteger;
}
bool read_entry(const JsonValue& value,BootstrapEntry& e,std::uint32_t version) {
    if(!value.is_object()||!number_field(value,"entry_id",e.entry_id)||!string_field(value,"path",e.path)||!string_field(value,"category",e.category))return false;
    if(version==2&&!string_field(value,"kind",e.kind))return false;
    if(version==2&&e.kind=="directory")return value.size()==4&&entry_valid(e,version);
    return value.size()==(version==2?7U:6U)&&string_field(value,"object_id",e.object_id)&&number_field(value,"size_bytes",e.size_bytes)&&string_field(value,"digest",e.digest)&&entry_valid(e,version);
}
bool file_op(std::string_view op) { return op == "file_request" || op == "file_end" || op == "file_ack" || op == "file_verified"; }
std::string finished(core::Sha256 hash) { return "sha256:" + core::to_lower_hex(hash.finish()); }
}  // namespace

bool bootstrap_negotiated(const CapabilitySet& local, const CapabilitySet& peer,std::uint32_t version) {
    if(version!=1&&version!=2)return false;
    const auto capability=version==2?kBootstrapCapabilityV2:kBootstrapCapability;
    return local.has(capability)&&peer.has(capability);
}
MessageType bootstrap_frame_type(std::string_view op) {
    if (op == "prepare" || op == "resume") return MessageType::kTaskSubmit;
    if (op == "ready" || op == "complete" || op == "file_verified") return MessageType::kTaskResult;
    if (op == "page_request") return MessageType::kManifestRequest;
    if (op == "page") return MessageType::kManifestResponse;
    if (op == "file_request") return MessageType::kFileRequest;
    if (op == "file_end") return MessageType::kFileEnd;
    if (op == "file_ack" || op == "finish" || op == "progress") return MessageType::kTaskStatus;
    if (op == "cancel") return MessageType::kTaskCancel;
    if (op == "error") return MessageType::kError;
    return MessageType::kInvalid;
}
bool validate_bootstrap_browser_state(const JsonValue& value, std::string_view job) {
    if(value.is_null())return true;
    if(!value.is_object()||value.size()!=2)return false;
    const auto* binding=value.find("binding");const auto* hash=value.find("sha256");
    if(!binding||!binding->is_object()||binding->size()!=7||!hash||!hash->is_string()||!digest(hash->as_string()))return false;
    for(const auto* key:{"bootId","job","user","chatId","instance","document","nonce"}) {
        const auto* item=binding->find(key);
        if(!item||!item->is_string()||item->as_string().empty()||item->as_string().size()>4096||
           std::any_of(item->as_string().begin(),item->as_string().end(),[](unsigned char c){return c<32||c==127;}))return false;
    }
    return binding->find("job")->as_string()==job;
}
bool validate_bootstrap(const BootstrapMessage& m, std::string* error) {
    if((m.version!=2&&!m.browser_state.is_null())||!validate_bootstrap_browser_state(m.browser_state,m.job_id))return fail(error,"invalid browser state source binding");
    if ((m.version!=1&&m.version!=2)||(m.version==1?!m.tree_policy.empty():m.tree_policy!=kBootstrapTreePolicyV2))return fail(error,"unsupported bootstrap version or tree policy");
    if (bootstrap_frame_type(m.op) == MessageType::kInvalid || !is_compatible(m.envelope.version) ||
        !token(m.envelope.request_id) || !token(m.envelope.session_id) || m.envelope.task_id != m.job_id ||
        !token(m.job_id) || !token(m.mapping_id) || !token(m.root_id) ||
        (m.op == "prepare" ? !m.snapshot_id.empty() :
         ((m.op == "cancel" || m.op == "error") && m.snapshot_id.empty() ? false : !token(m.snapshot_id)))) return fail(error, "invalid bootstrap identity or operation");
    if (m.op == "prepare" || m.op == "resume") {
        const std::set<std::string> unique(m.categories.begin(), m.categories.end());
        if (!path(m.source_relative, true,m.version) || unique.size() != m.categories.size() || !unique.contains("source") ||
            unique.size() > 4 || !std::all_of(unique.begin(), unique.end(), category) ||
            !m.max_bytes || !m.max_file_bytes || m.max_file_bytes > m.max_bytes || m.max_bytes > kBootstrapMaxInteger)
            return fail(error, "invalid bootstrap selection or budget");
    } else if (m.op == "ready" || m.op == "complete" || m.op == "finish") {
        if (!digest(m.scope_digest) || !digest(m.index_digest) || (m.version==1?!m.total_files:(!m.total_entries||m.total_entries>kBootstrapMaxInteger||m.total_directories>m.total_entries||m.total_files!=m.total_entries-m.total_directories)) ||
            m.total_files > kBootstrapMaxInteger || m.total_bytes > kBootstrapMaxInteger) return fail(error, "invalid bootstrap summary");
    } else if (m.op == "page") {
        if (m.sequence > kBootstrapMaxInteger || m.entries.empty() || m.entries.size() > kBootstrapPageEntries ||
            !std::all_of(m.entries.begin(), m.entries.end(),[&](const auto& e){return entry_valid(e,m.version);})) return fail(error, "invalid bootstrap page");
    } else if (m.op == "page_request") {
        if (m.sequence > kBootstrapMaxInteger) return fail(error, "invalid page cursor");
    } else if (file_op(m.op)) {
        if (!entry_valid(m.entry,m.version) || m.entry.kind!="file" || !m.stream_id || m.stream_id > 4096 || m.transferred_bytes > m.entry.size_bytes ||
            (m.op == "file_verified" && m.transferred_bytes != m.entry.size_bytes)) return fail(error, "invalid bootstrap file binding");
    }
    return true;
}
JsonValue bootstrap_entry_json(const BootstrapEntry& e,std::uint32_t version) {
    JsonObject o;num(o,"entry_id",e.entry_id);str(o,"path",e.path);str(o,"category",e.category);
    if(version==2)str(o,"kind",e.kind);
    if(version!=2||e.kind!="directory"){str(o,"object_id",e.object_id);num(o,"size_bytes",e.size_bytes);str(o,"digest",e.digest);}
    return JsonValue::object(std::move(o));
}
std::string bootstrap_index_line(const BootstrapEntry& e,std::uint32_t version){return write_canonical(bootstrap_entry_json(e,version))+"\n";}
std::string bootstrap_scope_digest(const BootstrapMessage& p) {
    JsonObject o; str(o, "source_relative", p.source_relative); str(o, "mapping_id", p.mapping_id); str(o, "root_id", p.root_id);
    if(p.version==2){o.emplace_back("version",JsonValue::integer(2));str(o,"tree_policy",p.tree_policy);}
    auto categories = p.categories; std::sort(categories.begin(), categories.end()); JsonArray array;
    for (const auto& c : categories) array.push_back(JsonValue::string(c));
    o.emplace_back("categories", JsonValue::array(std::move(array)));
    return "sha256:" + core::sha256_hex(write_canonical(JsonValue::object(std::move(o))));
}
JsonValue bootstrap_to_json(const BootstrapMessage& m) {
    JsonObject b; b.emplace_back("version", JsonValue::integer(m.version)); str(b, "op", m.op); str(b, "job_id", m.job_id);
    str(b, "mapping_id", m.mapping_id); str(b, "root_id", m.root_id); str(b, "snapshot_id", m.snapshot_id);
    if(m.version==2)str(b,"tree_policy",m.tree_policy);
    if (m.op == "prepare" || m.op == "resume") {
        str(b, "source_relative", m.source_relative); JsonArray cats;
        for (const auto& c : m.categories) cats.push_back(JsonValue::string(c));
        b.emplace_back("categories", JsonValue::array(std::move(cats))); num(b, "max_bytes", m.max_bytes); num(b, "max_file_bytes", m.max_file_bytes);
    } else if (m.op == "ready" || m.op == "complete" || m.op == "finish") {
        str(b, "scope_digest", m.scope_digest); str(b, "index_digest", m.index_digest); num(b, "total_files", m.total_files); num(b, "total_bytes", m.total_bytes);
        if(m.version==2){num(b,"total_entries",m.total_entries);num(b,"total_directories",m.total_directories);if(!m.browser_state.is_null())b.emplace_back("browser_state",m.browser_state);}
    } else if (m.op == "page" || m.op == "page_request") {
        num(b, "sequence", m.sequence);
        if (m.op == "page") { b.emplace_back("more", JsonValue::boolean(m.more)); JsonArray entries;
            for (const auto& e : m.entries) entries.push_back(bootstrap_entry_json(e,m.version));
            b.emplace_back("entries", JsonValue::array(std::move(entries))); }
    } else if (file_op(m.op)) {
        b.emplace_back("entry", bootstrap_entry_json(m.entry,m.version)); b.emplace_back("stream_id", JsonValue::integer(m.stream_id));
        if (m.op == "file_ack" || m.op == "file_verified") num(b, "transferred_bytes", m.transferred_bytes);
    } else if (m.op == "progress") {
        num(b, "transferred_bytes", m.transferred_bytes);
    }
    JsonObject result = to_json(m.envelope, bootstrap_frame_type(m.op)).as_object();
    result.emplace_back("bootstrap", JsonValue::object(std::move(b))); return JsonValue::object(std::move(result));
}
bool bootstrap_from_json(const JsonValue& value, MessageType frame, BootstrapMessage& out, std::string* error) {
    BootstrapMessage m; const auto* b = value.find("bootstrap"); const auto* version = b ? b->find("version") : nullptr;
    if (!b || !b->is_object() || !version || !version->is_int() || (version->as_int()!=1&&version->as_int()!=2) ||
        !from_json(value, m.envelope) || !string_field(*b, "op", m.op) || bootstrap_frame_type(m.op) != frame ||
        !value.find("kind") || value.find("kind")->as_string() != to_string(frame) ||
        !string_field(*b, "job_id", m.job_id) || !string_field(*b, "mapping_id", m.mapping_id) ||
        !string_field(*b, "root_id", m.root_id) || !string_field(*b, "snapshot_id", m.snapshot_id)) return fail(error, "invalid bootstrap envelope");
    m.version=static_cast<std::uint32_t>(version->as_int());
    if((m.version==2&&!string_field(*b,"tree_policy",m.tree_policy))||(m.version==1&&b->find("tree_policy")))return fail(error,"bootstrap tree policy missing or mixed version");
    if(const auto* browser=b->find("browser_state")) {
        if(m.version!=2||(m.op!="ready"&&m.op!="finish"&&m.op!="complete")||browser->is_null())return fail(error,"unexpected browser state binding");
        m.browser_state=*browser;
    }
    bool ok = true;
    if (m.op == "prepare" || m.op == "resume") {
        const auto* c = b->find("categories"); ok = c && c->is_array() && c->size() <= 4;
        if (ok) for (const auto& item : c->as_array()) { if (!item.is_string()) { ok = false; break; } m.categories.emplace_back(item.as_string()); }
        ok = ok && string_field(*b, "source_relative", m.source_relative) && number_field(*b, "max_bytes", m.max_bytes) && number_field(*b, "max_file_bytes", m.max_file_bytes);
    } else if (m.op == "ready" || m.op == "complete" || m.op == "finish") {
        ok = string_field(*b, "scope_digest", m.scope_digest) && string_field(*b, "index_digest", m.index_digest) &&
            number_field(*b, "total_files", m.total_files) && number_field(*b, "total_bytes", m.total_bytes);
        if(m.version==2)ok=ok&&number_field(*b,"total_entries",m.total_entries)&&number_field(*b,"total_directories",m.total_directories);
    } else if (m.op == "page" || m.op == "page_request") {
        ok = number_field(*b, "sequence", m.sequence);
        if (m.op == "page") {
            const auto* a = b->find("entries"); const auto* more = b->find("more");
            ok = ok && a && a->is_array() && a->size() <= kBootstrapPageEntries && more && more->is_bool();
            if (ok) { m.more = more->as_bool(); for (const auto& item : a->as_array()) { BootstrapEntry e;
                if (!read_entry(item, e,m.version)) { ok = false; break; } m.entries.push_back(std::move(e)); } }
        }
    } else if (file_op(m.op)) {
        const auto* e = b->find("entry"); const auto* stream = b->find("stream_id");
        ok = e && read_entry(*e, m.entry,m.version) && stream && stream->is_int() && stream->as_int() >= 1 && stream->as_int() <= 4096;
        if (ok) m.stream_id = static_cast<std::uint32_t>(stream->as_int());
        if (m.op == "file_ack" || m.op == "file_verified") ok = ok && number_field(*b, "transferred_bytes", m.transferred_bytes);
    } else if (m.op == "progress") {
        ok = number_field(*b, "transferred_bytes", m.transferred_bytes);
    }
    if (!ok || !validate_bootstrap(m, error) || write_canonical(value).size() > kMaxControlPayload) return fail(error, "invalid bootstrap fields or size");
    out = std::move(m); return true;
}
JsonValue bootstrap_error_to_json(const ErrorMessage& error, const BootstrapMessage& binding) {
    auto b = binding; b.op = "error"; b.envelope = error.envelope;
    JsonObject result = to_json(error).as_object();
    result.emplace_back("bootstrap", *bootstrap_to_json(b).find("bootstrap"));
    return JsonValue::object(std::move(result));
}
bool bootstrap_error_from_json(const JsonValue& value, ErrorMessage& error,
                               BootstrapMessage& binding, std::string* reason) {
    BootstrapMessage parsed; ErrorMessage parsed_error;
    if (!bootstrap_from_json(value, MessageType::kError, parsed, reason) || !from_json(value, parsed_error))
        return fail(reason, "invalid bootstrap error");
    binding = std::move(parsed); error = std::move(parsed_error); return true;
}
bool bootstrap_file_matches(const BootstrapMessage& file, const BootstrapMessage& snapshot, const BootstrapEntry& indexed) {
    return validate_bootstrap(file) && file_op(file.op) && same_snapshot(file, snapshot) && file.entry == indexed;
}
BootstrapVerifier::BootstrapVerifier(BootstrapMessage prepare, BootstrapMessage ready)
    : prepare_(std::move(prepare)), ready_(std::move(ready)) {
    valid_ = validate_bootstrap(prepare_, &error_) && validate_bootstrap(ready_, &error_) &&
        (prepare_.op == "prepare" || prepare_.op == "resume") && ready_.op == "ready" && prepare_.job_id == ready_.job_id &&
        prepare_.version==ready_.version && prepare_.tree_policy==ready_.tree_policy &&
        prepare_.mapping_id == ready_.mapping_id && prepare_.root_id == ready_.root_id &&
        (prepare_.op != "resume" || prepare_.snapshot_id == ready_.snapshot_id) &&
        ready_.scope_digest == bootstrap_scope_digest(prepare_) && ready_.total_bytes <= prepare_.max_bytes;
    if (!valid_ && error_.empty()) error_ = "bootstrap selection or ready binding mismatch";
}
bool BootstrapVerifier::reject(const std::string& reason) { valid_ = false; error_ = reason; return false; }
bool BootstrapVerifier::accept_page(const BootstrapMessage& p) {
    if (!valid_ || ended_ || completed_ || !validate_bootstrap(p) || p.op != "page" || !same_snapshot(p, ready_) || p.sequence != sequence_)
        return reject("bootstrap page identity or sequence mismatch");
    for (const auto& e : p.entries) {
        const std::string key = core::fold_for_comparison(e.path, core::PathRules::windows());
        if (e.entry_id != entries_ || entries_ >= (ready_.version==2?ready_.total_entries:ready_.total_files) || (!last_key_.empty() && key <= last_key_) ||
            std::find(prepare_.categories.begin(), prepare_.categories.end(), e.category) == prepare_.categories.end() ||
            e.size_bytes > prepare_.max_file_bytes || e.size_bytes > ready_.total_bytes - bytes_)
            return reject("bootstrap entry order, selection or budget mismatch");
        if(!ready_.browser_state.is_null()&&e.path=="stsync-browser-state.sidecar.json") {
            if(browser_state_seen_||e.kind!="file"||e.digest!=ready_.browser_state.find("sha256")->as_string()||e.size_bytes>8U*1024U*1024U)
                return reject("browser sidecar does not match authenticated ready binding");
            browser_state_seen_=true;
        }
        index_hash_.update(bootstrap_index_line(e,ready_.version)); last_key_ = key; ++entries_; if(e.kind=="directory")++directories_;else ++files_; bytes_ += e.size_bytes;
    }
    ++sequence_;
    if (p.more == (entries_ == (ready_.version==2?ready_.total_entries:ready_.total_files))) return reject("bootstrap premature or missing terminal page");
    if (!p.more) {
        if ((!ready_.browser_state.is_null()&&!browser_state_seen_) || files_!=ready_.total_files || (ready_.version==2&&directories_!=ready_.total_directories) || bytes_ != ready_.total_bytes || finished(index_hash_) != ready_.index_digest) return reject("bootstrap index digest or totals mismatch");
        ended_ = true;
    }
    return true;
}
bool BootstrapVerifier::accept_verified(const BootstrapMessage& r, std::uint64_t actual_bytes, std::string_view actual_digest) {
    if (!valid_ || completed_ || !validate_bootstrap(r) || r.op != "file_verified" || !same_snapshot(r, ready_) ||
        r.entry.entry_id != verified_entries_ || verified_entries_ >= entries_ || actual_bytes != r.entry.size_bytes || actual_digest != r.entry.digest ||
        r.entry.size_bytes > ready_.total_bytes - verified_bytes_) return reject("bootstrap file verification mismatch");
    verified_hash_.update(bootstrap_index_line(r.entry,ready_.version)); ++verified_entries_; ++verified_files_; verified_bytes_ += actual_bytes; return true;
}
bool BootstrapVerifier::accept_verified_directory(const BootstrapEntry& e){
    if(!valid_||completed_||ready_.version!=2||!entry_valid(e,2)||e.kind!="directory"||e.entry_id!=verified_entries_||verified_entries_>=entries_)
        return reject("bootstrap directory verification mismatch");
    verified_hash_.update(bootstrap_index_line(e,2));++verified_entries_;++verified_directories_;return true;
}
bool BootstrapVerifier::complete(const BootstrapMessage& c) {
    if (!valid_ || completed_ || !ended_ || !validate_bootstrap(c) || c.op != "complete" || !same_snapshot(c, ready_) ||
        c.browser_state != ready_.browser_state || c.scope_digest != ready_.scope_digest || c.index_digest != ready_.index_digest || c.total_files != ready_.total_files ||
        (ready_.version==2&&(c.total_entries!=ready_.total_entries||c.total_directories!=ready_.total_directories||verified_entries_!=ready_.total_entries||verified_directories_!=ready_.total_directories)) ||
        c.total_bytes != ready_.total_bytes || verified_files_ != ready_.total_files || verified_bytes_ != ready_.total_bytes ||
        finished(verified_hash_) != ready_.index_digest) return reject("bootstrap incomplete or mismatched completion");
    completed_ = true; return true;
}
}  // namespace stsync::protocol
