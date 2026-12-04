#include "runtime/paired_whole_scan.hpp"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <QThread>
#include <QUuid>
#include "engine/paired_sync_history.hpp"

namespace stsync::desktop {
namespace p=protocol;
namespace m=material;
namespace {
std::string new_id() { return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(); }
std::vector<p::PairedWholeRow> rows(const PairedManifest& manifest) {
    std::vector<p::PairedWholeRow> result;
    for (const auto& row:manifest.entries) result.push_back({row.path,row.digest,row.size_bytes});
    return result;
}
QString short_error(std::string_view why) {
    if (why=="quota_exceeded") return QStringLiteral("同步范围超出限制（ST-E4006）");
    if (why=="storage_unavailable") return QStringLiteral("存储暂不可用（ST-E4007）");
    if (why=="result_pending") return QStringLiteral("结果尚待核对（ST-E4004）");
    if (why=="runtime_active") return QStringLiteral("请先保存并关闭酒馆（ST-E3005）");
    if (why=="scope_changed") return QStringLiteral("手机端未开启同步授权或实例已更换，请在手机「设备 → 当前电脑」中开启「允许同步内置酒馆」后重试（ST-E2002）");
    return QStringLiteral("同步范围已变化（ST-E4008）");
}
} // namespace

PairedWholeScan::PairedWholeScan(QObject* parent):QObject(parent) {
    timeout_.setSingleShot(true);
    connect(&timeout_,&QTimer::timeout,this,[this]{fail(QStringLiteral("连接或操作超时（ST-E1002）"));});
}
PairedWholeScan::~PairedWholeScan() { if (cancelled_) cancelled_->store(true); }
bool PairedWholeScan::active() const {
    return phase_!=Phase::kIdle && phase_!=Phase::kReady;
}
void PairedWholeScan::fail(QString error) {
    timeout_.stop();
    if (cancelled_) cancelled_->store(true);
    expected_.clear(); session_.clear(); phase_=Phase::kIdle;
    local_.reset(); observation_.reset(); remote_.clear();
    auto scan=std::move(scanDone_); auto result=std::move(resultDone_);
    if (scan) scan(std::nullopt,error);
    else if (result) result(std::nullopt,error);
}
void PairedWholeScan::cancel() {
    fail(QStringLiteral("操作已取消（ST-E2003）"));
}
p::PairedWholeMessage PairedWholeScan::message(p::PairedWholeOp op) const {
    p::PairedWholeMessage result;
    result.op=op; result.id=new_id(); result.job=request_.job;
    result.generation=request_.generation; result.binding=binding_;
    return result;
}
bool PairedWholeScan::send(p::PairedWholeMessage frame) {
    if (!session_ || session_->peer_id()!=peer_ || !request_.current || !request_.current()) return false;
    expected_=frame.id;
    return session_->send_paired_whole(std::move(frame));
}

bool PairedWholeScan::begin(NativeSession& session,Request request,ScanResult done) {
    if (active() || !done || !request.current || !request.current() || !session.can_paired_whole()) return false;
    request_=std::move(request);scanDone_=std::move(done);
    session_=&session; peer_=session.peer_id(); binding_={request_.pcMapping,request_.pcRoot,{},{}};
    local_.reset(); observation_.reset();
    cancelled_=std::make_shared<std::atomic_bool>(false); phase_=Phase::kRosterDisk;
    auto root=request_.absoluteDataRoot; auto guard=request_.current; auto stop=cancelled_;
    auto result=std::make_shared<std::optional<m::PairedAccountRoster>>();
    auto why=std::make_shared<std::string>();
    auto* worker=QThread::create([root,guard,stop,result,why] {
        *result=m::native_paired_roster(root,[&]{return !stop->load()&&guard();},why.get());
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[this,stop,result,why] {
        if (stop!=cancelled_ || stop->load() || phase_!=Phase::kRosterDisk) return;
        if (!*result || (*result)->handles.size()>p::kPairedWholeRosterLimit) {
            const QString detail = why->empty()
                ? QStringLiteral("实例账号资料不可用（ST-E4008）")
                : QStringLiteral("实例账号资料不可用（ST-E4008：%1）").arg(QString::fromStdString(*why));
            fail(detail); return;
        }
        roster_=std::move(**result);
        auto request=message(p::PairedWholeOp::kOpen); request.accounts=roster_.handles;
        phase_=Phase::kRosterWire;
        if (!send(std::move(request))) fail(QStringLiteral("同步连接已断开"));
    });
    timeout_.start(120000); worker->start(); return true;
}

bool PairedWholeScan::rescan(ScanResult done) {
    if (phase_!=Phase::kReady || !done || !session_ || !request_.current()) return false;
    scanDone_=std::move(done);
    scan(); return true;
}

void PairedWholeScan::scan() {
    phase_=Phase::kScanning;
    local_.reset(); remote_.clear(); remoteIdentity_.clear(); remoteComplete_=false;
    total_=held_=0; observation_.reset();
    auto scanMsg = message(p::PairedWholeOp::kScan);
    scanMsg.includeCache = request_.includeCache;
    if (!send(std::move(scanMsg))) {fail(QStringLiteral("同步连接已断开（ST-E1001）"));return;}
    auto root=request_.absoluteDataRoot; auto guard=request_.current; auto stop=cancelled_;
    auto localRoster=roster_; auto accounts=matched_; const bool includeCache = request_.includeCache;
    auto result=std::make_shared<m::PairedInventoryResult>();
    auto* worker=QThread::create([root,guard,stop,localRoster,accounts,includeCache,result] {
        *result=m::native_paired_inventory(root,localRoster,accounts,[&]{return !stop->load()&&guard();},includeCache);
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[this,stop,result] {
        if (stop!=cancelled_ || stop->load() || phase_!=Phase::kScanning) return;
        if (!result->inventory) {
            QString localErr;
            switch (result->error) {
            case m::PairedInventoryError::kBound:
                localErr = QStringLiteral("电脑端待同步内容超出限制（ST-E4006）"); break;
            case m::PairedInventoryError::kUnsafeName:
                localErr = QStringLiteral("电脑端酒馆目录包含不支持的特殊文件名（ST-E4007）"); break;
            case m::PairedInventoryError::kChanged:
                localErr = QStringLiteral("扫描期间电脑端酒馆目录发生变化，请确认酒馆已停止后重试（ST-E3005）"); break;
            default:
                localErr = QStringLiteral("电脑端酒馆目录扫描未完成，请检查目录权限与文件完整性（ST-E4008）"); break;
            }
            fail(localErr);
            return;
        }
        local_=std::move(*result);
        finishScanIfReady();
    });
    timeout_.start(30*60*1000); worker->start();
}

void PairedWholeScan::finishScanIfReady() {
    if (!local_ || !remoteComplete_ || phase_!=Phase::kScanning) return;
    if (!session_ || !request_.current()) {fail(QStringLiteral("同步范围已变化（ST-E4008）"));return;}
    const auto peer=peer_.toStdString();
    const PairedSyncRoots roots{binding_.pcMapping,binding_.pcRoot,binding_.pcRoot,
        binding_.phoneMapping,binding_.phoneRoot,binding_.phoneRoot};
    const auto scope=paired_sync_scope_id(peer,roots);
    auto pc=pairedManifestFromInventory(binding_.pcRoot,scope,*local_);
    PairedManifest phone;
    phone.rootId=binding_.phoneRoot; phone.scopeId=scope; phone.complete=true;
    phone.portablePolicy=kPairedPortablePolicy; phone.heldItems=held_;
    for (const auto& row:remote_) phone.entries.push_back({row.path,true,row.size,row.digest,0});
    const auto digest=p::paired_whole_inventory_id(binding_,false,matched_,rows(pc),static_cast<std::uint32_t>(pc.heldItems));
    if (scope.empty() || digest.empty()) {fail(QStringLiteral("同步清单未通过复核（ST-E4002）"));return;}
    observation_=Observation{binding_,scope,matched_,std::move(pc),std::move(phone),digest,remoteIdentity_};
    timeout_.stop();phase_=Phase::kReady;expected_.clear();
    auto done=std::move(scanDone_);
    if (done) done(observation_,{});
}

bool PairedWholeScan::seal(const Observation& observation,bool partial,Result done) {
    if (phase_!=Phase::kReady || !done || !observation_ ||
        observation.binding!=binding_ || observation.pcIdentity!=observation_->pcIdentity ||
        observation.phoneIdentity!=observation_->phoneIdentity) return false;
    auto command=message(p::PairedWholeOp::kSeal);
    command.pcFinal=observation_->pcIdentity;command.phoneFinal=observation_->phoneIdentity;
    command.outcome=partial?"partial":"complete";expectedOutcome_=command.outcome;
    phase_=Phase::kSealing;
    resultDone_=std::move(done);
    if (!send(std::move(command))) {fail(QStringLiteral("同步连接已断开"));return false;}
    timeout_.start(30*60*1000);
    return true;
}

bool PairedWholeScan::query(NativeSession& session,const Request& request,
                          const p::PairedWholeBinding& binding,Result done) {
    if (active() || !done || !session.can_paired_whole() || !request.current || !request.current() ||
        binding.pcMapping!=request.pcMapping || binding.pcRoot!=request.pcRoot) return false;
    session_=&session; peer_=session.peer_id(); request_=request; binding_=binding;
    phase_=Phase::kQuerying; resultDone_=std::move(done);
    if (!send(message(p::PairedWholeOp::kResultQuery))) {fail(QStringLiteral("同步连接已断开"));return false;}
    timeout_.start(120000);
    return true;
}

void PairedWholeScan::onControl(const p::PairedWholeMessage& frame) {
    if (!session_ || frame.id!=expected_ || frame.job!=request_.job ||
        frame.generation!=request_.generation || frame.binding.pcMapping!=binding_.pcMapping ||
        frame.binding.pcRoot!=binding_.pcRoot) return;
    if (!request_.current()) {fail(QStringLiteral("同步范围已变化"));return;}
    if (frame.op==p::PairedWholeOp::kReject) {fail(short_error(frame.reason));return;}
    if (phase_==Phase::kRosterWire && frame.op==p::PairedWholeOp::kRoster) {
        binding_=frame.binding;
        matched_.clear();
        std::set_intersection(roster_.handles.begin(),roster_.handles.end(),frame.accounts.begin(),
            frame.accounts.end(), std::back_inserter(matched_));
        scan(); return;
    }
    if (frame.binding!=binding_) {fail(QStringLiteral("同步范围已变化"));return;}
    if (phase_==Phase::kScanning && frame.op==p::PairedWholeOp::kPage && !remoteComplete_) {
        if (frame.offset!=remote_.size() || (frame.offset && (frame.total!=total_ || frame.held!=held_ ||
            frame.snapshot!=remoteIdentity_))) {fail(QStringLiteral("同步清单页不一致"));return;}
        total_=frame.total;held_=frame.held;remoteIdentity_=frame.snapshot;
        remote_.insert(remote_.end(),frame.entries.begin(),frame.entries.end());
        if (remote_.size()<total_) {
            auto more=message(p::PairedWholeOp::kScan);
            more.snapshot=remoteIdentity_;more.offset=static_cast<std::uint32_t>(remote_.size());
            if (!send(std::move(more))) fail(QStringLiteral("同步连接已断开"));
            return;
        }
        if (p::paired_whole_inventory_id(binding_,true,matched_,remote_,held_)!=remoteIdentity_) {
            fail(QStringLiteral("同步清单未通过复核"));return;
        }
        remoteComplete_=true;
        finishScanIfReady();
        return;
    }
    if ((phase_==Phase::kSealing || phase_==Phase::kQuerying) && frame.op==p::PairedWholeOp::kResult) {
        if (phase_==Phase::kSealing && (!observation_||frame.pcFinal!=observation_->pcIdentity||
            frame.phoneFinal!=observation_->phoneIdentity||frame.outcome!=expectedOutcome_)) { fail(QStringLiteral("结果尚待核对（ST-E4004）"));return;}
        timeout_.stop(); expected_.clear(); phase_=Phase::kReady;
        auto done=std::move(resultDone_); if (done) done(frame,{});
        return;
    }
    fail(QStringLiteral("同步消息状态无效"));
}
} // namespace stsync::desktop
