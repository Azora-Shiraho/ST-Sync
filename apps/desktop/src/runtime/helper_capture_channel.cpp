#include "runtime/helper_capture_channel.hpp"
#include <algorithm>
#include <limits>
#include <utility>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace stsync::desktop {
namespace { bool valid_snapshot_point(std::string_view); }
HelperCaptureChannel::HelperCaptureChannel(std::unique_ptr<WindowsPrivatePipe> pipe,
        Side side, std::string binding, std::chrono::steady_clock::time_point deadline,
        bool pull_recovery_handles)
    : pipe_(std::move(pipe)), side_(side), pull_recovery_handles_(pull_recovery_handles),
      binding_(std::move(binding)), deadline_(deadline) {
    if (!pipe_ || binding_.size() != 64 ||
        !std::all_of(binding_.begin(), binding_.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) revoke();
}
HelperCaptureChannel::~HelperCaptureChannel() { revoke(); }
void HelperCaptureChannel::revoke() noexcept {
    revoked_ = true;
    recovery_revoked_->store(true);
    if (pipe_) pipe_->close();
}
bool HelperCaptureChannel::current() const noexcept {
    return !revoked_ && pipe_ && std::chrono::steady_clock::now() < (copy_phase_->load()?copy_deadline():deadline_) &&
        sequence_ != std::numeric_limits<std::uint64_t>::max();
}
std::uint32_t HelperCaptureChannel::remaining() const noexcept {
    if (!current()) return 0;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        (copy_phase_->load()?copy_deadline():deadline_) - std::chrono::steady_clock::now()).count();
    if (ms <= 0) return 0;
    return static_cast<std::uint32_t>(std::min<std::int64_t>(ms, 30000));
}
std::string HelperCaptureChannel::frame(bool response) const {
    // Exact bounded canonical frames: reject extensions, duplicates, altered
    // bindings, noncanonical sequence spelling and replay, without JSON coercion.
    return "{\"binding\":\"" + binding_ + "\",\"kind\":\"" +
        (response ? "capture-current" : "capture-check") +
        "\",\"sequence\":\"" + std::to_string(sequence_) + "\",\"version\":1}";
}
bool HelperCaptureChannel::check() {
    if (side_ != Side::Helper || !current()) { revoke(); return false; }
    try {
        std::string error, response;
        auto wait = remaining();
        if (!wait || !pipe_->send_line(frame(false), wait, error) || !current()) {
            revoke(); return false;
        }
        wait = remaining();
        if (!wait || !pipe_->receive_line(response, wait, error) || !current() || response != frame(true)) {
            revoke(); return false;
        }
        ++sequence_;
        return true;
    } catch (...) { revoke(); return false; }
}
bool HelperCaptureChannel::serve_check(const std::function<bool()>& still_current) {
    if (side_ != Side::Controller || !current()) { revoke(); return false; }
    try {
        if (!still_current || !still_current()) { revoke(); return false; }
        std::string error, request;
        auto wait = remaining();
        if (!wait || !pipe_->receive_line(request, wait, error) || !current() ||
            request != frame(false) || !still_current()) { revoke(); return false; }
        wait = remaining();
        if (!wait || !pipe_->send_line(frame(true), wait, error) || !current() || !still_current()) {
            revoke(); return false;
        }
        ++sequence_;
        return true;
    } catch (...) { revoke(); return false; }
}
}

namespace stsync::desktop {
namespace {
std::string identity_token(const snapshot::SourceDirectoryIdentity& id) {
    if (!snapshot::valid_source_directory_identity(id)) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string token;
    // Only the validated GUID body; no slashes, quotes or JSON escaping.
    for (const wchar_t wc : id.volume_guid_root.substr(11, 36)) {
        const auto c = static_cast<char>(wc);
        token += c >= 'A' && c <= 'F' ? static_cast<char>(c + 32) : c;
    }
    token += ':';
    for (int shift = 60; shift >= 0; shift -= 4)
        token += hex[(id.volume_serial >> shift) & 15];
    token += ':';
    for (const auto byte : id.file_id) { token += hex[byte >> 4]; token += hex[byte & 15]; }
    return token;
}
std::optional<snapshot::SourceDirectoryIdentity> parse_identity(const std::string& token) {
    if (token.size() != 86 || token[36] != ':' || token[53] != ':') return {};
    const auto digit = [](char c)->int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    snapshot::SourceDirectoryIdentity id;
    id.volume_guid_root = L"\\\\?\\Volume{";
    for (std::size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (token[i] != '-') return {}; }
        else if (digit(token[i]) < 0) return {};
        id.volume_guid_root += static_cast<wchar_t>(token[i]);
    }
    id.volume_guid_root += L"}\\";
    for (std::size_t i = 37; i < 53; ++i) {
        const auto n = digit(token[i]); if (n < 0) return {};
        id.volume_serial = (id.volume_serial << 4) | static_cast<std::uint64_t>(n);
    }
    for (std::size_t i = 0; i < 16; ++i) {
        const auto a = digit(token[54 + i * 2]), b = digit(token[55 + i * 2]);
        if (a < 0 || b < 0) return {};
        id.file_id[i] = static_cast<std::uint8_t>((a << 4) | b);
    }
    if (!snapshot::valid_source_directory_identity(id)) return {};
    return id;
}
}
std::string HelperCaptureChannel::identity_frame() const {
    return "{\"binding\":\"" + binding_ + "\",\"kind\":\"capture-source-identity\",\"sequence\":\"" +
        std::to_string(sequence_) + "\",\"version\":1}";
}
std::optional<snapshot::SourceDirectoryIdentity> HelperCaptureChannel::request_source_identity() {
    if (side_ != Side::Helper || !current()) { revoke(); return {}; }
    try {
        std::string error, response;
        auto wait = remaining();
        if (!wait || !pipe_->send_line(identity_frame(), wait, error) || !current()) { revoke(); return {}; }
        wait = remaining();
        if (!wait || !pipe_->receive_line(response, wait, error) || !current()) { revoke(); return {}; }
        const auto prefix = identity_frame().substr(0, identity_frame().size() - 1) + ",\"identity\":\"";
        if (!response.starts_with(prefix) || !response.ends_with("\"}") || response.size() != prefix.size() + 88) {
            revoke(); return {};
        }
        const auto identity = parse_identity(response.substr(prefix.size(), 86));
        if (!identity || !current()) { revoke(); return {}; }
        ++sequence_; return identity;
    } catch (...) { revoke(); return {}; }
}
bool HelperCaptureChannel::serve_source_identity(const snapshot::SourceDirectoryIdentity& identity,
        const std::function<bool()>& still_current) {
    if (side_ != Side::Controller || !current()) { revoke(); return false; }
    try {
        const auto token = identity_token(identity);
        if (token.empty() || !still_current || !still_current()) { revoke(); return false; }
        std::string request, error;
        auto wait = remaining();
        if (!wait || !pipe_->receive_line(request, wait, error) || !current() ||
            request != identity_frame() || !still_current()) { revoke(); return false; }
        const auto response = request.substr(0, request.size() - 1) + ",\"identity\":\"" + token + "\"}";
        wait = remaining();
        if (!wait || !pipe_->send_line(response, wait, error) || !current() || !still_current()) {
            revoke(); return false;
        }
        ++sequence_; return true;
    } catch (...) { revoke(); return false; }
}
}

namespace stsync::desktop {
std::string HelperCaptureChannel::recovery_frame() const {
    return "{\"binding\":\""+binding_+"\",\"kind\":\""+
        (pull_recovery_handles_ ? "recovery-source-custody" : "recovery-custody")+"\",\"sequence\":\""+
        std::to_string(sequence_)+"\",\"version\":1}";
}
std::unique_ptr<ReceivedRecoveryCustody> HelperCaptureChannel::request_recovery_custody() {
    if(recovery_attempted_||side_!=Side::Helper||!current()){revoke();return {};}
    recovery_attempted_=true;
    try{
        std::string response,error;auto wait=remaining();
        if(!wait||!pipe_->send_line(recovery_frame(),wait,error)||!current()){revoke();return {};}
        wait=remaining();
        if(!wait||!pipe_->receive_line(response,wait,error)||!current()){revoke();return {};}
        const auto prefix=recovery_frame().substr(0,recovery_frame().size()-1)+",\"custody\":\"";
        if(!response.starts_with(prefix)||!response.ends_with("\"}")||response.size()!=prefix.size()+118){revoke();return {};}
        auto wire=snapshot::copy_detail::parse_recovery_custody(response.substr(prefix.size(),116));
        if(!wire){revoke();return {};}
        // Only handles actually duplicated into this process are locally owned.
        // Source numeric values remain in the authenticated parent's table.
#ifdef _WIN32
        struct PulledHandles {
            HANDLE directory{}, lock{};
            ~PulledHandles() { if(lock)CloseHandle(lock); if(directory)CloseHandle(directory); }
            void release() noexcept { directory=nullptr; lock=nullptr; }
        } pulled;
        if(pull_recovery_handles_) {
            const auto directory=pipe_->duplicate_peer_handle(wire->directory,error);
            if(!directory){revoke();return {};}
            pulled.directory=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(directory));
            if(!current()){revoke();return {};}
            const auto lock=pipe_->duplicate_peer_handle(wire->lock,error);
            if(!lock){revoke();return {};}
            pulled.lock=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(lock));
            if(!current()){revoke();return {};}
            wire->directory=directory; wire->lock=lock;
        }
#else
        if(pull_recovery_handles_){revoke();return {};}
#endif
        auto result=ReceivedRecoveryCustody::accept(*wire,recovery_revoked_,deadline_,copy_phase_,copy_deadline());
#ifdef _WIN32
        if(result) pulled.release(); // Custody now owns both local duplicates.
#endif
        if(!result||!current()||!result->current()){revoke();return {};}
        ++sequence_;return result;
    }catch(...){revoke();return {};}
}
bool HelperCaptureChannel::serve_recovery_custody(
        const std::function<std::optional<snapshot::copy_detail::RecoveryCustodyWire>()>& issue,
        const std::function<bool()>& still_current) {
    if(recovery_attempted_||side_!=Side::Controller||!current()){revoke();return false;}
    recovery_attempted_=true;
    try{
        if(!issue||!still_current||!still_current()){revoke();return false;}
        std::string request,error;auto wait=remaining();
        if(!wait||!pipe_->receive_line(request,wait,error)||!current()||request!=recovery_frame()||!still_current()){
            revoke();return false;
        }
        const auto issued=issue(); // Actual owned child only; never repeated.
        if(!issued||!current()||!still_current()){revoke();return false;}
        const auto token=snapshot::copy_detail::recovery_custody_token(*issued);
        if(token.empty()){revoke();return false;}
        const auto response=request.substr(0,request.size()-1)+",\"custody\":\""+token+"\"}";
        wait=remaining();
        if(!wait||!pipe_->send_line(response,wait,error)||!current()||!still_current()){revoke();return false;}
        ++sequence_;return true; // Transmission only, not helper validation/drain.
    }catch(...){revoke();return false;}
}
}

#include "runtime/copy_detail/resource_block_codec.hpp"
namespace stsync::desktop {
std::string HelperCaptureChannel::resource_frame_prefix(bool acknowledgement) const {
    return "{\"binding\":\""+binding_+"\",\"kind\":\""+
        (acknowledgement?"resource-block-ack":"resource-block")+
        "\",\"sequence\":\""+std::to_string(sequence_)+"\",\"version\":1";
}
bool HelperCaptureChannel::send_resource_block(std::string_view payload) {
    if(side_!=Side::Helper||(job_attempted_&&!copy_phase_->load())||!current()){revoke();return false;}
    try {
        const auto encoded=snapshot::copy_detail::encode_resource_block(payload);
        if(!encoded){revoke();return false;}
        const auto request=resource_frame_prefix(false)+",\"hex\":\""+*encoded+"\"}";
        const auto acknowledgement=resource_frame_prefix(true)+"}";
        std::string error,response;auto wait=remaining();
        if(!wait||!pipe_->send_line(request,wait,error)||!current()){revoke();return false;}
        wait=remaining();
        if(!wait||!pipe_->receive_line(response,wait,error)||!current()||response!=acknowledgement){revoke();return false;}
        ++sequence_;return true;
    }catch(...){revoke();return false;}
}
bool HelperCaptureChannel::receive_resource_block(const std::function<bool(std::string_view)>& accept,
        const std::function<bool()>& still_current) {
    if(side_!=Side::Controller||!current()){revoke();return false;}
    try {
        const auto sequence=sequence_;
        if(!accept||!still_current||!still_current()||!current()||sequence_!=sequence){revoke();return false;}
        const auto prefix=resource_frame_prefix(false)+",\"hex\":\"";
        const auto acknowledgement=resource_frame_prefix(true)+"}";
        std::string error,request;auto wait=remaining();
        if(!wait||!pipe_->receive_line(request,wait,error)||!current()||!still_current()||!current()||sequence_!=sequence){revoke();return false;}
        if(!request.starts_with(prefix)||!request.ends_with("\"}")||request.size()<prefix.size()+2||
            request.size()>prefix.size()+2+snapshot::copy_detail::resource_block_limit*2){revoke();return false;}
        const auto decoded=snapshot::copy_detail::decode_resource_block(std::string_view(request).substr(prefix.size(),request.size()-prefix.size()-2));
        if(!decoded||!current()||!still_current()||!current()||sequence_!=sequence||!accept(*decoded)||
            !current()||!still_current()||!current()||sequence_!=sequence){revoke();return false;}
        wait=remaining();
        if(!wait||!pipe_->send_line(acknowledgement,wait,error)||!current()||!still_current()||!current()||sequence_!=sequence){revoke();return false;}
        ++sequence_;return true;
    }catch(...){revoke();return false;}
}
}

namespace stsync::desktop {
std::string HelperCaptureChannel::job_frame() const {
    return "{\"binding\":\""+binding_+"\",\"kind\":\"capture-job\",\"sequence\":\""+std::to_string(sequence_)+"\",\"version\":1}";
}
std::optional<CaptureJob> HelperCaptureChannel::request_capture_job() {
    if(job_attempted_||side_!=Side::Helper||!current()){revoke();return {};}
    job_attempted_=true;
    try {
        std::string response,error;auto wait=remaining();
        if(!wait||!pipe_->send_line(job_frame(),wait,error)||!current()){revoke();return {};}
        wait=remaining();
        if(!wait||!pipe_->receive_line(response,wait,error)||!current()){revoke();return {};}
        const auto prefix=job_frame().substr(0,job_frame().size()-1)+",\"hex\":\"";
        if(!response.starts_with(prefix)||!response.ends_with("\"}")||response.size()<prefix.size()+2){revoke();return {};}
        auto job=snapshot::copy_detail::decode_capture_job(std::string_view(response).substr(prefix.size(),response.size()-prefix.size()-2));
        if(!job||!current()){revoke();return {};}
        ++sequence_;return job;
    }catch(...){revoke();return {};}
}
bool HelperCaptureChannel::serve_capture_job(const CaptureJob& job,const std::function<bool()>& held) {
    if(job_attempted_||side_!=Side::Controller||!current()){revoke();return false;}
    job_attempted_=true;
    try {
        const auto seq=sequence_;auto payload=snapshot::copy_detail::encode_capture_job(job);
        if(!payload||!held||!held()||!current()||sequence_!=seq){revoke();return false;}
        std::string request,error;auto wait=remaining();
        if(!wait||!pipe_->receive_line(request,wait,error)||!current()||request!=job_frame()||!held()||!current()||sequence_!=seq){revoke();return false;}
        auto response=request.substr(0,request.size()-1)+",\"hex\":\""+*payload+"\"}";
        wait=remaining();
        if(!wait||!pipe_->send_line(response,wait,error)||!current()||!held()||!current()||sequence_!=seq){revoke();return false;}
        ++sequence_;return true;
    }catch(...){revoke();return false;}
}
namespace {
std::string failure_hex(std::uint32_t value) {
    constexpr char digits[]="0123456789abcdef";std::string text(8,'0');
    for(int i=7;i>=0;--i){text[i]=digits[value&15];value>>=4;}return text;
}
bool parse_failure_number(std::string_view text,std::uint32_t& value) {
    if(text.size()!=8)return false;value=0;
    for(const char c:text){if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
        value=(value<<4)|static_cast<unsigned>(c<='9'?c-'0':c-'a'+10);}
    return true;
}
}
std::string HelperCaptureChannel::failure_frame() const {
    return "{\"binding\":\""+binding_+"\",\"kind\":\"capture-failed\",\"sequence\":\""+
        std::to_string(sequence_)+"\",\"version\":1,\"detail\":\"";
}
bool HelperCaptureChannel::report_capture_failure(std::uint32_t stage,std::uint32_t hresult,
        std::uint32_t file_error,std::uint32_t native_error) {
    if(side_!=Side::Helper||!current()||stage>=14||file_error>15||!hresult)return false;
    try {std::string error;const auto wait=remaining();
        const bool sent=wait&&pipe_->send_line(failure_frame()+failure_hex(stage)+failure_hex(hresult)+
            failure_hex(file_error)+failure_hex(native_error)+"\"}",std::min(wait,1000U),error);
        // Keep the owned process alive until the controller consumes the failure
        // and closes its pipe. Any input is ignored; no ACK can qualify success.
        if(sent){std::string ignored;const auto drain=remaining();
            if(drain)(void)pipe_->receive_line(ignored,std::min(drain,1000U),error);}
        revoke();return sent;
    }catch(...){revoke();return false;}
}
bool HelperCaptureChannel::serve_capture_step(const std::function<bool(std::string_view)>& accept,const std::function<bool()>& held,
        const std::function<bool(std::string_view)>& snapshot_point) {
    if(side_!=Side::Controller||!current()){revoke();return false;}
    try {
        const auto seq=sequence_;
        if(!accept||!held||!held()||!current()||sequence_!=seq){revoke();return false;}
        std::string request,error;auto wait=remaining();
        if(!wait||!pipe_->receive_line(request,wait,error)||!current()||!held()||!current()||sequence_!=seq){revoke();return false;}
        const auto failurePrefix=failure_frame();
        if(request.starts_with(failurePrefix)) {
            std::uint32_t stage{},hr{},file{},native{};
            const auto detail=std::string_view(request).substr(failurePrefix.size());
            if(detail.size()==34&&detail.ends_with("\"}")&&
               parse_failure_number(detail.substr(0,8),stage)&&stage<14&&
               parse_failure_number(detail.substr(8,8),hr)&&hr&&
               parse_failure_number(detail.substr(16,8),file)&&file<=15&&
               parse_failure_number(detail.substr(24,8),native)) {
                constexpr const char* stages[]={"initial","initialize","start-set","add-volume","begin-create","drain",
                    "inspect","capture","abort","delete","confirm-absent","release","done","retained"};
                if(stage<14)failure_detail_="vss-stage="+std::string(stages[stage])+"; hresult=0x"+failure_hex(hr)+
                    "; file-error="+std::to_string(file)+"; native=0x"+failure_hex(native);
            }
            revoke();return false;
        }
        std::string response;
        if(request==frame(false))response=frame(true);
        else if(request.starts_with(snapshot_point_frame(false)+",\"receipt\":\"")) {
            const auto prefix=snapshot_point_frame(false)+",\"receipt\":\"";
            if(point_attempted_||copy_phase_->load()||!snapshot_point||request.size()!=prefix.size()+187||!request.ends_with("\"}")){
                revoke();return false;
            }
            point_attempted_=true;
            const auto receipt=std::string_view(request).substr(prefix.size(),185);
            if(!valid_snapshot_point(receipt)||!snapshot_point(receipt)||!current()||!held()||!current()||sequence_!=seq){revoke();return false;}
            response=snapshot_point_frame(true)+"}";
            // Keep the original deadline through the entire ACK write. Only a
            // successful write permits this channel's resource phase to change.
            wait=remaining();
            if(!wait||!pipe_->send_line(response,wait,error)||!current()||sequence_!=seq){revoke();return false;}
            copy_phase_->store(true);++sequence_;
            if(!current()||!held()||!current()){revoke();return false;}
            return true;
        } else {
            if(job_attempted_&&!copy_phase_->load()){revoke();return false;}
            const auto prefix=resource_frame_prefix(false)+",\"hex\":\"";
            if(!request.starts_with(prefix)||!request.ends_with("\"}")||request.size()<prefix.size()+2){revoke();return false;}
            auto bytes=snapshot::copy_detail::decode_resource_block(std::string_view(request).substr(prefix.size(),request.size()-prefix.size()-2));
            if(!bytes||!accept(*bytes)||!current()||!held()||!current()||sequence_!=seq){revoke();return false;}
            response=resource_frame_prefix(true)+"}";
        }
        wait=remaining();
        if(!wait||!pipe_->send_line(response,wait,error)||!current()||!held()||!current()||sequence_!=seq){revoke();return false;}
        ++sequence_;return true;
    }catch(...){revoke();return false;}
}
}

namespace stsync::desktop {
namespace {
std::string point_hex(const detail::VssIdentifier& id){
    constexpr char hex[]="0123456789abcdef";std::string value;
    for(auto b:id){value+=hex[b>>4];value+=hex[b&15];}return value;
}
bool valid_snapshot_point(std::string_view token){
    if(token.size()!=185||token[86]!=':'||token[119]!=':'||token[152]!=':'||!parse_identity(std::string(token.substr(0,86))))return false;
    for(const auto offset:{87U,120U,153U}){
        bool nonzero=false;
        for(char c:token.substr(offset,32)){if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;nonzero|=c!='0';}
        if(!nonzero)return false;
    }
    return true;
}
}
bool snapshot_point_matches_source(std::string_view token,const snapshot::SourceDirectoryIdentity& source){
    return valid_snapshot_point(token)&&snapshot::valid_source_directory_identity(source)&&
        token.substr(0,86)==identity_token(source);
}
std::string HelperCaptureChannel::snapshot_point_frame(bool acknowledgement) const {
    return "{\"binding\":\""+binding_+"\",\"kind\":\""+(acknowledgement?"snapshot-point-ack":"snapshot-point")+
        "\",\"sequence\":\""+std::to_string(sequence_)+"\",\"version\":1";
}
bool HelperCaptureChannel::announce_snapshot_point(const detail::VssSnapshotExpectation& point,const snapshot::SourceDirectoryIdentity& source){
    if(point_attempted_||copy_phase_->load()||side_!=Side::Helper||!current()){revoke();return false;}
    point_attempted_=true;
    try {
        auto normalized=source;normalized.volume_guid_root=point.original_volume;
        if(!snapshot::same_source_directory_identity(normalized,source)){revoke();return false;}
        const auto receipt=identity_token(source)+":"+point_hex(point.snapshot)+":"+point_hex(point.snapshot_set)+":"+point_hex(point.provider);
        if(!snapshot_point_matches_source(receipt,source)){revoke();return false;}
        const auto request=snapshot_point_frame(false)+",\"receipt\":\""+receipt+"\"}";
        const auto response_expected=snapshot_point_frame(true)+"}";
        std::string response,error;auto wait=remaining();
        if(!wait||!pipe_->send_line(request,wait,error)||!current()){revoke();return false;}
        wait=remaining();
        if(!wait||!pipe_->receive_line(response,wait,error)||!current()||response!=response_expected){revoke();return false;}
        copy_phase_->store(true);++sequence_;return current();
    }catch(...){revoke();return false;}
}
}
