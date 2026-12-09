#include "runtime/paired_whole_job.hpp"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QThread>
#include <QUuid>

#include "engine/baseline_store.hpp"
#include "engine/paired_sync_history.hpp"
#include "engine/toolchain.hpp"
#include "stsync/material/paired_group.hpp"

namespace stsync::desktop {
namespace p=protocol;
namespace c=core;
namespace m=material;
namespace {
std::string id() {return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();}
std::optional<p::PairedSyncContent> wire(const c::EntrySnapshot& value) {
    if(!value.has_identity())return {};
    return p::PairedSyncContent{value.content.size_bytes,value.content.digest.qualified()};
}
c::ContentId native(const p::PairedSyncContent& value) {
    return {value.size,c::ContentDigest::from_hex(value.digest.substr(7)),0};
}
bool copy(PairedPlanAction action) {return action==PairedPlanAction::kToPc||action==PairedPlanAction::kToPhone;}
bool eligible(std::string_view path) {
    const auto route=m::paired_account_path(path);
    return route&&(route->route==m::PairedMaterialRoute::kCopy||route->route==m::PairedMaterialRoute::kSettings||
                   route->route==m::PairedMaterialRoute::kOpenAiPreset||route->route==m::PairedMaterialRoute::kGroup);
}
bool group_definition(std::string_view path) {
    const auto route=m::paired_account_path(path);
    return route&&route->route==m::PairedMaterialRoute::kGroup&&route->relative.starts_with("groups/");
}
bool group_related(std::string_view path) {
    const auto route=m::paired_account_path(path);
    return route&&route->route==m::PairedMaterialRoute::kGroup;
}
bool recognized(std::string_view path) {
    const auto route=m::paired_account_path(path);
    return route&&route->route!=m::PairedMaterialRoute::kHeld&&route->route!=m::PairedMaterialRoute::kPrivate;
}
p::JsonValue text(std::string_view value) {return p::JsonValue::string(std::string(value));}
p::JsonValue content(const c::ContentId& value) {
    return p::JsonValue::array({text(value.digest.qualified()),text(std::to_string(value.size_bytes))});
}
bool save(const QString& name,const p::JsonValue& j) {
    const auto encoded=p::write_canonical(j);
    if(encoded.size()>(32u<<20))return false;
    QSaveFile file(name);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly)&&
        file.write(encoded.data(),static_cast<qint64>(encoded.size()))==static_cast<qint64>(encoded.size())&&file.commit();
}
constexpr std::size_t kMaxLocalRecord=32u<<20;
std::optional<p::JsonValue> load(const QString& path,std::size_t cap=32768) {
    QFile f(path);
    if(QFileInfo(path).isSymLink()||!f.open(QIODevice::ReadOnly)||f.size()<0||
       static_cast<std::size_t>(f.size())>cap)return {};
    const auto data=f.read(static_cast<qint64>(cap)+1);
    return p::parse_json(std::string_view(data.constData(),data.size()),nullptr,{cap,48,8192});
}
std::string field(const p::JsonValue& json,std::string_view key) {
    const auto* value=json.find(key);
    return value&&value->is_string()?std::string(value->as_string()):std::string{};
}
bool uuid(std::string_view string) {
    const auto q=QUuid(QString::fromStdString(std::string(string)));
    return !q.isNull()&&q.toString(QUuid::WithoutBraces).toStdString()==string;
}
bool digest(std::string_view text) {
    return text.size()==64&&std::all_of(text.begin(),text.end(),[](char c){
        return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
QString hash(const c::Baseline& baseline) {
    return QString::fromStdString(c::ContentDigest::from_bytes(p::write_canonical(baseline_to_json(baseline))).hex);
}
} // namespace

PairedWholeJob::PairedWholeJob(QObject* parent):QObject(parent),scanner_(this),transfer_(this) {}
PairedWholeJob::~PairedWholeJob() {if(stop_)stop_->store(true); if(writer_)writer_->wait();}
bool PairedWholeJob::attach(NativeSession& session,Scope scope,View report) {
    if(!scope.current||!report||scope.mapping.empty()||scope.root.empty()||
        !QDir::isAbsolutePath(scope.privateDirectory)||!QDir().mkpath(scope.privateDirectory)||
        QFileInfo(scope.privateDirectory).isSymLink())return false;
    if(!job_.empty()&&(scope.mapping!=scope_.mapping||scope.root!=scope_.root||session.peer_id()!=peer_))return false;
    const bool scopeChanged = scope.privateDirectory != scope_.privateDirectory ||
                              scope.mapping != scope_.mapping ||
                              scope.root != scope_.root ||
                              session.peer_id() != peer_;
    session_=&session;scope_=std::move(scope);view_=std::move(report);peer_=session.peer_id();
    if(!journal_ || scopeChanged) {
        journal_ = std::make_unique<PairedSyncJournal>(scope_.privateDirectory);
    }
    QPointer<PairedWholeJob> self(this);
    session.set_paired_file_endpoint([self](const auto& frame){if(self)self->transfer_.onControl(frame);});
    session.set_paired_whole_endpoint([self]{return self&&!self->peer_.isEmpty();},
        [self](const auto& frame){if(self)self->scanner_.onControl(frame);});
    view(job_.empty()?PairedSyncPhase::kReady:PairedSyncPhase::kRetry);
    return true;
}
void PairedWholeJob::view(PairedSyncPhase phase,QString message) {
    phase_=phase;
    if(!view_)return;
    PairedSyncViewState state;
    state.phase=phase;state.operationId=QString::fromStdString(job_);state.message=std::move(message);
    state.canStart=phase==PairedSyncPhase::kReady||phase==PairedSyncPhase::kCompleted;
    state.canCancel=phase==PairedSyncPhase::kConflicts||phase==PairedSyncPhase::kChecking||
                    phase==PairedSyncPhase::kApplying;
    if(phase==PairedSyncPhase::kConflicts)for(const auto& row:plan_.items)
        if(row.action==PairedPlanAction::kConflict&&eligible(row.path))
            state.conflictPaths.push_back(QString::fromStdString(row.path));
    view_(state);
}
QString PairedWholeJob::taskDirectory() const {
    return QDir(scope_.privateDirectory).filePath(QString::fromStdString(job_));
}
bool PairedWholeJob::activeStage() const {return !job_.empty()&&session_&&scope_.current&&scope_.current();}
bool PairedWholeJob::start() {
    if(writer_||!session_||!session_->can_paired_whole()||!scope_.current()||
       (!job_.empty()&&phase_!=PairedSyncPhase::kCompleted))return false;
    if(QFileInfo::exists(QDir(scope_.privateDirectory).filePath(QStringLiteral("active.json")))) {
        if(!restorePlan()) {view(PairedSyncPhase::kBlocked,QStringLiteral("上次同步仍待核对"));return false;}
        view(PairedSyncPhase::kRetry);
        return retry();
    }
    QString error;
    const auto next=journal_->reserve_generation(&error);
    if(!next){view(PairedSyncPhase::kBlocked,error);return false;}
    job_=id();generation_=*next;stop_=std::make_shared<std::atomic_bool>(false);
    const auto stopped=stop_;const auto authorization=scope_.current;
    view(PairedSyncPhase::kChecking);
    files_.clear();start_.reset();final_.reset();staged_=applied_=0;
    partial_=applying_=queried_=sealing_=groupsPublished_=false;
    intendedHistory_.reset();
    if(!scanner_.begin(*session_,{job_,generation_,scope_.mapping,scope_.root,scope_.absoluteDataRoot,
       scope_.includeCache,[stopped,authorization]{return !stopped->load()&&authorization();}},
       [this](auto observed,auto failure){readInitial(std::move(observed),std::move(failure));})) {
        const QString reason = (!session_ || !session_->can_paired_whole())
                                   ? QStringLiteral("会话未就绪或对端未授权")
                                   : QStringLiteral("扫描器忙或资料根不可访问");
        job_.clear();view(PairedSyncPhase::kBlocked,QStringLiteral("同步范围不可用：%1").arg(reason));return false;
    }
    return true;
}
void PairedWholeJob::readInitial(std::optional<Observation> observed,QString error) {
    if(!observed){retryable(error);return;}
    start_=std::move(observed);
    history_=std::make_unique<BaselineStore>(path_from_utf8(scope_.privateDirectory.toStdString()),start_->scope);
    std::string why;
    baseline_=history_->load("paired-whole-v1",peer_.toStdString(),&why);
    baseFingerprint_=hash(baseline_);
    const PairedPlanBinding bound{"paired-whole-v1",peer_.toStdString(),start_->scope,
        start_->binding.pcRoot,start_->binding.phoneRoot};
    plan_=planPairedSync(bound,start_->pc,start_->phone,baseline_);
    if(!why.empty()||!plan_.ok()){retryable(QStringLiteral("同步清单未通过复核"));return;}
    partial_=start_->pc.heldItems||start_->phone.heldItems;
    for(const auto& item:plan_.items)if(item.action==PairedPlanAction::kConflict&&eligible(item.path)){
        view(PairedSyncPhase::kConflicts);return;
    }
    prepare();
}
void PairedWholeJob::choose(const QString& planId,const QHash<QString,bool>& choices) {
    if(phase_!=PairedSyncPhase::kConflicts||planId.toStdString()!=job_)return;
    auto ready=plan_;
    qsizetype count=0;
    for(const auto& item:plan_.items)if(item.action==PairedPlanAction::kConflict&&eligible(item.path)) {
        const auto path=QString::fromStdString(item.path);
        if(!choices.contains(path)||!resolvePairedConflict(ready,item.path,choices[path]))return;
        ++count;
    }
    if(count!=choices.size())return;
    plan_=std::move(ready);prepare();
}
void PairedWholeJob::prepare() {
    if(!activeStage()||!start_||!pairedProjectionFits(plan_,baseline_,eligible)) {
        retryable(QStringLiteral("同步范围超出限制（ST-E4006）"));return;
    }
    const auto& scope=start_->binding;
    files_.clear();
    for(const auto& item:plan_.items) {
        if(item.action==PairedPlanAction::kUnchanged)continue;
        if(!copy(item.action)||!eligible(item.path)){partial_=true;continue;}
        const bool toPhone=item.action==PairedPlanAction::kToPhone;
        const auto incoming=wire(toPhone?item.local:item.remote);
        const auto before=wire(toPhone?item.remote:item.local);
        const auto route=m::paired_account_path(item.path);
        if(!incoming||!route){retryable(QStringLiteral("同步清单未通过复核"));return;}
        if(!before&&(route->route==m::PairedMaterialRoute::kSettings||route->route==m::PairedMaterialRoute::kOpenAiPreset)){
            partial_=true;continue;
        }
        File operation;
        operation.binding={id(),job_,generation_,toPhone?scope.pcMapping:scope.phoneMapping,
            toPhone?scope.pcRoot:scope.phoneRoot,toPhone?scope.phoneMapping:scope.pcMapping,
            toPhone?scope.phoneRoot:scope.pcRoot,item.path,before,incoming};
        operation.toPhone=toPhone;
        operation.source=toPhone?start_->pcIdentity:start_->phoneIdentity;
        files_.push_back(std::move(operation));
    }
    // A group chat may change while its definition does not. Stage the
    // unchanged definition as a proof-only operation in the affected direction;
    // native commit recognizes identical target bytes and does not rewrite it.
    std::set<std::pair<std::string,bool>> touched;
    for(const auto& file:files_) if(group_related(file.binding.path)&&!group_definition(file.binding.path))
        touched.emplace(m::paired_account_path(file.binding.path)->account,file.toPhone);
    for(const auto& row:plan_.items) if(group_definition(row.path)&&
        row.action==PairedPlanAction::kUnchanged&&c::same_observed_content(row.local,row.remote)) {
        const auto account=std::string(m::paired_account_path(row.path)->account);
        for(const bool toPhone:{false,true}) if(touched.contains({account,toPhone})) {
            File proof;
            proof.binding={id(),job_,generation_,toPhone?scope.pcMapping:scope.phoneMapping,
                toPhone?scope.pcRoot:scope.phoneRoot,toPhone?scope.phoneMapping:scope.pcMapping,
                toPhone?scope.phoneRoot:scope.pcRoot,row.path,wire(row.local),wire(row.remote)};
            proof.toPhone=toPhone;proof.source=toPhone?start_->pcIdentity:start_->phoneIdentity;
            files_.push_back(std::move(proof));
        }
    }
    std::vector<std::string> pcTargets;
    pcTargets.reserve(start_->pc.entries.size()+files_.size());
    for(const auto& row:start_->pc.entries)pcTargets.push_back(row.path);
    for(const auto& file:files_)if(!file.toPhone)pcTargets.push_back(file.binding.path);
    if(!m::native_paired_target_names(pcTargets)) {
        retryable(QStringLiteral("目标文件名冲突"));return;
    }
    if(files_.size()>4096){retryable(QStringLiteral("同步范围超出限制（ST-E4006）"));return;}
    if(!QDir().mkpath(taskDirectory())){retryable(QStringLiteral("存储暂不可用（ST-E4007）"));return;}
    view(PairedSyncPhase::kApplying);
    stageNext();
}
bool PairedWholeJob::persistPlan() const {
    if(!start_)return false;
    p::JsonArray items;
    for(const auto& file:files_) {
        p::ControlEnvelope envelope;envelope.session_id="record";envelope.request_id="record";
        envelope.task_id=file.binding.operation_id;
        auto wire=p::paired_sync_to_json({envelope,p::PairedSyncOp::kStage,p::PairedSyncOp::kDescribe,
            file.binding,p::PairedSyncStatus::kNone,{}});
        if(wire.is_null())return false;
        p::JsonArray refs;
        for(const auto& ref:file.dependencies)refs.push_back(p::JsonValue::array({text(ref.path),text(ref.digest),text(std::to_string(ref.size))}));
        items.push_back(p::JsonValue::array({*wire.find("paired_sync"),text(file.source),
            p::JsonValue::boolean(file.toPhone),p::JsonValue::boolean(file.applied),
            p::JsonValue::boolean(file.held),p::JsonValue::boolean(file.groupAllowed),p::JsonValue::array(std::move(refs))}));
    }
    if(!save(QDir(taskDirectory()).filePath(QStringLiteral("plan.json")),p::JsonValue::object({
        {"peer",text(peer_.toStdString())},{"scope",text(start_->scope)},{"job",text(job_)},
        {"pcMapping",text(start_->binding.pcMapping)},{"pcRoot",text(start_->binding.pcRoot)},
        {"phoneMapping",text(start_->binding.phoneMapping)},{"phoneRoot",text(start_->binding.phoneRoot)},
        {"generation",text(std::to_string(generation_))},{"groups",p::JsonValue::boolean(groupsPublished_)},
        {"partial",p::JsonValue::boolean(partial_)},{"base",text(baseFingerprint_.toStdString())},
        {"items",p::JsonValue::array(std::move(items))}})))return false;
    return save(QDir(scope_.privateDirectory).filePath(QStringLiteral("active.json")),p::JsonValue::object({
        {"job",text(job_)},{"scope",text(start_->scope)}}));
}
bool PairedWholeJob::restorePlan() {
    const auto active=load(QDir(scope_.privateDirectory).filePath(QStringLiteral("active.json")));
    if(!active||!active->is_object())return false;
    const auto job=field(*active,"job");
    if(!uuid(job))return false;
    const auto folder=QDir(scope_.privateDirectory).filePath(QString::fromStdString(job));
    if(QFileInfo(folder).isSymLink())return false;
    const auto stored=load(QDir(folder).filePath(QStringLiteral("plan.json")),kMaxLocalRecord);
    if(!stored||!stored->is_object()||field(*stored,"job")!=job||
        field(*stored,"peer")!=peer_.toStdString()||field(*stored,"scope")!=field(*active,"scope"))return false;
    Observation initial;
    initial.binding={field(*stored,"pcMapping"),field(*stored,"pcRoot"),
        field(*stored,"phoneMapping"),field(*stored,"phoneRoot")};
    if(initial.binding.pcMapping!=scope_.mapping||initial.binding.pcRoot!=scope_.root)return false;
    initial.scope=paired_sync_scope_id(peer_.toStdString(),{
        initial.binding.pcMapping,initial.binding.pcRoot,initial.binding.pcRoot,
        initial.binding.phoneMapping,initial.binding.phoneRoot,initial.binding.phoneRoot});
    if(initial.scope.empty()||field(*stored,"scope")!=initial.scope)return false;
    const auto generation=p::json_int64(stored->find("generation"),-1);
    const auto* items=stored->find("items");
    const auto* groups=stored->find("groups");
    const auto* partial=stored->find("partial");
    const auto base=field(*stored,"base");
    if(generation<=0||!items||!items->is_array()||items->size()>4096||!groups||!groups->is_bool()||
       !partial||!partial->is_bool()||!digest(base))return false;
    std::vector<File> operations;
    std::set<std::string> seen;
    for(const auto& node:items->as_array()) {
        if(!node.is_array()||node.size()!=7||!node.at(1).is_string()||!digest(node.at(1).as_string())||
            !node.at(2).is_bool()||!node.at(3).is_bool()||!node.at(4).is_bool()||!node.at(5).is_bool()||
            !node.at(6).is_array()||node.at(6).size()>40)return false;
        p::ControlEnvelope envelope;envelope.session_id="record";envelope.request_id="record";
        envelope.task_id=field(node.at(0),"operation_id");
        auto packed=p::to_json(envelope,p::MessageType::kTaskStatus).as_object();
        packed.emplace_back("paired_sync",node.at(0));
        p::PairedSyncMessage parsed;
        if(!p::paired_sync_from_json(p::JsonValue::object(std::move(packed)),p::MessageType::kTaskStatus,parsed)||
            parsed.op!=p::PairedSyncOp::kStage||!parsed.binding.content||
            parsed.binding.job_id!=job||parsed.binding.generation!=static_cast<std::uint64_t>(generation)||
            !eligible(parsed.binding.path)||!seen.insert(parsed.binding.operation_id).second)return false;
        File file;
        file.binding=std::move(parsed.binding);file.source=node.at(1).as_string();file.toPhone=node.at(2).as_bool();
        file.applied=node.at(3).as_bool();file.held=node.at(4).as_bool();file.groupAllowed=node.at(5).as_bool();
        const auto& bindings=initial.binding;
        if(file.binding.mapping_id!=(file.toPhone?bindings.pcMapping:bindings.phoneMapping)||
           file.binding.target_mapping_id!=(file.toPhone?bindings.phoneMapping:bindings.pcMapping)||
           file.binding.source_root_id!=(file.toPhone?bindings.pcRoot:bindings.phoneRoot)||
           file.binding.target_root_id!=(file.toPhone?bindings.phoneRoot:bindings.pcRoot))return false;
        if(!file.toPhone)file.staged=QDir(folder).filePath(
            QString::fromStdString(file.binding.operation_id)+QStringLiteral(".incoming"));
        for(const auto& ref:node.at(6).as_array()) {
            if(!ref.is_array()||ref.size()!=3||!ref.at(0).is_string()||!ref.at(1).is_string())return false;
            const auto size=p::json_int64(&ref.at(2),-1);
            const auto name=std::string(ref.at(0).as_string()),sha=std::string(ref.at(1).as_string());
            if(size<0||!eligible(name)||!sha.starts_with("sha256:")||!digest(std::string_view(sha).substr(7)))return false;
            file.dependencies.push_back({name,sha,static_cast<std::uint64_t>(size)});
        }
        operations.push_back(std::move(file));
    }
    auto history=std::make_unique<BaselineStore>(path_from_utf8(scope_.privateDirectory.toStdString()),initial.scope);
    std::string failure;
    auto baseline=history->load("paired-whole-v1",peer_.toStdString(),&failure);
    if(!failure.empty())return false;
    std::optional<c::Baseline> after;
    std::optional<Observation> final;
    const auto finalPath=QDir(folder).filePath(QStringLiteral("final-intent.json"));
    if(QFileInfo::exists(finalPath)){
        const auto data=load(finalPath,kMaxLocalRecord);
        if(!data||field(*data,"base")!=base||field(*data,"job")!=job)return false;
        const auto pc=field(*data,"pc"),phone=field(*data,"phone");
        const auto* state=data->find("partial");const auto* historyJson=data->find("after");
        if(!digest(pc)||!digest(phone)||!state||!state->is_bool()||!historyJson)return false;
        after=baseline_from_json(*historyJson);
        if(!after||after->scope_id!=initial.scope||after->mapping_id!="paired-whole-v1"||
           after->device_pair!=peer_.toStdString())return false;
        initial.pcIdentity=pc;initial.phoneIdentity=phone;final=initial;
        if(hash(baseline).toStdString()!=base&&hash(baseline)!=hash(*after))return false;
        partial_=state->as_bool();
    }else{
        if(hash(baseline).toStdString()!=base)return false;
        partial_=partial->as_bool();
    }
    files_=std::move(operations);start_=std::move(initial);final_=std::move(final);
    history_=std::move(history);baseline_=std::move(baseline);intendedHistory_=std::move(after);
    job_=job;generation_=static_cast<std::uint64_t>(generation);baseFingerprint_=QString::fromStdString(base);
    applying_=true;sealing_=final_.has_value();groupsPublished_=groups->as_bool();queried_=false;
    staged_=files_.size();applied_=0;groupIndex_=groupsPublished_?files_.size():0;
    return true;
}
void PairedWholeJob::stageNext() {
    if(!activeStage()){retryable(QStringLiteral("同步连接已断开"));return;}
    if(staged_==files_.size()) {
        prepareGroups();return;
    }
    const auto& file=files_[staged_];
    if(!transfer_.start(*session_,{file.toPhone?PairedWholeTransfer::Mode::kPush:PairedWholeTransfer::Mode::kPull,
        file.binding,file.source,scope_.absoluteDataRoot,taskDirectory(),scope_.current,{}},
        [this](auto result) {
            if(result.status!=QStringLiteral("staged")||!result.error.isEmpty()){retryable(result.error);return;}
            files_[staged_++].staged=result.stagedPath;
            stageNext();
        }))retryable(QStringLiteral("同步暂存尚未就绪"));
}
void PairedWholeJob::prepareGroups() {
    if(!activeStage()||!start_){retryable(QStringLiteral("同步范围已变化"));return;}
    const auto loadManifest=[](const PairedManifest& manifest) {
        m::PairedGroupCatalog out;
        for(const auto& row:manifest.entries)out.emplace(row.path,native({row.size_bytes,row.digest}));
        return out;
    };
    const auto knownPc=loadManifest(start_->pc), knownPhone=loadManifest(start_->phone);
    for(const bool toPhone:{false,true}) {
        auto desired=toPhone?knownPc:knownPhone;
        const auto& destination=toPhone?knownPhone:knownPc;
        m::PairedGroupCatalog staged;
        for(const auto& file:files_)if(file.toPhone==toPhone)
            staged.emplace(file.binding.path,native(*file.binding.content));
        for(auto& file:files_)if(file.toPhone==toPhone&&group_definition(file.binding.path)) {
            const auto source=toPhone?QDir(taskDirectory()).filePath(QString::fromStdString(file.binding.operation_id)+QStringLiteral(".outgoing")):
                file.staged;
            std::string json;
            const auto size=file.binding.content->size;
            const bool read=size<=(16u<<20)&&m::native_paired_read_stage(source.toStdString(),size,scope_.current,
                [&](std::string_view bytes){json+=bytes;return true;});
            const auto plan=read?m::plan_paired_group(file.binding.path,json,desired,destination,staged,true):std::nullopt;
            if(!plan||plan->size()>41){file.held=true;partial_=true;continue;}
            file.groupAllowed=true;
            for(const auto& member:*plan) {
                if(member.path==file.binding.path)continue;
                file.dependencies.push_back({member.path,member.selected.digest.qualified(),member.selected.size_bytes});
                for(auto& dependent:files_)if(dependent.toPhone==toPhone&&dependent.binding.path==member.path&&
                    group_related(member.path)&&!group_definition(member.path))
                    dependent.groupAllowed=true;
            }
            std::sort(file.dependencies.begin(),file.dependencies.end(),[](const auto& a,const auto& b){return a.path<b.path;});
        }
    }
    for(auto& file:files_)if(group_related(file.binding.path)&&!file.groupAllowed)
        {file.held=true;partial_=true;}
    std::stable_sort(files_.begin(),files_.end(),[](const auto& a,const auto& b){
        return group_definition(a.binding.path)<group_definition(b.binding.path);
    });
    if(!persistPlan()){retryable(QStringLiteral("无法保存同步计划"));return;}
    applying_=true;groupIndex_=0;publishGroupNext();
}
void PairedWholeJob::publishGroupNext() {
    if(!activeStage()){retryable(QStringLiteral("同步连接已断开"));return;}
    while(groupIndex_<files_.size()) {
        const auto& item=files_[groupIndex_];
        if(item.toPhone&&(item.held||group_definition(item.binding.path)))break;
        ++groupIndex_;
    }
    if(groupIndex_==files_.size()){
        groupsPublished_=true;
        if(!persistPlan()){retryable(QStringLiteral("无法保存同步计划"));return;}
        applyNext();return;
    }
    const auto& item=files_[groupIndex_];
    if(!transfer_.start(*session_,{item.held?PairedWholeTransfer::Mode::kSkip:PairedWholeTransfer::Mode::kGroup,
        item.binding,item.source,scope_.absoluteDataRoot,taskDirectory(),scope_.current,item.held?
        std::vector<p::PairedWholeRow>{}:item.dependencies},[this](auto result){
            const auto& target=files_[groupIndex_];
            if(result.status!=(target.held?QStringLiteral("held"):QStringLiteral("staged"))||
               !result.error.isEmpty()){retryable(result.error);return;}
            ++groupIndex_;publishGroupNext();
        }))retryable(QStringLiteral("无法核对群组资料"));
}
void PairedWholeJob::applyNext() {
    if(!activeStage()){retryable(QStringLiteral("同步连接已断开"));return;}
    while(applied_<files_.size()&&(files_[applied_].held||files_[applied_].applied))++applied_;
    if(applied_==files_.size()){readback();return;}
    if(!files_[applied_].toPhone){localApply();return;}
    const auto& file=files_[applied_];
    const auto check=queried_?PairedWholeTransfer::Mode::kApply:PairedWholeTransfer::Mode::kQuery;
    if(!transfer_.start(*session_,{check,file.binding,file.source,scope_.absoluteDataRoot,taskDirectory(),scope_.current,{}},
        [this,check](auto outcome) {
            if(outcome.status==QStringLiteral("applied")&&outcome.error.isEmpty()) {
                files_[applied_++].applied=true;queried_=false;
                if(!persistPlan()){retryable(QStringLiteral("无法保存同步计划"));return;}
                applyNext();
            } else if(check==PairedWholeTransfer::Mode::kQuery&&outcome.error.isEmpty()&&
                (outcome.status==QStringLiteral("staged")||outcome.status==QStringLiteral("interrupted"))) {
                queried_=true;applyNext();
            } else retryable(outcome.error);
        }))retryable(QStringLiteral("同步连接已断开"));
}
void PairedWholeJob::localApply() {
    const auto file=files_[applied_];
    const auto directory=taskDirectory();
    auto vault=QDir(directory).filePath(QStringLiteral("backup"));
    if(!QDir().mkpath(vault)){retryable(QStringLiteral("存储暂不可用（ST-E4007）"));return;}
    const auto root=scope_.absoluteDataRoot;const auto authorized=scope_.current;auto stop=stop_;
    auto result=std::make_shared<m::PairedCommitStatus>(m::PairedCommitStatus::kHeld);
    auto* worker=QThread::create([file,root,authorized,stop,directory,vault,result] {
        const auto current=[&]{return !stop->load()&&authorized();};
        const auto record=QDir(directory).filePath(QString::fromStdString(file.binding.operation_id)+QStringLiteral(".writing"));
        if(QFileInfo::exists(record)) {
            const auto intent=load(record);
            if(!intent)return;
            const auto* after=intent->find("after");
            const auto observed=m::native_paired_raw_identity(root,file.binding.path,current);
            if(after&&observed&&*after==content(*observed)){*result=m::PairedCommitStatus::kApplied;return;}
        }
        const auto groupCurrent=[&]{
            if(!file.groupAllowed&&group_related(file.binding.path))return false;
            for(const auto& ref:file.dependencies) {
                const auto value=m::native_paired_raw_identity(root,ref.path,current);
                if(!value||!value->same_content(native({ref.size,ref.digest})))return false;
            }
            return true;
        };
        if(!groupCurrent())return;
        m::PairedNativeWrite write{root,file.binding.path,std::nullopt,native(*file.binding.content),
            vault.toStdString(),file.binding.operation_id,file.groupAllowed};
        if(file.binding.expected_target)write.expectedPortable=native(*file.binding.expected_target);
        *result=m::native_paired_commit(write,current,[&](const auto& sink){
            return m::native_paired_read_stage(file.staged.toStdString(),write.incomingPortable.size_bytes,current,sink);
        },[&](const m::PairedNativeIntent& entry){
            const auto value=p::JsonValue::object({{"before",entry.rawBefore?content(*entry.rawBefore):p::JsonValue::null()},
                {"after",content(entry.rawAfter)}});
            const auto prior=load(record);
            return groupCurrent()&&(prior?*prior==value:(!QFileInfo::exists(record)&&current()&&save(record,value)));
        });
    });
    writer_=worker;
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[this,stop,result] {
        writer_.clear();
        if(stop!=stop_||stop->load())return;
        if(*result!=m::PairedCommitStatus::kApplied){retryable(QStringLiteral("结果尚待核对（ST-E4004）"));return;}
        files_[applied_++].applied=true;
        if(!persistPlan()){retryable(QStringLiteral("无法保存同步计划"));return;}
        applyNext();
    });
    worker->start();
}
void PairedWholeJob::readback() {
    if(!scanner_.rescan([this](auto result,auto error){
        if(result)finalize(*result);
        else retryable(error);
    }))retryable(QStringLiteral("无法核对同步结果"));
}
void PairedWholeJob::finalize(const Observation& observed) {
    final_=observed;
    const PairedPlanBinding key{"paired-whole-v1",peer_.toStdString(),observed.scope,
        observed.binding.pcRoot,observed.binding.phoneRoot};
    const auto last=planPairedSync(key,observed.pc,observed.phone,baseline_);
    if(!last.ok()){retryable(QStringLiteral("无法核对同步结果"));return;}
    for(const auto& file:files_) {
        if(file.held)continue;
        const auto found=std::find_if(last.items.begin(),last.items.end(),[&](const auto& x){return x.path==file.binding.path;});
        if(found==last.items.end()||!c::same_observed_content(found->local,found->remote)||
           !found->local.content.same_content(native(*file.binding.content))){
            retryable(QStringLiteral("结果尚待核对（ST-E4004）"));return;
        }
    }
    for(const auto& entry:last.items)if(entry.action!=PairedPlanAction::kUnchanged)partial_=true;
    partial_|=observed.pc.heldItems||observed.phone.heldItems;
    c::TaskResultSet rows;
    rows.task_id=job_;rows.device_pair=peer_.toStdString();rows.mapping_id="paired-whole-v1";rows.generation=generation_;
    for(const auto& row:last.items)
        if(recognized(row.path)&&c::same_observed_content(row.local,row.remote))
            rows.items.push_back({row.path,c::VerificationOutcome::kVerified,row.local,{}});
    intendedHistory_=baseline_;
    c::apply_task_result(*intendedHistory_,rows,{.advance_on_verified=true});
    if(!save(QDir(taskDirectory()).filePath(QStringLiteral("final-intent.json")),p::JsonValue::object({
        {"job",text(job_)},{"base",text(baseFingerprint_.toStdString())},{"after",baseline_to_json(*intendedHistory_)},
        {"pc",text(observed.pcIdentity)},{"phone",text(observed.phoneIdentity)},{"partial",p::JsonValue::boolean(partial_)}}))){
        retryable(QStringLiteral("无法保存同步结果"));return;
    }
    sealing_=true;
    if(!scanner_.seal(observed,partial_,[this](auto result,auto error){
        if(result)saveFinal(*result);else retryable(error);
    }))retryable(QStringLiteral("结果尚待核对（ST-E4004）"));
}
void PairedWholeJob::saveFinal(const p::PairedWholeMessage& confirmation) {
    if(!final_||confirmation.pcFinal!=final_->pcIdentity||confirmation.phoneFinal!=final_->phoneIdentity||
       confirmation.outcome!=(partial_?"partial":"complete")||!history_){
        retryable(QStringLiteral("结果尚待核对（ST-E4004）"));return;
    }
    if(!intendedHistory_){retryable(QStringLiteral("结果尚待核对（ST-E4004）"));return;}
    const auto& after=*intendedHistory_;
    const auto fingerprint=c::ContentDigest::from_bytes(final_->pcIdentity+final_->phoneIdentity).hex;
    const PairedSyncJournal::JobResult result{{peer_,peer_,QString::fromStdString(final_->scope),"paired-whole-v1",
        QString::fromStdString(job_),generation_},baseFingerprint_,hash(after),QString::fromStdString(fingerprint),partial_};
    QString error;
    if(!journal_->seal_job(result,[&]{
        std::string e;
        const auto current=history_->load("paired-whole-v1",peer_.toStdString(),&e);
        if(!e.empty())return false;
        if(hash(current)==result.historyAfter)return true;
        return hash(current)==result.historyBefore&&history_->save(after,&e)&&
            hash(history_->load("paired-whole-v1",peer_.toStdString(),&e))==result.historyAfter&&e.empty();
    },&error)){retryable(error);return;}
    if(!QFile::remove(QDir(scope_.privateDirectory).filePath(QStringLiteral("active.json")))){
        retryable(QStringLiteral("同步结果尚待核对"));return;
    }
    applying_=sealing_=false;job_.clear();
    view(PairedSyncPhase::kCompleted,partial_?QStringLiteral("同步完成，部分资料保留"):QStringLiteral("同步完成"));
}
void PairedWholeJob::retryable(QString error) {
    failure_=error.isEmpty()?QStringLiteral("结果尚待核对（ST-E4004）"):std::move(error);
    view(applying_?PairedSyncPhase::kRetry:PairedSyncPhase::kBlocked,failure_);
    if(!applying_){job_.clear();if(stop_)stop_->store(true);}
}
bool PairedWholeJob::retry() {
    if(writer_||phase_!=PairedSyncPhase::kRetry||!activeStage()||!start_)return false;
    queried_=false;
    const auto authorization=scope_.current;stop_=std::make_shared<std::atomic_bool>(false);const auto stop=stop_;
    const PairedWholeScan::Request request{job_,generation_,scope_.mapping,scope_.root,scope_.absoluteDataRoot,
        scope_.includeCache,[authorization,stop]{return !stop->load()&&authorization();}};
    view(PairedSyncPhase::kApplying);
    if(sealing_&&final_) {
        if(scanner_.query(*session_,request,start_->binding,[this,request](auto result,auto error){
            if(result&&result->outcome!="missing"){saveFinal(*result);return;}
            if(!result||!session_||!final_||!scanner_.begin(*session_,request,[this](auto observed,auto why){
                if(!observed||!final_||observed->binding!=final_->binding||observed->scope!=final_->scope||
                   observed->pcIdentity!=final_->pcIdentity||observed->phoneIdentity!=final_->phoneIdentity) {
                    retryable(why);return;
                }
                if(!scanner_.seal(*observed,partial_,[this](auto confirmation,auto e){
                    if(confirmation)saveFinal(*confirmation);else retryable(e);
                }))retryable(QStringLiteral("结果尚待核对（ST-E4004）"));
            }))retryable(error);
        }))return true;
    } else if(scanner_.begin(*session_,request,[this](auto observed,auto error){
        if(!observed||observed->binding!=start_->binding||observed->scope!=start_->scope){retryable(error);return;}
        if(groupIndex_<files_.size())publishGroupNext();else applyNext();
    }))return true;
    retryable(QStringLiteral("同步范围不可用"));return false;
}
void PairedWholeJob::cancel(QString reason) {
    if(stop_)stop_->store(true);
    transfer_.cancel();scanner_.cancel();
    retryable(reason.isEmpty() ? QStringLiteral("操作已取消（ST-E2003）") : std::move(reason));
}
void PairedWholeJob::connectionLost() {
    if(job_.empty())return;
    if(stop_)stop_->store(true);
    transfer_.cancel();scanner_.cancel();
    session_.clear();
    retryable(QStringLiteral("连接已断开（ST-E1001）"));
}
void PairedWholeJob::detach() {
    cancel();
    session_.clear();
}
} // namespace stsync::desktop
