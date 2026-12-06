#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include "stsync/protocol/bootstrap.hpp"
#include "test_support.hpp"

namespace {
using namespace stsync::protocol;

std::filesystem::path fixture_path(const char* relative) {
    // The repository path may contain non-ASCII characters, so the UTF-8
    // compile-time value must be converted explicitly on Windows.
    const std::string full = std::string(STSYNC_FIXTURE_DIR) + "/" + relative;
    const std::u8string utf8(full.begin(), full.end());
    return std::filesystem::path(utf8);
}
BootstrapMessage prepare() {
    BootstrapMessage m; m.op = "prepare"; m.job_id = "job"; m.mapping_id = "mapping"; m.root_id = "root";
    m.envelope.request_id = "request"; m.envelope.session_id = "session"; m.envelope.task_id = m.job_id;
    m.categories = {"source"}; m.max_bytes = 1000000; m.max_file_bytes = 1000000; return m;
}
BootstrapEntry entry(std::uint64_t n) {
    std::ostringstream name; name << "source/f" << std::setw(6) << std::setfill('0') << n << ".txt";
    return {n, name.str(), "source", "source", "sha256:" + stsync::core::sha256_hex("x"), 1};
}
BootstrapMessage ready(const BootstrapMessage& p, const std::vector<BootstrapEntry>& entries) {
    auto m = p; m.op = "ready"; m.snapshot_id = "snapshot"; m.scope_digest = bootstrap_scope_digest(p);
    stsync::core::Sha256 hash; m.total_files = entries.size(); m.total_bytes = 0;
    for (const auto& e : entries) { hash.update(bootstrap_index_line(e)); m.total_bytes += e.size_bytes; }
    m.index_digest = "sha256:" + stsync::core::to_lower_hex(hash.finish()); return m;
}
BootstrapMessage page(const BootstrapMessage& r, const std::vector<BootstrapEntry>& entries, std::uint64_t sequence = 0, bool more = false) {
    auto m = r; m.op = "page"; m.entries = entries; m.sequence = sequence; m.more = more; return m;
}
BootstrapMessage receipt(const BootstrapMessage& r, const BootstrapEntry& e) {
    auto m = r; m.op = "file_verified"; m.entry = e; m.stream_id = 1; m.transferred_bytes = e.size_bytes; return m;
}
BootstrapMessage completion(const BootstrapMessage& r) { auto m = r; m.op = "complete"; return m; }
JsonValue replace(const JsonValue& value, const std::string& key, JsonValue replacement) {
    auto o = value.as_object(); for (auto& item : o) if (item.first == key) item.second = std::move(replacement);
    return JsonValue::object(std::move(o));
}
}

STSYNC_TEST(bootstrap_requires_bilateral_capability_and_explicit_source_selection) {
    CapabilitySet a, b; STSYNC_CHECK(!bootstrap_negotiated(a,b)); a.add(std::string(kBootstrapCapability));
    STSYNC_CHECK(!bootstrap_negotiated(a,b)); b.add(std::string(kBootstrapCapability)); STSYNC_CHECK(bootstrap_negotiated(a,b));
    STSYNC_CHECK(is_known_capability(kBootstrapCapability));
    auto p = prepare(); STSYNC_CHECK(validate_bootstrap(p)); p.categories = {"user_data"}; STSYNC_CHECK(!validate_bootstrap(p));
    p.categories = {"source","source"}; STSYNC_CHECK(!validate_bootstrap(p));
    p = prepare(); p.source_relative = "../escape"; STSYNC_CHECK(!validate_bootstrap(p));
    p = prepare(); p.max_file_bytes = p.max_bytes + 1; STSYNC_CHECK(!validate_bootstrap(p));
}

STSYNC_TEST(bootstrap_codec_preserves_wire_types_and_rejects_wrong_frames) {
    const auto p = prepare(); BootstrapMessage parsed;
    STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(p), MessageType::kTaskSubmit, parsed));
    STSYNC_CHECK(parsed.categories == p.categories);
    STSYNC_CHECK(!bootstrap_from_json(bootstrap_to_json(p), MessageType::kManifestRequest, parsed));
    auto wire = bootstrap_to_json(p);
    auto inner = replace(*wire.find("bootstrap"), "max_bytes", JsonValue::integer(100));
    STSYNC_CHECK(!bootstrap_from_json(replace(wire,"bootstrap",inner),MessageType::kTaskSubmit,parsed));
    inner = replace(*wire.find("bootstrap"), "max_bytes", JsonValue::string("0100"));
    STSYNC_CHECK(!bootstrap_from_json(replace(wire,"bootstrap",inner),MessageType::kTaskSubmit,parsed));
    inner = replace(*wire.find("bootstrap"), "max_bytes", JsonValue::string("9223372036854775808"));
    STSYNC_CHECK(!bootstrap_from_json(replace(wire,"bootstrap",inner),MessageType::kTaskSubmit,parsed));
    auto r = ready(p,{entry(0)}); auto resume = p; resume.op = "resume"; resume.snapshot_id = r.snapshot_id;
    STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(resume),MessageType::kTaskSubmit,parsed));
    STSYNC_CHECK(BootstrapVerifier(resume,r).valid()); resume.snapshot_id = "other";
    STSYNC_CHECK(!BootstrapVerifier(resume,r).valid());
    auto cancel = p; cancel.op = "cancel"; STSYNC_CHECK(validate_bootstrap(cancel));
    auto finish = r; finish.op = "finish"; STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(finish),MessageType::kTaskStatus,parsed));
}

STSYNC_TEST(bootstrap_binding_rejects_root_snapshot_entry_and_stream_confusion) {
    auto p = prepare(); const auto e = entry(0); const auto r = ready(p,{e}); auto f = receipt(r,e);
    STSYNC_CHECK(bootstrap_file_matches(f,r,e)); f.snapshot_id = "wrong"; STSYNC_CHECK(!bootstrap_file_matches(f,r,e));
    f = receipt(r,e); f.root_id = "wrong"; STSYNC_CHECK(!bootstrap_file_matches(f,r,e));
    f = receipt(r,e); f.entry.object_id = "other-object"; STSYNC_CHECK(!bootstrap_file_matches(f,r,e));
    f = receipt(r,e); f.stream_id = 4097; STSYNC_CHECK(!bootstrap_file_matches(f,r,e));
    f = receipt(r,e); f.entry.path = "../outside"; STSYNC_CHECK(!validate_bootstrap(f));
    f = receipt(r,e); f.entry.path = "node_modules/file"; STSYNC_CHECK(!validate_bootstrap(f));
    f = receipt(r,e); f.envelope.task_id = "other-job"; STSYNC_CHECK(!validate_bootstrap(f));
}

STSYNC_TEST(bootstrap_completion_needs_all_pages_and_actual_verified_bytes) {
    const auto p = prepare(); const auto e = entry(0); const auto r = ready(p,{e});
    BootstrapVerifier early(p,r); STSYNC_CHECK(!early.complete(completion(r)));
    BootstrapVerifier unverified(p,r); STSYNC_CHECK(unverified.accept_page(page(r,{e}))); STSYNC_CHECK(!unverified.complete(completion(r)));
    BootstrapVerifier wrong(p,r); STSYNC_CHECK(wrong.accept_page(page(r,{e})));
    STSYNC_CHECK(!wrong.accept_verified(receipt(r,e),1,"sha256:bad"));
    BootstrapVerifier good(p,r); STSYNC_CHECK(good.accept_page(page(r,{e})));
    STSYNC_CHECK(good.accept_verified(receipt(r,e),e.size_bytes,e.digest)); STSYNC_CHECK(good.complete(completion(r)));
    STSYNC_CHECK(!good.complete(completion(r)));
}

STSYNC_TEST(bootstrap_pages_reject_omission_order_collision_and_unselected_content) {
    const auto p = prepare(); const auto a = entry(0), b = entry(1); const auto r = ready(p,{a,b});
    BootstrapVerifier missing(p,r); STSYNC_CHECK(!missing.accept_page(page(r,{a},0,false)));
    BootstrapVerifier order(p,r); STSYNC_CHECK(!order.accept_page(page(r,{a},1,true)));
    BootstrapVerifier gap(p,r); STSYNC_CHECK(!gap.accept_page(page(r,{b},0,true)));
    BootstrapVerifier duplicate(p,r); STSYNC_CHECK(duplicate.accept_page(page(r,{a},0,true)));
    auto same = b; same.path = a.path; same.path[0] = 'S'; STSYNC_CHECK(!duplicate.accept_page(page(r,{same},1,false)));
    BootstrapVerifier excluded(p,r); auto plugin = a; plugin.category = "plugins";
    STSYNC_CHECK(!excluded.accept_page(page(r,{plugin},0,true)));
    BootstrapVerifier corrupt(p,r); auto bad = b; bad.digest = "sha256:" + stsync::core::sha256_hex("changed");
    STSYNC_CHECK(!corrupt.accept_page(page(r,{a,bad})));
    auto changed_scope = r; changed_scope.scope_digest = "sha256:" + stsync::core::sha256_hex("other");
    STSYNC_CHECK(!BootstrapVerifier(p,changed_scope).valid());
    auto budget = p; budget.max_bytes = 1; budget.max_file_bytes = 1;
    STSYNC_CHECK(!BootstrapVerifier(budget,r).valid());
}

STSYNC_TEST(bootstrap_5000_files_use_bounded_pages_without_legacy_quota_changes) {
    const auto p = prepare(); std::vector<BootstrapEntry> entries;
    for (std::uint64_t n = 0; n < 5000; ++n) entries.push_back(entry(n));
    const auto r = ready(p,entries); BootstrapVerifier guard(p,r);
    std::uint64_t seq = 0;
    for (std::size_t offset = 0; offset < entries.size(); offset += 32) {
        const auto end = std::min(offset + 32, entries.size());
        std::vector<BootstrapEntry> batch(entries.begin() + static_cast<std::ptrdiff_t>(offset), entries.begin() + static_cast<std::ptrdiff_t>(end));
        STSYNC_CHECK(guard.accept_page(page(r,batch,seq++,end != entries.size())));
        for (const auto& e : batch) STSYNC_CHECK(guard.accept_verified(receipt(r,e),e.size_bytes,e.digest));
    }
    STSYNC_CHECK_EQ(guard.accepted_files(),std::uint64_t{5000});
    STSYNC_CHECK_EQ(guard.verified_files(),std::uint64_t{5000}); STSYNC_CHECK(guard.complete(completion(r)));
    auto too_big = page(r,std::vector<BootstrapEntry>(33,entry(0))); STSYNC_CHECK(!validate_bootstrap(too_big));
}

STSYNC_TEST(bootstrap_fixed_fixture_roundtrips_and_hashes_match) {
    std::ifstream input(fixture_path("bootstrap/v1.json"), std::ios::binary); std::ostringstream text; text << input.rdbuf();
    const auto fixture = parse_json(text.str()); STSYNC_CHECK(fixture.has_value()); if (!fixture) return;
    BootstrapMessage p,r,pg,f,c;
    STSYNC_CHECK(bootstrap_from_json(*fixture->find("prepare"),MessageType::kTaskSubmit,p));
    STSYNC_CHECK(bootstrap_from_json(*fixture->find("ready"),MessageType::kTaskResult,r));
    STSYNC_CHECK(bootstrap_from_json(*fixture->find("page"),MessageType::kManifestResponse,pg));
    STSYNC_CHECK(bootstrap_from_json(*fixture->find("verified"),MessageType::kTaskResult,f));
    STSYNC_CHECK(bootstrap_from_json(*fixture->find("complete"),MessageType::kTaskResult,c));
    STSYNC_CHECK(write_canonical(bootstrap_to_json(p)) == write_canonical(*fixture->find("prepare")));
    STSYNC_CHECK(write_canonical(bootstrap_to_json(pg)) == write_canonical(*fixture->find("page")));
    BootstrapVerifier guard(p,r); STSYNC_CHECK(guard.valid()); STSYNC_CHECK(guard.accept_page(pg));
    STSYNC_CHECK(guard.accept_verified(f,3,f.entry.digest)); STSYNC_CHECK(guard.complete(c));
}

STSYNC_TEST(bootstrap_100000_files_do_not_require_a_whole_manifest) {
    auto p = prepare(); auto r = p; r.op = "ready"; r.snapshot_id = "large-snapshot";
    r.total_files = 100000; r.total_bytes = 100000; r.scope_digest = bootstrap_scope_digest(p);
    stsync::core::Sha256 hash;
    for (std::uint64_t n = 0; n < r.total_files; ++n) hash.update(bootstrap_index_line(entry(n)));
    r.index_digest = "sha256:" + stsync::core::to_lower_hex(hash.finish()); BootstrapVerifier guard(p,r);
    for (std::uint64_t n = 0, seq = 0; n < r.total_files; ++seq) {
        std::vector<BootstrapEntry> batch;
        while (n < r.total_files && batch.size() < 32) batch.push_back(entry(n++));
        STSYNC_CHECK(guard.accept_page(page(r,batch,seq,n != r.total_files)));
        for (const auto& e : batch) STSYNC_CHECK(guard.accept_verified(receipt(r,e),e.size_bytes,e.digest));
    }
    STSYNC_CHECK(guard.complete(completion(r)));
}

STSYNC_TEST(bootstrap_errors_retain_standard_category_and_job_binding) {
    const auto p = prepare(); ErrorMessage e; e.envelope = p.envelope;
    e.category = ErrorCategory::kStorageUnavailable; e.detail = "source not readable";
    const auto wire = bootstrap_error_to_json(e,p); ErrorMessage parsed; BootstrapMessage binding;
    STSYNC_CHECK(bootstrap_error_from_json(wire,parsed,binding));
    STSYNC_CHECK(parsed.category == e.category && parsed.detail == e.detail);
    STSYNC_CHECK(binding.op == "error" && binding.job_id == p.job_id && binding.snapshot_id.empty());
    STSYNC_CHECK(!bootstrap_error_from_json(to_json(e),parsed,binding));
}

STSYNC_TEST(bootstrap_v2_negotiation_and_policy_do_not_weaken_v1) {
 auto p=prepare();p.version=2;p.tree_policy=std::string(kBootstrapTreePolicyV2);
 CapabilitySet a,b;a.add(std::string(kBootstrapCapability));b.add(std::string(kBootstrapCapability));
 STSYNC_CHECK(!bootstrap_negotiated(a,b,2));a.add(std::string(kBootstrapCapabilityV2));STSYNC_CHECK(!bootstrap_negotiated(a,b,2));
 b.add(std::string(kBootstrapCapabilityV2));STSYNC_CHECK(bootstrap_negotiated(a,b,2));STSYNC_CHECK(!bootstrap_negotiated(a,b,3));
 BootstrapMessage parsed;STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(p),MessageType::kTaskSubmit,parsed));STSYNC_CHECK_EQ(parsed.version,2U);
 p.tree_policy="unknown";STSYNC_CHECK(!validate_bootstrap(p));p.tree_policy=std::string(kBootstrapTreePolicyV2);p.version=3;STSYNC_CHECK(!validate_bootstrap(p));
 p.version=1;STSYNC_CHECK(!validate_bootstrap(p));
 auto f=receipt(ready(prepare(),{entry(0)}),entry(0));f.entry.path="node_modules/a.js";STSYNC_CHECK(!validate_bootstrap(f));
 f.version=2;f.tree_policy=std::string(kBootstrapTreePolicyV2);STSYNC_CHECK(validate_bootstrap(f));f.entry.path=".stsync/a";STSYNC_CHECK(!validate_bootstrap(f));
}
STSYNC_TEST(bootstrap_v2_shared_golden_and_directory_completion) {
 std::ifstream input(fixture_path("bootstrap/v2-codec.json"), std::ios::binary);std::ostringstream text;text<<input.rdbuf();auto fixture=parse_json(text.str());STSYNC_CHECK(fixture.has_value());if(!fixture)return;
 auto p=prepare();p.version=2;p.tree_policy=std::string(kBootstrapTreePolicyV2);p.categories={"source","other"};
 STSYNC_CHECK_EQ(bootstrap_scope_digest(p),fixture->find("scope_digest")->as_string());
 BootstrapEntry d0{0,".git","other","","",0,"directory"},d1{1,"node_modules","other","","",0,"directory"};
 BootstrapEntry f{2,"node_modules/a.js","other","payload","sha256:"+stsync::core::sha256_hex("abc"),3,"file"};
 std::vector<BootstrapEntry> entries{d0,d1,f};stsync::core::Sha256 hash;
 for(std::size_t i=0;i<entries.size();++i){auto line=bootstrap_index_line(entries[i],2);STSYNC_CHECK_EQ(line,std::string(fixture->find("entry_canonical")->as_array()[i].as_string())+"\n");hash.update(line);}
 auto r=p;r.op="ready";r.snapshot_id="snapshot";r.total_entries=3;r.total_files=1;r.total_directories=2;r.total_bytes=3;r.scope_digest=bootstrap_scope_digest(p);r.index_digest="sha256:"+stsync::core::to_lower_hex(hash.finish());
 STSYNC_CHECK_EQ(r.index_digest,fixture->find("index_digest")->as_string());BootstrapVerifier v(p,r);STSYNC_CHECK(v.valid());
 auto pg=page(r,entries);BootstrapMessage decoded;STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(pg),MessageType::kManifestResponse,decoded));STSYNC_CHECK(decoded.entries==entries);
 STSYNC_CHECK(v.accept_page(decoded));STSYNC_CHECK(v.accept_verified_directory(d0));STSYNC_CHECK(v.accept_verified_directory(d1));STSYNC_CHECK(v.accept_verified(receipt(r,f),3,f.digest));STSYNC_CHECK(v.complete(completion(r)));
 BootstrapVerifier missing(p,r);STSYNC_CHECK(missing.accept_page(pg));STSYNC_CHECK(!missing.accept_verified(receipt(r,f),3,f.digest));
 auto fake=receipt(r,d0);STSYNC_CHECK(!validate_bootstrap(fake));auto downgraded=pg;downgraded.version=1;downgraded.tree_policy.clear();STSYNC_CHECK(!validate_bootstrap(downgraded));
 BootstrapVerifier mixed(p,r);pg.tree_policy="unknown";STSYNC_CHECK(!mixed.accept_page(pg));
}
STSYNC_TEST(bootstrap_v2_rejects_mixed_fields_directory_blobs_and_wrong_totals) {
 auto p=prepare();p.version=2;p.tree_policy=std::string(kBootstrapTreePolicyV2);p.categories={"source","other"};
 BootstrapEntry dir{0,"empty","other","","",0,"directory"};auto r=p;r.op="ready";r.snapshot_id="snapshot";r.total_entries=1;r.total_directories=1;r.total_files=0;r.total_bytes=0;r.scope_digest=bootstrap_scope_digest(p);r.index_digest="sha256:"+stsync::core::sha256_hex(bootstrap_index_line(dir,2));
 STSYNC_CHECK(validate_bootstrap(r));BootstrapVerifier verifier(p,r);STSYNC_CHECK(verifier.accept_page(page(r,{dir})));STSYNC_CHECK(verifier.accept_verified_directory(dir));STSYNC_CHECK(verifier.complete(completion(r)));
 auto bad=r;bad.total_files=1;STSYNC_CHECK(!validate_bootstrap(bad));bad=r;bad.total_directories=2;STSYNC_CHECK(!validate_bootstrap(bad));
 dir.object_id="fake";STSYNC_CHECK(!validate_bootstrap(page(r,{dir})));dir.object_id.clear();dir.size_bytes=1;STSYNC_CHECK(!validate_bootstrap(page(r,{dir})));
 auto wire=bootstrap_to_json(p);auto body=wire.find("bootstrap")->as_object();body.erase(std::remove_if(body.begin(),body.end(),[](const auto& x){return x.first=="tree_policy";}),body.end());BootstrapMessage decoded;
 STSYNC_CHECK(!bootstrap_from_json(replace(wire,"bootstrap",JsonValue::object(body)),MessageType::kTaskSubmit,decoded));
 auto one=prepare();wire=bootstrap_to_json(one);body=wire.find("bootstrap")->as_object();body.emplace_back("tree_policy",JsonValue::string(std::string(kBootstrapTreePolicyV2)));
 STSYNC_CHECK(!bootstrap_from_json(replace(wire,"bootstrap",JsonValue::object(body)),MessageType::kTaskSubmit,decoded));
}

STSYNC_TEST(bootstrap_browser_state_is_authenticated_summary_not_file_authority) {
 auto p=prepare();p.version=2;p.tree_policy=std::string(kBootstrapTreePolicyV2);
 auto r=p;r.op="ready";r.snapshot_id="snapshot";r.total_entries=1;r.total_files=1;r.total_bytes=1;
 auto e=entry(0);e.path="stsync-browser-state.sidecar.json";r.scope_digest=bootstrap_scope_digest(p);
 r.index_digest="sha256:"+stsync::core::sha256_hex(bootstrap_index_line(e,2));
 r.browser_state=*parse_json(R"({"binding":{"bootId":"boot","job":"job","user":"u","chatId":"chat","instance":"i","document":"doc","nonce":"n"},"sha256":"sha256:2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881"})");
 BootstrapMessage decoded;STSYNC_CHECK(bootstrap_from_json(bootstrap_to_json(r),MessageType::kTaskResult,decoded));STSYNC_CHECK(decoded.browser_state==r.browser_state);
 auto bad=r;bad.version=1;bad.tree_policy.clear();STSYNC_CHECK(!validate_bootstrap(bad));
 bad=r;bad.browser_state=replace(r.browser_state,"binding",replace(*r.browser_state.find("binding"),"job",JsonValue::string("other")));STSYNC_CHECK(!validate_bootstrap(bad));
 BootstrapVerifier guard(p,r);STSYNC_CHECK(guard.accept_page(page(r,{e})));STSYNC_CHECK(guard.accept_verified(receipt(r,e),1,e.digest));
 bad=completion(r);bad.browser_state=JsonValue::null();STSYNC_CHECK(!guard.complete(bad));
 BootstrapVerifier missing(p,r);auto other=e;other.path="other.txt";STSYNC_CHECK(!missing.accept_page(page(r,{other})));
 auto hashless=replace(bootstrap_to_json(r),"bootstrap",replace(*bootstrap_to_json(r).find("bootstrap"),"browser_state",JsonValue::null()));
 STSYNC_CHECK(!bootstrap_from_json(hashless,MessageType::kTaskResult,decoded));
}
